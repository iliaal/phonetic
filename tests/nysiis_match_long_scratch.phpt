--TEST--
NYSIIS long matches use scratch keys directly and retain only the first encoded key
--EXTENSIONS--
phonetic
--FILE--
<?php
foreach ([126, 127, 128, 129, 130, 255, 256, 4096] as $n) {
    $key = substr(str_repeat('BC', $n), 0, $n);
    $padded = str_repeat(' ', 137) . $key . str_repeat("\0", 137);
    $inside = $key[0] . str_repeat(" -\0\xff", 129) . substr($key, 1);
    foreach ([PHP_INT_MIN, -1, 0, 1, 6, 127, 128, 129, 130, PHP_INT_MAX] as $limit) {
        foreach ([[$key, $inside], [$padded, $inside], [$inside, strtolower($key)],
                  [$inside, $padded . 'B'], [$padded, 'AS'], [str_repeat('!', 129), $inside]] as [$a, $b]) {
            $ka = nysiis($a, $limit);
            $kb = nysiis($b, $limit);
            $expected = $ka !== '' && $ka === $kb;
            if (nysiis_match($a, $b, $limit) !== $expected || nysiis_match($b, $a, $limit) !== $expected) {
                throw new RuntimeException("match mismatch: $n/$limit");
            }
        }
    }
}
function measuredMatch(string $a, string $b, int $limit, bool $expected): int {
    if (function_exists('memory_reset_peak_usage')) memory_reset_peak_usage();
    $start = memory_get_usage();
    $result = nysiis_match($a, $b, $limit);
    $peak = memory_get_peak_usage() - $start;
    if ($result !== $expected) throw new RuntimeException('memory case result changed');
    return $peak;
}
$paddedA = str_pad('Smith', 256, ' ');
$paddedB = str_pad('SMITH', 256, "\0");
$padPeak = measuredMatch($paddedA, $paddedB, 6, true);
$padPeak2 = measuredMatch($paddedB, 'Smith', 6, true);
// The first scratch key is much shorter than the raw name. Both full-field
// work areas must not coexist, for either a bounded key or a long full key.
$a = 'B' . str_repeat('-', 128 * 1024) . str_repeat('CB', 100);
$b = strtolower($a);
$bounded = measuredMatch($a, $b, 6, true);
$full = measuredMatch($a, $b, 0, true);
if (function_exists('memory_reset_peak_usage') && PHP_INT_SIZE === 8 && !PHP_DEBUG
    && getenv('USE_ZEND_ALLOC') !== '0') {
    if ($padPeak !== 0 || $padPeak2 !== 0) throw new RuntimeException('padded keys allocated PHP heap');
    if ($bounded >= 192 * 1024 || $full >= 192 * 1024) throw new RuntimeException('two long scratch buffers survived');
}
echo "OK\n";
?>
--EXPECT--
OK
