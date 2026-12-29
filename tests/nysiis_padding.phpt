--TEST--
NYSIIS trims only discarded edge bytes before sizing long input buffers
--EXTENSIONS--
phonetic
--FILE--
<?php
function checkPadding($raw, $clean) {
    foreach ([PHP_INT_MIN, -1, 0, 1, 2, 6, 127, 128, PHP_INT_MAX] as $limit) {
        $expected = nysiis($clean, $limit);
        if (nysiis($raw, $limit) !== $expected
                || nysiis_match($raw, $clean, $limit) !== ($expected !== '')
                || nysiis_match($clean, $raw, $limit) !== ($expected !== '')
                || nysiis_match($raw, $raw, $limit) !== ($expected !== '')) {
            echo 'padding mismatch ', bin2hex(substr($raw, 0, 12)), " / $limit\n";
        }
    }
}
// Every raw byte at both edges, including high-bit aliases of ASCII letters,
// embedded NULs, mixed whitespace, and runs crossing the word-sized boundary.
foreach (range(0, 255) as $byte) {
    $pad = str_repeat(chr($byte), 129);
    $raw = $pad . "Mac-Don\0ald" . $pad;
    $clean = preg_replace('/[^A-Za-z]/', '', $raw);
    checkPadding($raw, $clean);
}
foreach ([0, 1, 7, 8, 9, 15, 16, 17, 126, 127, 128, 129, 255] as $n) {
    foreach (['', 'AS', 'A', 'SCH', 'KN', 'PH', 'PF', 'MAC', 'BEE', 'BIE', 'BRT',
              'BAYS', 'B' . str_repeat('BC', 63), 'B' . str_repeat('BC', 64)] as $name) {
        $raw = str_repeat(" ", $n) . "\0\xff" . $name . "\xff\0" . str_repeat("\0", 129 - min($n, 129));
        checkPadding($raw, $name);
        // None of these interior letters/bytes may be treated as word padding.
        $raw = str_repeat("\0", 129) . $name . "ABCDEFGH" . str_repeat(" ", 7) . "abcdefgh";
        checkPadding($raw, $name . "ABCDEFGHabcdefgh");
    }
}
echo "ok\n";
?>
--EXPECT--
ok
