<?php
/**
 * Benchmark for the ASCII final-ruleset path in bmpm()/bmpm_match().
 *
 * Loads its inputs from the repository (scripts/oracle/parity/words.txt and
 * tests/bmpm_corpus.inc), times each workload for --reps repetitions, and
 * prints the median nanoseconds per call with a SHA-256 checksum of the
 * outputs, so interleaved runs of two builds can be compared for both speed
 * and byte-identical output.
 *
 * Usage:
 *   php -n -d extension=modules/phonetic.so scripts/bench_bmpm_final.php [--reps=N] [--json]
 *
 * Default output is one TSV line per workload:
 *   workload  median_ns_per_call  min_ns_per_call  max_ns_per_call  calls_per_rep  checksum
 */

$reps = 15;
$json = false;
foreach (array_slice($argv, 1) as $arg) {
    if (preg_match('/^--reps=(\d+)$/', $arg, $m) && (int) $m[1] > 0) {
        $reps = (int) $m[1];
    } elseif ($arg === '--json') {
        $json = true;
    } else {
        fwrite(STDERR, "usage: bench_bmpm_final.php [--reps=N] [--json]\n");
        exit(1);
    }
}

$root = dirname(__DIR__);
$words = array_values(array_filter(array_map('trim', file($root . '/scripts/oracle/parity/words.txt')), 'strlen'));
require $root . '/tests/bmpm_corpus.inc';
$corpus = bmpm_corpus(400, 20261114);

$pairs = [];
$nw = count($words);
for ($i = 0; $i < $nw; $i++) {
    $pairs[] = [$words[$i], $words[($i + 1) % $nw]];
    $pairs[] = [$words[$i], $words[($i + 7) % $nw]];
}

/* Each workload returns the list of outputs for one full pass over its inputs. */
$workloads = [
    'oracle_en' => [3, static function () use ($words): array {
        $out = [];
        foreach ($words as $w) {
            $out[] = bmpm($w, BMPM_GENERIC, BMPM_APPROX, 'english');
        }
        return $out;
    }],
    'bmpm_match' => [2, static function () use ($pairs): array {
        $out = [];
        foreach ($pairs as [$a, $b]) {
            $out[] = bmpm_match($a, $b, BMPM_GENERIC, BMPM_APPROX) ? '1' : '0';
            $out[] = bmpm_match($a, $b, BMPM_ASHKENAZI, BMPM_EXACT) ? '1' : '0';
        }
        return $out;
    }],
    'oracle_exact' => [3, static function () use ($words): array {
        $out = [];
        foreach ($words as $w) {
            $out[] = bmpm($w, BMPM_GENERIC, BMPM_EXACT);
        }
        return $out;
    }],
    'oracle_approx' => [3, static function () use ($words): array {
        $out = [];
        foreach ($words as $w) {
            $out[] = bmpm($w, BMPM_GENERIC, BMPM_APPROX);
        }
        return $out;
    }],
    'sep_oracle' => [3, static function () use ($words): array {
        $out = [];
        foreach ($words as $w) {
            $out[] = bmpm($w, BMPM_SEPHARDIC, BMPM_APPROX);
        }
        return $out;
    }],
    'ash_oracle' => [3, static function () use ($words): array {
        $out = [];
        foreach ($words as $w) {
            $out[] = bmpm($w, BMPM_ASHKENAZI, BMPM_APPROX);
        }
        return $out;
    }],
    'corpus' => [1, static function () use ($corpus): array {
        $out = [];
        foreach ([BMPM_GENERIC, BMPM_ASHKENAZI, BMPM_SEPHARDIC] as $nt) {
            foreach ([BMPM_APPROX, BMPM_EXACT] as $acc) {
                foreach ($corpus as $w) {
                    $out[] = bmpm($w, $nt, $acc);
                }
            }
        }
        return $out;
    }],
    'dm_control' => [3, static function () use ($words): array {
        $out = [];
        foreach ($words as $w) {
            $out[] = implode('|', dm_soundex($w));
        }
        return $out;
    }],
];

$results = [];
foreach ($workloads as $name => [$loops, $fn]) {
    $callsPerPass = $name === 'bmpm_match' ? 2 * count($pairs)
        : ($name === 'corpus' ? 6 * count($corpus) : count($words));
    $fn(); /* warm-up */
    $samples = [];
    $sum = null;
    for ($r = 0; $r < $reps; $r++) {
        $t0 = hrtime(true);
        for ($l = 0; $l < $loops; $l++) {
            $out = $fn();
        }
        $t1 = hrtime(true);
        $samples[] = ($t1 - $t0) / ($loops * $callsPerPass);
        $h = hash('sha256', implode("\n", $out));
        if ($sum === null) {
            $sum = $h;
        } elseif ($sum !== $h) {
            fwrite(STDERR, "$name: output changed between repetitions\n");
            exit(1);
        }
    }
    sort($samples);
    $n = count($samples);
    $median = $n % 2 ? $samples[intdiv($n, 2)] : ($samples[$n / 2 - 1] + $samples[$n / 2]) / 2;
    $results[$name] = [
        'median_ns' => round($median, 2),
        'min_ns' => round($samples[0], 2),
        'max_ns' => round($samples[$n - 1], 2),
        'calls_per_rep' => $loops * $callsPerPass,
        'checksum' => $sum,
    ];
}

if ($json) {
    echo json_encode(['reps' => $reps, 'php' => PHP_VERSION, 'workloads' => $results], JSON_PRETTY_PRINT), "\n";
} else {
    foreach ($results as $name => $r) {
        printf("%s\t%.2f\t%.2f\t%.2f\t%d\t%s\n", $name, $r['median_ns'], $r['min_ns'], $r['max_ns'], $r['calls_per_rep'], $r['checksum']);
    }
}
