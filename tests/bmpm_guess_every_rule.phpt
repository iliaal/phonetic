--TEST--
bmpm(): language guessing applies every rule wherever its pattern can and cannot match
--EXTENSIONS--
phonetic
--FILE--
<?php
/* Spells names from each vendored language rule and works out the guessed
 * languages with PCRE. A single language must encode like that language when
 * forced. The digest, recorded before rules were bucketed by literal, also
 * covers the names that several languages fit. */
$dir = dirname(__DIR__) . '/vendor/commons-codec-bm/bm/';
$types = ['gen' => BMPM_GENERIC, 'ash' => BMPM_ASHKENAZI, 'sep' => BMPM_SEPHARDIC];

function rows(string $file): array {
    $text = preg_replace(['~/\*.*?\*/~s', '~//.*~'], '', file_get_contents($file));
    return array_values(array_filter(array_map('trim', explode("\n", $text)), 'strlen'));
}

/* Take the $pick-th member of each character class, modulo its size. */
function spell(string $pattern, int $pick): string {
    return preg_replace_callback('/\[([^\]]*)\]/u', function ($m) use ($pick) {
        $set = preg_split('//u', $m[1], -1, PREG_SPLIT_NO_EMPTY);
        return $set[$pick % count($set)];
    }, trim($pattern, '^$'));
}

foreach ($types as $name => $type) {
    $langs = rows("$dir{$name}_languages.txt");
    $rules = [];
    foreach (rows("$dir{$name}_lang.txt") as $row) {
        [$pattern, $list, $accept] = preg_split('/\s+/', $row);
        $rules[] = [$pattern, array_intersect($langs, explode('+', $list)), $accept === 'true'];
    }
    $hash = hash_init('sha256');
    $names = $single = $wrong = 0;
    $matched = [];
    foreach ($rules as [$pattern]) {
        for ($pick = 0; $pick < 3; $pick++) {
            $core = spell($pattern, $pick);
            $letters = preg_split('//u', $core, -1, PREG_SPLIT_NO_EMPTY);
            /* Alone, at the start, end and middle, twice, reversed, and without its last letter. */
            foreach ([$core, "{$core}b", "b$core", "b{$core}b", "$core$core",
                    implode('', array_reverse($letters)),
                    implode('', array_slice($letters, 0, -1))] as $input) {
                $guess = $langs;
                foreach ($rules as $i => [$p, $set, $accept]) {
                    if (preg_match('~' . str_replace('$', '\z', $p) . '~u', $input)) {
                        $matched[$i] = true;
                        $guess = $accept ? array_intersect($guess, $set) : array_diff($guess, $set);
                    }
                }
                $out = bmpm($input, $type, BMPM_EXACT);
                hash_update($hash, "$input=$out\n");
                $names++;
                if (count($guess) === 1) {
                    $single++;
                    if ($out !== bmpm($input, $type, BMPM_EXACT, reset($guess))) {
                        $wrong++;
                    }
                }
            }
        }
    }
    echo "$name: ", count($matched), '/', count($rules), " rules matched, $names names, ",
        "$single of one language, $wrong wrong\n", hash_final($hash), "\n";
}
?>
--EXPECT--
gen: 253/253 rules matched, 5313 names, 2714 of one language, 0 wrong
ad16975207884e0b344823ab433968e98162891fc281ac77ffe0d0605baac3fb
ash: 172/172 rules matched, 3612 names, 1765 of one language, 0 wrong
da6e7be005f8faaca2a775ce57d1ff88dcc7ebd7b8f52636c9ee7d08fb20b707
sep: 72/72 rules matched, 1512 names, 702 of one language, 0 wrong
ee2234af58a5c32c3613ab90b4f9ad40d9f93e2622e1d1597b51da564256cacb
