--TEST--
dm_soundex(): ASCII cleanup drops Java whitespace, lowercases A-Z, keeps other bytes, and grows past its 256-byte buffer
--EXTENSIONS--
phonetic
--FILE--
<?php
$ref = dm_soundex("schwarz");
echo implode(',', $ref), "\n";

// Java Character.isWhitespace bytes are removed, so "sch" still matches.
$ws = [];
foreach (array_merge(range(0x09, 0x0D), range(0x1C, 0x20)) as $b) {
    if (dm_soundex("S" . chr($b) . "chwarz") === $ref) {
        $ws[] = sprintf('%02x', $b);
    }
}
echo implode(' ', $ws), "\n";

// Bytes next to those ranges are kept and split the "sch" pattern.
foreach ([0x00, 0x08, 0x0E, 0x1B, 0x21, 0x7F] as $b) {
    printf("%02x %s\n", $b, implode(',', dm_soundex("S" . chr($b) . "chwarz")));
}

// Uppercase ASCII is lowercased before rule matching.
var_dump(dm_soundex("SCHWARZ") === $ref, dm_soundex_match("SCHWARZ", "schwarz"));
echo implode(',', dm_soundex("ABRAMOWITZ")), "\n";

// Cleaned lengths 255, 256, 257 and 263 bytes, around the 256-byte inline buffer.
foreach ([248, 249, 250, 256] as $pad) {
    echo $pad, ' ', implode(',', dm_soundex(str_repeat('-', $pad) . "SCHWARZ")), "\n";
}
?>
--EXPECT--
474000,479400
09 0a 0b 0c 0d 1c 1d 1e 1f 20
00 474000,479400,457400,457940
08 474000,479400,457400,457940
0e 474000,479400,457400,457940
1b 474000,479400,457400,457940
21 474000,479400,457400,457940
7f 474000,479400,457400,457940
bool(true)
bool(true)
079674
248 474000,479400
249 474000,479400
250 474000,479400
256 474000,479400
