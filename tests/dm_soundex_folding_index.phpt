--TEST--
DM Soundex preserves encodings for folded and unmapped code points
--EXTENSIONS--
phonetic
--FILE--
<?php
$folds = [
    'a' => ['à', 'á', 'â', 'ã', 'ä', 'å', 'æ'],
    'b' => ['þ'],
    'c' => ['ç', 'ć'],
    'd' => ['ð'],
    'e' => ['è', 'é', 'ê', 'ë'],
    'i' => ['ì', 'í', 'î', 'ï'],
    'l' => ['ł'],
    'n' => ['ñ'],
    'o' => ['ò', 'ó', 'ô', 'õ', 'ö', 'ø'],
    's' => ['ß', 'ś'],
    'u' => ['ù', 'ú', 'û'],
    'y' => ['ý', 'ÿ'],
    'z' => ['ż', 'ź'],
];
foreach ($folds as $plain => $accents) {
    foreach ($accents as $accent) {
        foreach ([['', 'Pratt'], ['Was', 'k'], ['Der', '']] as [$prefix, $suffix]) {
            $original = $prefix . $accent . $suffix;
            $folded = $prefix . $plain . $suffix;
            if (dm_soundex($original) !== dm_soundex($folded)
                || !dm_soundex_match($original, $folded)) {
                throw new RuntimeException("Mismatch for $original / $folded");
            }
        }
    }
}

// Unmapped code points before, between, and after the fold keys must not
// take a neighboring fold. Some unmapped points have their own DM rules.
foreach ([
    '©M' => ['600000'],
    'Übel' => ['780000'],
    'Žak' => ['050000'],
    '𐐀M' => ['600000'],
    'Wałęsa' => ['784000', '786400'],
    "\xe9ver" => ['079000'],
    'Éver' => ['079000'],
    'ẞab' => ['470000'],
] as $name => $expected) {
    if (dm_soundex($name) !== $expected) {
        throw new RuntimeException('Unexpected code for ' . bin2hex($name));
    }
}
echo "Folds, unmapped names and compatibility paths agree\n";
?>
--EXPECT--
Folds, unmapped names and compatibility paths agree
