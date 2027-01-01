--TEST--
NYSIIS stops on deferred memory-limit errors and releases both scratch keys
--EXTENSIONS--
phonetic
--FILE--
<?php
// Run ordinary heap, padded, stack-copy, heap-shrink, equal-A and empty-key
// controls on every engine and build, even without deferred allocation errors.
$input = str_repeat('BP', 8192);
$padded = ' ' . $input . ' ';
$a = str_repeat('ABP', 8192);
if (nysiis($input, 0) !== $input || nysiis($padded, 0) !== $input
    || !nysiis_match($input, strtolower($input), 0)
    || !nysiis_match($input, $padded, 6)
    || !nysiis_match($a, $a, 0)
    || nysiis_match($input, str_repeat('!', 256), 0)
    || nysiis_match('AS', 'AS', 0)) {
    exit("FAIL: ordinary NYSIIS results\n");
}
unset($input, $padded, $a);

// Older engines bail out immediately; the existing no-skip CI still runs the
// controls above on older engines, non-Linux platforms and sanitizer builds.
if (ini_get('memory_hard_limit_percent') === false || PHP_OS_FAMILY !== 'Linux'
    || getenv('USE_ZEND_ALLOC') === '0') {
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

function child(array $command): array {
    $process = proc_open($command, [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    if (!is_resource($process)) exit("FAIL: child launch\n");
    $out = stream_get_contents($pipes[1]) . stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    return [proc_close($process), $out];
}

$code = <<<'CODE'
[$mode, $hex, $reps, $margin, $hard] = array_slice($argv, 1);
$s = str_repeat(hex2bin($hex), (int)$reps);
switch ($mode) {
    case 'padded': $s = ' ' . $s . ' '; break;
    case 'first': $t = strtolower($s); break;
    case 'second': $t = str_repeat('BP', 65536); break;
    case 'equal': $t = $s; break;
}
register_shutdown_function(static function () {
    $growth = memory_get_usage() - $GLOBALS['before'];
    echo 'shutdown: ', $growth < 32768 ? 'buffers freed' : "buffers held ($growth)", "\n";
});
gc_mem_caches();
if ((int)$hard > 0 && ini_set('memory_hard_limit_percent', $hard) === false) {
    exit("FAIL: hard limit\n");
}
$limit = memory_get_usage(true) + (int)$margin;
$before = memory_get_usage();
if (ini_set('memory_limit', (string)$limit) === false) exit("FAIL: memory limit\n");
echo "start $limit\n";
$r = match ($mode) {
    'encode', 'padded' => nysiis($s, 0),
    'first', 'equal' => nysiis_match($s, $t, 0),
    'second' => nysiis_match($t, $s, 0),
};
echo "returned\n";
CODE;

$zend = [
    'encode' => ['encode', '4250', 524288, 0, 0],
    'padding trim' => ['padded', '4250', 524288, 0, 0],
    'first operand' => ['first', '4250', 524288, 0, 0],
    'second operand' => ['second', '4250', 524288, 0, 0],
    'identical A operand' => ['equal', '414250', 262144, 0, 0],
];
// The tracked allocator provides exact byte margins when supported. Keep
// a heap-sized first key alive in the second-operand case, and separately
// reach the final output allocation after the scratch buffer fits.
$tracked = [
    'tracked encode' => ['encode', '4250', 262144, 262144, 150],
    'tracked padding trim' => ['padded', '4250', 262144, 262144, 150],
    'tracked first operand' => ['first', '4250', 262144, 131072, 150],
    'tracked second operand' => ['second', '4250', 262144, 262144, 175],
    'tracked identical A operand' => ['equal', '414250', 262144, 262144, 175],
    'tracked output allocation' => ['encode', '4250', 262144, 600000, 175],
];

$trackedPrefix = ['/usr/bin/env', 'USE_ZEND_ALLOC=0', 'USE_TRACKED_ALLOC=1', PHP_BINARY, '-n'];
[$status, $available] = child([...$trackedPrefix, '-r', 'echo memory_get_usage() > 0 ? "tracked" : "unavailable";']);
if ($status !== 0 || !in_array($available, ['tracked', 'unavailable'], true)) {
    exit("FAIL: tracked allocator probe ($status) $available\n");
}
foreach ([['/usr/bin/env', 'USE_ZEND_ALLOC=1', 'USE_TRACKED_ALLOC=0', PHP_BINARY, '-n', $zend],
          [...$trackedPrefix, $available === 'tracked' ? $tracked : []]] as $group) {
    $cases = array_pop($group);
    foreach ($cases as $name => $args) {
        [$status, $out] = child([
            ...$group, '-d', "extension=$module", '-d', 'memory_limit=128M',
            '-r', $code, '--', ...array_map('strval', $args),
        ]);
        if ($status !== 255 || !preg_match('/^start (\d+)$/m', $out, $match)
            || !str_contains($out, "Allowed memory size of {$match[1]} bytes exhausted")
            || !str_contains($out, 'shutdown: buffers freed')
            || str_contains($out, 'Hard memory limit') || str_contains($out, 'returned')) {
            echo "FAIL $name ($status)\n$out";
        }
    }
}
echo "done\n";
?>
--EXPECT--
done
