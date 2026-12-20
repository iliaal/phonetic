--TEST--
NYSIIS compares identical names only when they contain an ASCII letter
--EXTENSIONS--
phonetic
--FILE--
<?php
foreach ([
    'Smith' => true,
    'Élodie' => true,
    'ÉÅØ' => false,
    'Иванов' => false,
    '123-[~{' => false,
    str_repeat('-', 127) => false,
    str_repeat('-', 128) => false,
    str_repeat('-', 126) . 'Z' => true,
    str_repeat('-', 127) . 'A' => true,
    str_repeat('Saint-Pierre ', 12) => true,
] as $name => $expected) {
    $copy = substr($name . '!', 0, -1);
    foreach ([-1, 0, 1, 6, PHP_INT_MAX] as $maxLength) {
        if (nysiis_match($name, $copy, $maxLength) !== $expected) {
            echo "incorrect comparison at ", strlen($name), " bytes, limit $maxLength\n";
        }
    }
}
echo "ok\n";
?>
--EXPECT--
ok
