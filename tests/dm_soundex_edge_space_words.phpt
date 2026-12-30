--TEST--
dm_soundex and dm_soundex_match strip whole edge padding words without losing other bytes
--EXTENSIONS--
phonetic
--FILE--
<?php
function same(string $padded, string $plain): void {
    if (dm_soundex($padded) !== dm_soundex($plain)
        || dm_soundex_match($padded, $plain) !== dm_soundex_match($plain, $plain)
        || dm_soundex_match($plain, $padded) !== dm_soundex_match($plain, $plain)) {
        throw new RuntimeException('Space padding changed ' . bin2hex($plain) . ' / ' . bin2hex($padded));
    }
}
foreach (['Schwarz', 'ABRAMOWITZ', 'Müller', "s\0ch", "\xc3", "a\xe2\x82", "a\xf0\x9f\x92",
          "s\u{00a0}ch", "s\u{0085}ch", "s\u{2007}ch", "s\u{202f}ch"] as $name) {
    foreach ([0, 1, 7, 8, 9, 15, 16, 23, 24, 31, 32, 33, 127, 248, 255, 256] as $len) {
        foreach ([' ', "\t", " \t"] as $pad) {
            $spaces = substr(str_repeat($pad, $len), 0, $len);
            same($spaces . $name, $name);
            same($name . $spaces, $name);
            same($spaces . $name . $spaces, $name);
            same($spaces . $name . "\t" . $spaces, $name);
        }
    }
}
echo "edge, unaligned, and malformed UTF-8 cases OK\n";

// Keep each non-space byte in every position within a candidate edge word.
// In particular NUL must not be treated as space in the DMS digraph matcher.
for ($value = 0; $value < 256; $value++) {
    $byte = chr($value);
    for ($pos = 0; $pos < 8; $pos++) {
        $word = substr(" \t \t \t \t", 0, $pos) . $byte . substr(" \t \t \t \t", $pos + 1);
        same($word . str_repeat(' ', 40) . "sch", $byte . "sch");
        same("sch" . str_repeat(' ', 40) . $word, "sch" . $byte);
        same("s" . $word . str_repeat(' ', 40) . "ch", "s" . $byte . "ch");
    }
}
for ($mask = 0; $mask < 256; $mask++) {
    $word = '';
    for ($pos = 0; $pos < 8; $pos++) {
        $word .= ($mask & (1 << $pos)) ? "\t" : ' ';
    }
    same(str_repeat($word, 5) . "Katz", "Katz");
    same("Katz" . str_repeat($word, 5), "Katz");
}
echo "non-space and interior bytes retained\n";
foreach ([1, 7, 8, 9, 31, 32, 33, 39, 40, 41, 255, 256, 257] as $len) {
    $s = str_repeat(' ', $len);
    if (dm_soundex($s) !== ['000000'] || dm_soundex_match($s, $s)
        || dm_soundex_match($s, '') || dm_soundex_match('', $s)) {
        throw new RuntimeException("all spaces $len");
    }
}
echo "nonempty unencodable strings remain distinct from empty input\n";
?>
--EXPECT--
edge, unaligned, and malformed UTF-8 cases OK
non-space and interior bytes retained
nonempty unencodable strings remain distinct from empty input
