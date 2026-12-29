--TEST--
Double Metaphone folds long ASCII fields and preserves fallback at word and tail boundaries
--EXTENSIONS--
phonetic
--FILE--
<?php
// Digest captured from the pre-optimization encoder and matcher. Include
// padding, both argument orders, cap variants and malformed UTF-8.
$lengths = [0, 1, 2, 7, 8, 9, 15, 16, 17, 119, 120, 121, 125, 126, 127,
    128, 129, 130, 131, 135, 136, 137, 255, 256, 257, 511, 512, 513,
    4085, 4086, 4087, 4088, 4089, 4095, 4096, 4097];
$words = ['Smith', 'Catherine', 'aczaz', 'awaz', 'Wicz', 'Schwartz', '-EW', 'JoJ',
    'van Gogh', 'San Jose', 'A', ' X', 'X ', '  ', "\0\t", 'Ñandú', 'Ægir',
    'Müller', 'ß', 'Łukasz', 'acλzaz', "\xc3\x80", "\xe9", "\x80", "\xc0\x80", "a\x00z"];
$h = hash_init('sha256');
$n = 0;
foreach ($lengths as $length) {
    foreach ($words as $w) {
        foreach ([' ', "\0", '-', 'x'] as $pad) {
            $a = str_pad($w, $length, $pad, STR_PAD_LEFT);
            $b = str_pad($w, $length, $pad, STR_PAD_RIGHT);
            foreach ([1, 4, 6, 0, -1] as $cap) {
                hash_update($h, serialize([
                    double_metaphone($a, $cap), double_metaphone($b, $cap),
                    double_metaphone_match($a, $b, $cap), double_metaphone_match($b, $a, $cap),
                ]));
                $n += 4;
            }
        }
    }
}
// Force high-bit bytes into whole-word lanes and into the remaining tail.
foreach ([127, 128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 255, 256, 257,
            4087, 4088, 4089, 4095, 4096, 4097] as $len) {
    foreach ([0, 1, 7, 8, 9, $len-9, $len-8, $len-7, $len-2, $len-1] as $at) {
        foreach (["\xe9", "\xc6", "\x80", "\xff", "\xc7"] as $byte) {
            $v = str_repeat(' ', $len);
            $v[$at] = $byte;
            foreach ([1, 4, 0] as $cap) {
                hash_update($h, serialize([
                    double_metaphone($v, $cap), double_metaphone_match($v, $v, $cap),
                    double_metaphone_match($v, 'E', $cap),
                ]));
                $n += 3;
            }
        }
    }
}
echo "$n ", hash_final($h), "\n";
?>
--EXPECT--
83880 3225b6146c1598ad89007f9614c4a2ecbd971470a8fe7ad5e3993ae3b6e46e9a
