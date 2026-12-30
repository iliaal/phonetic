<?php
/**
 * Counts the final rules that bmpm() checks, with a gcov build of the sources.
 * Skipped rules leave no trace in the codes, so no .phpt can see them.
 *
 * Usage, after ./configure in the repository: php scripts/tests/count_final_rule_checks.php
 */

/* Before the next-byte test, "wl" checked 28 rules and "oya" 21. */
$expected = ['wl' => ['vl|wl', 0], 'oya' => ['D', 21]];

$root = dirname(__DIR__, 2);
$dir = sys_get_temp_dir() . '/bmpm_rule_checks_' . getmypid();
mkdir($dir);
chdir($dir);
$sources = implode(' ', array_map('escapeshellarg', ["$root/phonetic.c", ...glob("$root/src/*.c")]));
/* -D_GNU_SOURCE as in the phpize build: newer glibc hides memrchr() without it. */
passthru('gcc -w -O0 --coverage -shared -fPIC -D_GNU_SOURCE -DHAVE_CONFIG_H -DCOMPILE_DL_PHONETIC=1 '
    . escapeshellarg("-I$root") . ' ' . escapeshellarg("-I$root/src") . ' '
    . trim((string) shell_exec('php-config --includes')) . " $sources -o counted.so");

$failed = 0;
foreach ($expected as $name => $want) {
    $code = "echo bmpm('$name', BMPM_GENERIC, BMPM_APPROX, 'english');";
    $out = shell_exec(escapeshellarg(PHP_BINARY) . " -n -d extension=$dir/counted.so -r " . escapeshellarg($code));
    $lines = (string) shell_exec('gcov -t *bmpm.gcda');
    /* gcov prints ##### for a line that never ran. */
    $count = preg_match('/^\s*(\d+|#+)\*?:\s*\d+:\s*const arule_t \*ar = &base\[t\];/m', $lines, $m) ? (int) $m[1] : null;
    $ok = [$out, $count] === $want;
    $failed += !$ok;
    echo $ok ? 'ok' : 'FAIL', " $name: ", var_export($out, true), ', rules checked: ', var_export($count, true), "\n";
    array_map('unlink', glob('*.gcda'));
}
array_map('unlink', glob("$dir/*"));
rmdir($dir);
exit($failed ? 1 : 0);
