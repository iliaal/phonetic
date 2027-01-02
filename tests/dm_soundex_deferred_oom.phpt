--TEST--
DM Soundex stops on deferred memory-limit errors and releases live sets
--EXTENSIONS--
phonetic
--FILE--
<?php
// Each build exercises ordinary inline, heap, branch and match results.
$branch = str_repeat('jc', 16);
$codes = dm_soundex($branch);
if (count($codes) !== 64 || !dm_soundex_match($branch, strtoupper($branch))
    || dm_soundex(str_repeat('B', 4096)) !== ['700000']
    || dm_soundex(str_repeat('λ', 2048)) !== ['000000']
    || dm_soundex_match('λ', 'λ') || dm_soundex('') !== []) {
    exit("FAIL: ordinary DM Soundex results\n");
}
unset($branch, $codes);

if (ini_get('memory_hard_limit_percent') === false || PHP_OS_FAMILY !== 'Linux') {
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
[$mode, $hex, $reps, $margin] = array_slice($argv, 1);
$s = str_repeat(hex2bin($hex), (int)$reps);
$t = $mode === 'second-live' ? 'jcjc' : 'Smith';
register_shutdown_function(static function () {
    // The child must reach the call, and still have room for normal shutdown
    // work. No result may be returned after the queued fatal error.
    echo 'shutdown: ', dm_soundex('Smith') === $GLOBALS['expected'] ? 'usable' : 'wrong', "\n";
});
$expected = dm_soundex('Smith');
gc_mem_caches();
if (ini_set('memory_hard_limit_percent', '101') === false) exit("FAIL: hard limit\n");
$limit = memory_get_usage(true) + (int)$margin;
if (ini_set('memory_limit', (string)$limit) === false) exit("FAIL: memory limit\n");
echo "start $limit\n";
$r = match ($mode) {
    'encode' => dm_soundex($s),
    'first' => dm_soundex_match($s, $t),
    'second', 'second-live' => dm_soundex_match($t, $s),
    'same', 'control' => dm_soundex_match($s, $s),
};
echo "returned\n";
CODE;

$cases = [
    'inline to heap' => ['encode', '42', 4096, 500],
    'buffer growth' => ['encode', '42', 4096, 3000],
    'non-ASCII growth' => ['encode', 'cebb', 2048, 3000],
    'first operand' => ['first', '42', 4096, 500],
    'second operand' => ['second', '42', 4096, 3000],
    'equal operand' => ['same', '42', 4096, 500],
    'branch allocation' => ['encode', '6a63', 16, 500],
    'hash allocation' => ['encode', '6a63', 16, 1536],
    'branch match' => ['second', '6a63', 16, 500],
    'second with live branch set' => ['second-live', '42', 4096, 3000],
];
$prefix = ['/usr/bin/env', 'USE_ZEND_ALLOC=0', 'USE_TRACKED_ALLOC=1', PHP_BINARY, '-n'];
[$status, $available] = child([...$prefix, '-r', 'echo memory_get_usage() > 0 ? "tracked" : "unavailable";']);
if ($status !== 0 || !in_array($available, ['tracked', 'unavailable'], true)) {
    exit("FAIL: tracked allocator probe ($status) $available\n");
}
// The debug ASan lanes request the tracked allocator. Do not silently
// reduce those lanes to ordinary controls when deferred OOM is available.
if (PHP_DEBUG && getenv('USE_TRACKED_ALLOC') === '1' && $available !== 'tracked') {
    exit("FAIL: debug tracked allocator unavailable\n");
}
if ($available === 'tracked') {
    // The first operand's branch set alone must fit at the second-live margin.
    [$status, $out] = child([
        ...$prefix, '-d', "extension=$module", '-d', 'memory_limit=128M',
        '-r', $code, '--', 'control', '6a636a63', '1', '3000',
    ]);
    if ($status !== 0 || !str_contains($out, 'returned') || !str_contains($out, 'shutdown: usable')) {
        echo "FAIL: first operand control ($status)\n$out";
    }
    foreach ($cases as $name => $args) {
        [$status, $out] = child([
            ...$prefix, '-d', "extension=$module", '-d', 'memory_limit=128M',
            '-r', $code, '--', ...array_map('strval', $args),
        ]);
        if ($status !== 255 || !preg_match('/^start (\d+)$/m', $out, $match)
            || !str_contains($out, "Allowed memory size of {$match[1]} bytes exhausted")
            || !str_contains($out, 'shutdown: usable')
            || str_contains($out, 'Hard memory limit') || str_contains($out, 'returned')) {
            echo "FAIL $name ($status)\n$out";
        }
    }
}
echo "done
";
?>
--EXPECT--
done
