--TEST--
NYSIIS handles long space- and NUL-padded names without raw-length scratch allocations
--EXTENSIONS--
phonetic
--FILE--
<?php
// Allocate the inputs before lowering the limit. Keep the bound Linux-only,
// like the other native allocation tests; correctness runs everywhere.
$left = str_repeat(' ', 4 * 1024 * 1024) . 'AS';
$right = 'ann' . str_repeat("\0", 4 * 1024 * 1024);
$right2 = 'ANN' . str_repeat(' ', 4 * 1024 * 1024);
$empty = str_repeat("\0", 4 * 1024 * 1024);
if (PHP_OS_FAMILY === 'Linux') {
    ini_set('memory_limit', (string) (memory_get_usage(true) + 1024 * 1024));
}
var_dump(nysiis($left, 0), nysiis_match($left, $left, 0));
var_dump(nysiis($right, 0), nysiis_match($right, $right2, 0), nysiis_match($right2, $right, 0));
var_dump(nysiis($empty, 0), nysiis_match($empty, $right, 0));
?>
--EXPECT--
string(0) ""
bool(false)
string(2) "AN"
bool(true)
bool(true)
string(0) ""
bool(false)
