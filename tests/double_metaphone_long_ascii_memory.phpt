--TEST--
Double Metaphone keeps raw-length reservation off long non-ASCII inputs that fold away
--EXTENSIONS--
phonetic
--FILE--
<?php
// The ordinary short-input path still uses the stack buffer.
$short = true;
if (PHP_OS_FAMILY === 'Linux' && function_exists('memory_reset_peak_usage')
    && getenv('USE_ZEND_ALLOC') !== '0') {
    memory_reset_peak_usage();
    $before = memory_get_usage();
    double_metaphone('Smith');
    $short = memory_get_peak_usage() - $before < 4096;
}
var_dump($short);
// Preserve a non-ASCII fallback with a tiny folded result. The raw input
// would not fit in the remaining Linux memory budget if reserved in full.
$input = str_repeat("λ", 2 * 1024 * 1024) . 'Smith';
$expected = double_metaphone('Smith');
if (PHP_OS_FAMILY === 'Linux' && getenv('USE_ZEND_ALLOC') !== '0') {
    gc_mem_caches();
    ini_set('memory_limit', (string)(memory_get_usage(true) + 1024 * 1024));
}
var_dump(double_metaphone($input) === $expected);
var_dump(double_metaphone_match($input, 'Smith'));
var_dump(double_metaphone_match('Smith', $input));
?>
--EXPECT--
bool(true)
bool(true)
int(2)
int(2)
