--TEST--
dm_soundex(): rules whose code columns have the same text share one transition cache key
--DESCRIPTION--
Each row alternates two different rules that emit the same code column, so the
branch set repeats every second step. Codes and the work budget outcome must
match an encoder that keys its transition cache on the column text: each row
encodes within budget, and the digest pins the code list and its order.
--EXTENSIONS--
phonetic
--FILE--
<?php
$rows = [
    // "|6": e-ogonek and a-ogonek default columns.
    'e/a ogonek' => 'cc' . str_repeat('jęją', 100),
    // "3|4": t-cedilla and t-comma, every column.
    't cedilla/comma' => 'jęją' . str_repeat('ţţțț', 150),
    // "4|5": c and ch, every column.
    'c/ch' => 'jęją' . str_repeat('chchchc', 150),
    // "4|94": rs and rz, every column.
    'rs/rz' => 'jęją' . str_repeat('rsrsrzrz', 150),
    // "" (one empty alternative): a and e after the first letter.
    'a/e empty' => 'cc' . str_repeat('jęją', 10) . str_repeat('aoeo', 300),
];
foreach ($rows as $name => $input) {
    try {
        $codes = dm_soundex($input);
        printf("%s: %d %s %s..%s\n", $name, count($codes), md5(implode(',', $codes)),
            $codes[0], $codes[count($codes) - 1]);
    } catch (ValueError $e) {
        printf("%s: %s\n", $name, $e->getMessage());
    }
}
try {
    var_dump(dm_soundex_match($rows['e/a ogonek'], 'cc' . str_repeat('jąję', 100)));
} catch (ValueError $e) {
    echo "match: ", $e->getMessage(), "\n";
}
?>
--EXPECT--
e/a ogonek: 128 f6a715747916b2e6f4399c53dfb15d13 400000..566000
t cedilla/comma: 82 13c23e6b14908a7f4ea6889d43de12cd 130000..464640
c/ch: 82 62887b12a9705319b1fceeff6db04941 140000..464650
rs/rz: 46 bfe63dc63d233915179d495f69c9a8a6 140000..464694
a/e empty: 128 7bd2538a836c7bb9b562611f0a5c90bb 400000..564000
bool(true)
