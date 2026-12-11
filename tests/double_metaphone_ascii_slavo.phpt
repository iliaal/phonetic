--TEST--
Double Metaphone keeps the same Slavo-Germanic rules for ASCII and folded names
--EXTENSIONS--
phonetic
--FILE--
<?php
foreach ([
    "waz", "kaz", "aczaz", "acaz",
    "awáz", "acλzaz", "àwaz",
    "aczaz" . str_repeat(" ", 113),
    "aczaz" . str_repeat(" ", 121),
    "aczaz" . str_repeat(" ", 122),
] as $name) {
    echo implode("/", double_metaphone($name)), " ",
        double_metaphone_match($name, strtoupper($name)), PHP_EOL;
}
?>
--EXPECT--
AS/FTS 2
KS/KTS 2
ASS/AXTS 2
AKS/AKS 2
AS/ATS 2
ASS/AXTS 2
AS/ATS 2
ASS/AXTS 2
ASS/AXTS 2
ASS/AXTS 2
