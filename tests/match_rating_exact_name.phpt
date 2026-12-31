--TEST--
match_rating_compare(): exact raw matches retain the trivial-input and binary rules
--EXTENSIONS--
phonetic
--FILE--
<?php
foreach (["", "A", "\0", "é", "\xDF", "\u{10000}"] as $name) {
    $copy = substr($name . 'x', 0, -1);
    var_dump(match_rating_compare($name, $name), match_rating_compare($name, $copy));
}
foreach (["Smith", str_pad("Smith", 256), str_repeat("\0", 256),
          str_repeat(" -", 128), "Smi\0th", "\xE1\x80", "é!", "\u{10000}X"] as $name) {
    $copy = substr($name . 'x', 0, -1);
    var_dump(match_rating_compare($name, $name), match_rating_compare($name, $copy));
}
foreach ([31, 32, 33, 127, 128, 256] as $len) {
    $a = str_repeat(" ", $len);
    $duplicate = substr($a . "x", 0, -1);
    $b = str_repeat(" ", $len - 1) . "-";
    if (!match_rating_compare($a, $duplicate) || match_rating_compare($a, $b)
            || match_rating_compare($b, $a)
            || match_rating_compare($a, $a . " ")
            || match_rating_compare($a . " ", $a)) {
        echo "bad equality at $len bytes\n";
    }
}
var_dump(match_rating_compare("Smith", "SMITH"),
         match_rating_compare(str_pad("Smith", 256), str_pad("SMITH", 256)),
         match_rating_compare("!!!", "???"),
         match_rating_compare("Karl", "Alessandro"));
?>
--EXPECT--
bool(false)
bool(false)
bool(false)
bool(false)
bool(false)
bool(false)
bool(false)
bool(false)
bool(false)
bool(false)
bool(false)
bool(false)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(false)
bool(false)
