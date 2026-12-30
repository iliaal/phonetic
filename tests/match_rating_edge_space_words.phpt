--TEST--
Match Rating strips complete edge space/tab words without changing retained bytes or raw equality
--EXTENSIONS--
phonetic
--FILE--
<?php
// A raw equal comparison of nontrivial padding-only strings remains true.
$blank = str_repeat(' ', 40);
if (match_rating($blank) !== '' || !match_rating_compare($blank, $blank)
    || match_rating_compare($blank, str_repeat("\t", 40))
    || match_rating_compare($blank, '')) {
    throw new RuntimeException('Raw equality or trivial-input behavior changed');
}
// NUL is not padding: both complete NUL words and mixed words must survive.
$nul = str_repeat(' ', 32) . str_repeat("\0", 8);
if (match_rating($nul) !== str_repeat("\0", 6)) {
    throw new RuntimeException('Retained NUL padding-like bytes were stripped');
}
$hash = hash_init('sha256');
function record(string $s, string $plain): void {
    global $hash;
    foreach ([match_rating($s), match_rating_compare($s, $plain),
              match_rating_compare($plain, $s), match_rating_compare($s, $s)] as $v) {
        hash_update($hash, serialize($v));
    }
}
foreach (['Smith', 'Schwarz', 'Müller', 'A', '', 'B!B', "B\0B", "B\xdfC", "\xe2\x82", "\xf0\x9f\x92",
          "a\xc3", "\t", "\0", 'BCDFGHJ', '...', 'ß', 'BßßC'] as $s) {
    foreach ([0, 1, 7, 8, 9, 15, 16, 23, 24, 31, 32, 33, 63, 127, 248, 255, 256] as $len) {
        foreach ([' ', "\t", " \t"] as $pad) {
            $p = substr(str_repeat($pad, $len), 0, $len);
            record($p . $s, $s);
            record($s . $p, $s);
            record($p . $s . $p, $s);
        }
    }
}
for ($value = 0; $value < 256; $value++) {
    $byte = chr($value);
    for ($pos = 0; $pos < 8; $pos++) {
        $word = substr_replace(" \t \t \t \t", $byte, $pos, 1);
        record($word . str_repeat(' ', 40) . 'BCDFGHJ', $byte . 'BCDFGHJ');
        record('BCDFGHJ' . str_repeat(' ', 40) . $word, 'BCDFGHJ' . $byte);
        record('B' . $word . str_repeat(' ', 40) . 'BCDFGHJ', 'B' . $byte . 'BCDFGHJ');
    }
}
for ($mask = 0; $mask < 256; $mask++) {
    $word = '';
    for ($pos = 0; $pos < 8; $pos++) {
        $word .= ($mask & (1 << $pos)) ? "\t" : ' ';
    }
    record(str_repeat($word, 5) . 'Katz', 'Katz');
    record('Katz' . str_repeat($word, 5), 'Katz');
}
foreach ([1, 7, 8, 9, 31, 32, 33, 39, 40, 41, 255, 256, 257] as $len) {
    $s = str_repeat(' ', $len);
    record($s, '');
    record($s, str_repeat("\t", $len));
}
echo hash_final($hash), "\n";
?>
--EXPECT--
2597c2045fe5539701256649a20591b196389d94f9279d2d88c0bce073602337
