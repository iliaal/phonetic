--TEST--
NYSIIS preserves keys and matches across the stack/heap scratch-buffer boundary
--EXTENSIONS--
phonetic
--FILE--
<?php
$cases = [['', ''], ['MACdonald', 'MCDANALD']];
foreach ([1, 2, 125, 126, 127, 128, 129, 130, 255, 256, 4096] as $length) {
    // Alternating B/C survives every transcode and final-cleanup rule.
    $letters = substr(str_repeat('BC', (int) ceil($length / 2)), 0, $length);
    $cases[] = [$letters, $letters];
    $cases[] = [str_repeat('!', $length), ''];
    if ($length >= 3) {
        $prefix = substr($letters, 0, -3);
        $cases[] = [$prefix . 'AYS', $prefix . 'Y'];
    }
    // Size the scratch buffer by raw bytes, not by the short cleaned result.
    $cases[] = ['B' . str_repeat("\0\xff-", $length) . 'C', 'BC'];
}
// In-place replacement writes must fit even at the last bytes of each buffer.
foreach ([126, 127, 128, 129] as $length) {
    foreach (['EV' => 'AF', 'KN' => 'N', 'PH' => 'F', 'SCH' => ''] as $suffix => $tail) {
        $prefix = substr(str_repeat('BC', $length), 0, $length - strlen($suffix));
        $cases[] = [$prefix . $suffix, $prefix . $tail];
    }
}
foreach ($cases as [$input, $full]) {
    foreach ([PHP_INT_MIN, -1, 0, 1, 2, 6, 126, 127, 128, 129, PHP_INT_MAX] as $limit) {
        $expected = $limit > 0 ? substr($full, 0, $limit) : $full;
        if (nysiis($input, $limit) !== $expected) {
            echo 'encode mismatch: ', strlen($input), " / $limit\n";
        }
        $other = strtolower($input) . '-';
        foreach ([[$input, $input], [$input, $other], [$other, $input]] as [$a, $b]) {
            if (nysiis_match($a, $b, $limit) !== ($expected !== '')) {
                echo 'matching-key mismatch: ', strlen($input), " / $limit\n";
            }
        }
        foreach ([[$input, 'D'], ['D', $input]] as [$a, $b]) {
            if (nysiis_match($a, $b, $limit)) {
                echo 'distinct-key mismatch: ', strlen($input), " / $limit\n";
            }
        }
    }
}
// A shared prefix is only equal when the actual key lengths also match.
foreach ([0, 125, 126] as $padding) {
    $short = 'BC' . str_repeat('-', $padding);
    $long = 'BCB' . str_repeat('-', $padding);
    if (!nysiis_match($short, $long, 2) || !nysiis_match($long, $short, 2)
            || nysiis_match($short, $long, 0) || nysiis_match($long, $short, 0)) {
        echo "prefix mismatch at padding $padding\n";
    }
}
// Check that case folding accepts only ASCII letters, including bytes
// whose low seven bits look like a letter.
for ($byte = 0; $byte <= 255; $byte++) {
    $letter = chr($byte);
    $isAsciiLetter = ($byte >= 0x41 && $byte <= 0x5a) || ($byte >= 0x61 && $byte <= 0x7a);
    $expected = $isAsciiLetter ? strtoupper($letter) : '';
    if ($expected === 'K') {
        $expected = 'C';
    }
    if (nysiis($letter) !== $expected
            || (!$isAsciiLetter && !nysiis_match('B' . $letter . 'C', 'BC', 0))) {
        echo "cleaning mismatch at byte $byte\n";
    }
}
echo "ok\n";
?>
--EXPECT--
ok
