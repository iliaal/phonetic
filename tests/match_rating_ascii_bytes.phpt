--TEST--
Match Rating preserves ASCII byte classes and the single-code-point guard
--EXTENSIONS--
phonetic
--FILE--
<?php
$removed = " -&'.,\t\n\r\f\vAEIOU";
for ($i = 0; $i < 128; ++$i) {
    $byte = chr($i);
    $upper = strtr($byte, 'abcdefghijklmnopqrstuvwxyz', 'ABCDEFGHIJKLMNOPQRSTUVWXYZ');
    // Nonletters delimit the byte under test without forming consonant pairs.
    $expected = str_contains($removed, $upper) ? '~!' : "~$upper!";
    $input = "~$byte!";
    if (match_rating($input) !== $expected
            || !match_rating_compare($input, $input . ' ')) {
        printf("unexpected ASCII byte %02x\n", $i);
    }
}

foreach (["\u{00DF}", "\u{0800}", "\u{10000}", "\xDF"] as $one) {
    // These are single code points, including the bare Latin-1 fallback byte.
    if (match_rating($one) !== '' || match_rating_compare($one, $one)
            || !match_rating_compare($one . 'B', $one . 'B')) {
        echo "unexpected single-character comparison\n";
    }
}
foreach (["\xE1\x80", "\xF2\x81\x82"] as $truncated) {
    // Invalid sequences consume one byte per code point, so equality applies.
    if (!match_rating_compare($truncated, $truncated)) {
        echo "unexpected truncated-character comparison\n";
    }
}
echo "ok\n";
?>
--EXPECT--
ok
