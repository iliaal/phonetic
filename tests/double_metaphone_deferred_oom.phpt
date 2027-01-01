--TEST--
Double Metaphone stops after deferred memory-limit errors and releases scratch buffers
--EXTENSIONS--
phonetic
--FILE--
<?php
// Always exercise both native APIs, including heap code buffers, even on
// engines/platforms that cannot reproduce the deferred Zend allocator fault.
$input = str_repeat('XB', 8192);
$expected = 'SP' . str_repeat('KSP', 8191);
if (double_metaphone($input, 0) !== ['primary' => $expected, 'alternate' => $expected]
    || double_metaphone_match($input, $input, 0) !== 2
    || double_metaphone_match('XBXB', $input) !== 2
    || double_metaphone_match($input, 'XBXB') !== 2) {
    exit("FAIL: ordinary heap-code results\n");
}
unset($input, $expected);

// The existing workflow deliberately rejects all skips. Older engines
// bail out immediately; non-Linux and sanitizer lanes run the controls above.
$deferred = PHP_VERSION_ID >= 80600
    || (PHP_VERSION_ID >= 80512 && PHP_VERSION_ID < 80600)
    || (PHP_VERSION_ID >= 80427 && PHP_VERSION_ID < 80500)
    || (PHP_VERSION_ID >= 80336 && PHP_VERSION_ID < 80400)
    || (PHP_VERSION_ID >= 80235 && PHP_VERSION_ID < 80300);
if (!$deferred || PHP_OS_FAMILY !== 'Linux' || getenv('USE_ZEND_ALLOC') === '0') {
    echo "done\n";
    return;
}
if (!is_readable('/proc/self/maps') || !function_exists('proc_open')) {
    exit("FAIL: required Linux child-process support\n");
}

$module = null;
foreach (file('/proc/self/maps', FILE_IGNORE_NEW_LINES) as $mapping) {
    if (preg_match('~\s(/\S+/phonetic\.so)$~', $mapping, $match)) {
        $module = $match[1];
        break;
    }
}
if ($module === null) exit("FAIL: located module\n");

$code = <<<'CODE'
[$mode, $hex, $reps, $margin, $cap] = array_slice($argv, 1);
$s = str_repeat(hex2bin($hex), (int)$reps);
// In second-operand tests the first operand retains two heap codes.
$t = $mode === 'encode' ? $s : str_repeat('BP', 65536);
register_shutdown_function(static function () {
    $growth = memory_get_usage() - $GLOBALS['before'];
    echo 'shutdown: ', $growth < 32768 ? 'buffers freed' : "buffers held ($growth)", "\n";
});
gc_mem_caches();
$limit = memory_get_usage(true) + (int)$margin;
$before = memory_get_usage();
if (ini_set('memory_limit', (string)$limit) === false) exit("FAIL: memory limit\n");
echo "start $limit\n";
$r = match ($mode) {
    'encode' => double_metaphone($s, (int)$cap),
    'match-first' => double_metaphone_match($s, $t, (int)$cap),
    'match-second' => double_metaphone_match($t, $s, (int)$cap),
};
echo "returned\n";
CODE;
$cases = [
    'ASCII reserve' => ['encode', '4250', 524288, 0, 0],
    'general fold growth' => ['encode', 'df4250', 262144, 0, 0],
    'bounded code, expanding invalid bytes' => ['encode', 'df', 1048576, 0, 4],
    'output buffer growth' => ['encode', '5842', 524288, 2097152, 0],
    'first operand folding' => ['match-first', 'df4250', 262144, 0, 0],
    'first operand encoding' => ['match-first', '5842', 524288, 2097152, 0],
    'second operand folding' => ['match-second', 'df4250', 524288, 0, 0],
    'second operand encoding' => ['match-second', '5842', 786432, 2097152, 0],
];
foreach ($cases as $name => $args) {
    $process = proc_open([
        '/usr/bin/env', 'USE_ZEND_ALLOC=1', 'USE_TRACKED_ALLOC=0', PHP_BINARY,
        '-n', '-d', "extension=$module", '-d', 'memory_limit=128M',
        '-r', $code, '--', ...array_map('strval', $args),
    ], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $out = stream_get_contents($pipes[1]) . stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    $status = proc_close($process);
    if ($status !== 255 || !preg_match('/^start (\d+)$/m', $out, $match)
        || !str_contains($out, "Allowed memory size of {$match[1]} bytes exhausted")
        || !str_contains($out, 'shutdown: buffers freed')
        || str_contains($out, 'Hard memory limit') || str_contains($out, 'returned')) {
        echo "FAIL $name ($status)\n$out";
    }
}
echo "done\n";
?>
--EXPECT--
done
