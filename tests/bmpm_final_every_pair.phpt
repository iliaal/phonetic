--TEST--
bmpm(): final rules apply to each a-z letter pair as before the two-byte lookup
--EXTENSIONS--
phonetic
--FILE--
<?php
/* Final rules are looked up by the first two bytes of the text they match, so
 * encode each a-z pair at the start, middle and end of a name, for each name
 * type, accuracy and forced language. The digests were recorded before
 * that lookup existed. The long names keep phonemes past their inline size. */
$languages = [
    BMPM_GENERIC => ['', 'arabic', 'cyrillic', 'czech', 'dutch', 'english', 'french', 'german',
        'greek', 'greeklatin', 'hebrew', 'hungarian', 'italian', 'polish',
        'portuguese', 'romanian', 'russian', 'spanish', 'turkish'],
    BMPM_ASHKENAZI => ['', 'cyrillic', 'english', 'french', 'german', 'hebrew', 'hungarian',
        'polish', 'romanian', 'russian', 'spanish'],
    BMPM_SEPHARDIC => ['', 'french', 'hebrew', 'italian', 'portuguese', 'spanish'],
];
$names = [];
foreach (range('a', 'z') as $a) {
    foreach (range('a', 'z') as $b) {
        array_push($names, "$a{$b}i", "e$a$b", "al$a{$b}a", "a$a{$b}ea", "i$a$b", "uo$a$b",
            "$a{$b}as", "n$a$b", "a$a{$b}ua", "ai$a{$b}a", "$a{$b}e", "$a{$b}t");
    }
}
$long = [];
foreach (['ar', 'os', 'ein', 'sch', 'gou', 'nd'] as $piece) {
    for ($n = 5; $n <= 14; $n++) $long[] = str_repeat($piece, $n);
}

foreach ($languages as $type => $list) {
    foreach ([BMPM_APPROX, BMPM_EXACT] as $accuracy) {
        $hash = hash_init('sha256');
        $codes = 0;
        foreach ($list as $language) {
            foreach ([...$names, ...$long] as $name) {
                try {
                    $code = bmpm($name, $type, $accuracy, $language);
                } catch (ValueError $e) {
                    $code = $e->getMessage();
                }
                $codes += substr_count($code, '|') + 1;
                hash_update($hash, "$language/$name=$code\n");
            }
        }
        echo "$type $accuracy: $codes codes, ", substr(hash_final($hash), 0, 16), "\n";
    }
}
?>
--EXPECT--
0 10: 550431 codes, d3cbc807df113608
0 20: 246878 codes, 836f2679e56a22e5
1 10: 354686 codes, e30b8a9f5b857fc0
1 20: 148119 codes, ea6b37534d1afcc6
2 10: 105906 codes, 040633ca36909cad
2 20: 75504 codes, 5af51af2a152423a
