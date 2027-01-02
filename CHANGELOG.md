# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Fixed

- DM Soundex encoding and matching stop after deferred memory-limit errors
  while growing the cleaned-input buffer, branch sets or their indexes,
  releasing live scratch storage before returning to PHP.

- Double Metaphone encoding and matching stop allocating and release live
  buffers after a deferred PHP memory-limit error, rather than continuing
  until the hard memory limit terminates the process without shutdown.

- NYSIIS encoding and matching stop after deferred PHP memory-limit errors
  and release the scratch keys and any partial output. Oversized input no
  longer continues allocating through the deferred error until the hard
  memory limit terminates the process without shutdown.

### Performance

- `match_rating_compare()` checks byte-exact equality before ASCII case folding
  for equal-length inputs of at least 32 bytes, after the existing trivial-input
  rejection. In the bundled 57-name parity list padded to 256 bytes, distinct
  copies used 83.0% less CPU; a mixed batch of exact copies, case variants and
  adjacent names used 36.2% less (median paired reductions, seven alternating
  process pairs, PHP 8.4.28 on AMD EPYC 9V74 Linux x86-64). Unpadded controls
  showed no reliable change; unrelated padded pairs had a noisy 4.7% median
  slowdown. Comparison results are unchanged.

- `nysiis_match()` compares scratch keys directly for non-identical
  operands when either raw input exceeds 127 bytes. It keeps only the first
  encoded key before allocating the second scratch area; short keys fit on
  the stack. On 114 pairs from the bundled 57-name parity list (adjacent
  names and lowercase/hyphen variants) synthetically padded to 256 bytes,
  median paired CPU reductions were 15.6% for right spaces, 15.2% for right
  NULs and 13.3% for left spaces (PHP 8.4.28, AMD EPYC 9V74 Linux x86-64,
  seven alternating process pairs), with incremental peak PHP memory
  falling from 64 bytes to zero. Unpadded and long-letter controls had
  overlapping timing ranges. Keys, match results and empty-key rejection
  are unchanged.
- `match_rating()` and `match_rating_compare()` skip complete eight-byte
  words of ASCII spaces and tabs at either edge of inputs of at least 32
  bytes during encoding, sharing the existing DM Soundex padding helper.
  Raw equality and trivial-input checks are unchanged. Comparing adjacent
  names from the bundled 57-name parity list, synthetically padded to 256
  bytes, used 69.9% less CPU for spaces and 72.5% less for mixed spaces/tabs
  (median paired reductions across seven alternating process pairs, PHP
  8.4.28, AMD EPYC 9V74 Linux x86-64). Unpadded and full-width controls
  showed no reliable improvement; keys and match results are unchanged.

- `double_metaphone()` and `double_metaphone_match()` reserve and fold long
  all-ASCII inputs in one buffer allocation when the raw input exceeds the
  126-byte stack capacity (after the two-byte prefix) and fits the folded
  input limit. UTF-8 and malformed-byte fallback retain their previous path.
  Matching 57 pairs from the bundled parity word list, synthetically padded
  to 256 bytes, took 659.72 ns instead of 924.81 ns per pair (28.7% less CPU;
  medians of seven alternating process pairs, PHP 8.4.28, AMD EPYC 9V74 Linux
  x86-64). Unpadded ASCII names showed a small 2.3% median slowdown; ordinary
  short Unicode names showed no clear gain. Encodings and matches are unchanged.

- `nysiis()` and `nysiis_match()` trim discarded edge bytes before sizing the
  scratch buffer when an input exceeds 127 raw bytes and either edge is not
  an ASCII letter. Runs of eight spaces or NULs are skipped together; interior
  bytes and full-length keys retain their behavior. Comparing adjacent names
  from the bundled 57-name parity word list with synthetic 256-byte
  right-padded fields took 157.62 ns instead of 436.48 ns per pair (63.9% less
  CPU, PHP 8.4.28, AMD EPYC 9V74 Linux x86-64), and incremental peak PHP heap
  was 64 instead of 384 bytes. Keys and match results are unchanged.
- `bmpm()` and `bmpm_match()` skip final rules that the next byte rules out and copy phoneme texts
  with fixed-size moves: 57 parity names encode in 1,336 ns, not 1,903 ns, per `bmpm()` call (median
  of 21 runs, PHP 8.3.6, Intel Xeon @ 2.30GHz Linux x86-64). Same codes.
- `bmpm()` and `bmpm_match()` look up language-guessing rules by a letter the rule needs: 57 parity
  names encode in 2,311 ns, not 2,747 ns, per call (fastest of 28 runs, PHP 8.3.6, Intel Xeon @
  2.80GHz x86-64). Same codes. Calls with a forced `$language` don't guess and don't change.
- `bmpm()` and `bmpm_match()` match final rulesets (`rule_type != BMPM_RULES`) whose pattern code points
  and non-regex context code points are all `< 128`, with `plen`, `nalts`, `sn`, and bucket count each
  `<= 255`, against byte-level tables instead of widening each phoneme to `uint32_t` (all 56 non-empty
  bundled final rulesets qualify; `CTX_REGEX` contexts match the byte segment directly via `bm_atoms_find8()`,
  without widening it; non-qualifying rulesets use the existing `uint32_t` fallback in `bm_final_transcribe()`).
  `scripts/bench_bmpm_final.php --reps=15`, median of 9 interleaved ABBA cycles (18 runs per build), pinned with
  `taskset -c 2`, both builds `-g -O2` with GCC 14.2.0, PHP 8.4.27, Intel(R) Xeon(R)
  Processor Linux x86-64: `oracle_en` 2,542.57 to 2,206.93 ns per call (-13.2% time),
  `ash_oracle` 1,990.49 to 1,754.19 ns (-11.9% time), `oracle_exact` 1,574.89 to 1,398.38 ns
  (-11.2% time), `oracle_approx` 2,836.82 to 2,543.59 ns (-10.3% time), `bmpm_match` 4,663.97 to
  4,251.03 ns (-8.9% time), `corpus` 2,630.31 to 2,404.03 ns (-8.6% time), `sep_oracle` 1,140.36 to
  1,042.43 ns (-8.6% time), and the untouched `dm_soundex` control 199.26 to 185.81 ns (-6.7% time,
  -13.45 ns layout shift). Same codes.
- For byte-identical names, `nysiis_match()` avoids encoding when the key is
  known to be nonempty; ambiguous A-initial names are encoded once. On Intel
  Xeon Platinum 8573C Linux x86-64 (PHP 8.4.28), 36 exact-duplicate surname
  pairs took 81.46 ns rather than 105.21 ns per pair. Mixed and distinct-only
  timings overlapped. Match results are unchanged.
- `match_rating_compare()` tracks removed positions with two bitmasks when
  comparing non-empty codices within the allowed length difference, after
  the raw equality check. On AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28),
  comparing 18 English name pairs took 76.56 ns instead of 86.56 ns per pair.
  Encodings and match results are unchanged.
- `bmpm()` and `bmpm_match()` check a rule's length and second code point before reading
  it and append unmatched final-pass bytes in runs: 57 parity names encode in 3,106 ns, not
  3,427 ns, per call (median of 31 runs, PHP 8.3.6, Intel Xeon @ 2.30GHz x86-64). Same codes.
- `nysiis_match()` compares keys in stack buffers when both operands are at
  most 127 bytes. NYSIIS also folds ASCII with one range check. Comparing 30 adjacent surname pairs at the default key length
  took 72.08 ns instead of 92.91 ns per pair (PHP 8.4.28, AMD EPYC 9V74
  Linux x86-64). Match results are unchanged.
- Loading the extension carves BMPM's per-rule tables from 64 KiB chunks, not
  about 14,700 separate allocations: `php -n -r ''` starts in 7.33 ms instead of
  7.80 ms (median of 3,000 runs, PHP 8.3.6, Linux x86-64, Intel Xeon @ 2.30GHz).
- `nysiis()` and `nysiis_match()` avoid copying replacement letters and
  checking the lookahead bounds in each transcode window. Comparing 180
  surname pairs took 19.88 µs instead of 22.42 µs on Linux x86-64
  (PHP 8.4.28); keys and match results are unchanged.
- `match_rating()` and `match_rating_compare()` do less work checking the
  first code point and clean ASCII name bytes with one lookup per byte that
  reaches the encoder. On mixed surnames, encoding drops from 51.8 to 36.1 ns
  per call on x86-64 and from 91.5 to 78.6 ns on aarch64, and comparison from
  85.8 to 65.8 ns and from 187.3 to 166.3 ns. Codes and match results are
  unchanged.
- `dm_soundex()` and `dm_soundex_match()` look up non-ASCII accent and
  ligature foldings by code point instead of scanning the folding table.
  Codes and match results are unchanged.
- `dm_soundex()` cleans ASCII bytes inline: 18 mixed surnames encode in 218 ns
  instead of 260 ns per call (median of 31 runs, PHP 8.3, x86-64 Intel Xeon
  @ 2.30GHz); `dm_soundex_match()` drops from 409 to 356 ns. Codes unchanged.
- Double Metaphone folds and classifies short ASCII names in one pass.
  With the default code length, `double_metaphone_match()` took 102.64 ns
  instead of 116.96 ns per call for 30 ASCII surname pairs on Linux x86-64
  (AMD EPYC 9V74, PHP 8.4.28). Codes and match results are unchanged.
- `dm_soundex()` tests each rule with one masked word compare and parses rule codes once: 105 surnames
  encode in 201 ns instead of 242 ns per call, and `dm_soundex_match()` on adjacent pairs in 338 ns instead
  of 439 ns (median of 5x31 runs, PHP 8.3, Linux x86-64, Intel Xeon Processor). Codes unchanged.
- `dm_soundex()` and `dm_soundex_match()` skip complete eight-byte edge
  words containing only ASCII spaces and tabs when input is at least 32
  bytes and begins or ends with one of those bytes. Comparing adjacent pairs
  of the bundled 57 parity names, synthetically padded to 256 bytes, took
  374.78 ns instead of 786.26 ns with right space padding (52.3% less CPU),
  386.02 ns instead of 709.53 ns with left space padding (45.6% less), and
  379.61 ns instead of 737.58 ns with alternating space/tab right padding
  (48.5% less), medians of seven alternating process pairs on PHP 8.4.28,
  AMD EPYC 9V74 Linux x86-64. Unpadded and interior-only padding controls
  had overlapping timings. Codes, matches and error behavior are unchanged.

## [0.5.0] - 2026-11-20

### Added

- Prebuilt PHP 8.6 binaries attached to releases: Linux (glibc x86_64 and
  arm64), macOS (arm64), and Windows DLLs (x64 and x86, TS and NTS).

### Fixed

- BMPM preserves the combining dot when lowercasing Turkish capital `İ`,
  matching Commons Codec rule contexts and encodings (for example, `İhsan`).
  `bmpm_match()` uses the corrected encoding; DM Soundex is unchanged.

### Performance

- BMPM extends phonemes in place for rules with one alternative and no
  language restriction, reuses one builder across each final pass, finds ASCII
  rule buckets and rulesets through tables built at startup, and sorts final
  sets of up to 32 phonemes by insertion. `bmpm()` and `bmpm_match()` take
  10-23% less time on a list of Latin-script surnames (Linux x86-64; GCC 12
  and 14, Clang 18). Encodings, matches, and budget errors are unchanged.
- BMPM rule contexts are classified and parsed once at startup instead of on
  every candidate rule match, and language guessing tests a rule's required
  letters with one bitmask check. `bmpm()` and `bmpm_match()` take about
  10-20% less time on Latin-script surnames. Matching rules are unchanged;
  `tests/bmpm_corpus_digest.phpt` pins the encodings of a generated corpus
  for each name type and accuracy, and for each named forced language at
  approximate accuracy.
- BMPM language guessing skips rules whose required non-ASCII letters are
  absent from the input, as it already did for ASCII letters. `bmpm()` runs
  15-25% faster on Latin-script surnames and 40-55% faster on accented and
  Cyrillic names; encoded output is unchanged.
- Daitch-Mokotoff Soundex orders each first-byte rule bucket longest-first at
  startup, allowing encoding to stop at the first matching pattern. Encoded
  codes, branch order, matching behavior, and resource limits are unchanged.
- Daitch-Mokotoff Soundex compares rule patterns inline after the bucket's
  first byte, and compares and hashes branch codes as one zero-padded 8-byte
  word instead of with `strcmp()` and a per-byte FNV-1a hash. `dm_soundex()`
  and `dm_soundex_match()` take about 13-20% less time on name lists. Codes,
  branch order, matches, work-budget errors, the input byte cap, and the
  128-branch cap are unchanged; `tests/dm_soundex_corpus_digest.phpt` pins the
  codes and matches of a generated corpus.
- Daitch-Mokotoff Soundex keeps the cleaned input in a 256-byte stack buffer
  and each branch set's first 8 branches inline, and tracks code-alternative
  lengths instead of calling `strlen()`, `memcmp()`, and `strcmp()` on
  replacements of at most 3 characters. `dm_soundex()` and
  `dm_soundex_match()` take about 15-21% less time on name lists. Longer
  cleaned inputs and larger sets move to heap storage. Codes, branch order,
  matches, work-budget errors, the input byte cap, and the 128-branch cap are
  unchanged; `tests/dm_soundex_corpus_digest.phpt` pins the codes and matches
  of a generated corpus.
- NYSIIS uses stack scratch space for inputs shorter than 128 bytes, avoiding
  a temporary heap allocation in both `nysiis()` and `nysiis_match()`. Longer
  inputs keep the heap-backed path; encoded keys and length limits are unchanged.
- `bmpm_match()` compares a single indexed phonetic token directly instead of
  building a hash table, avoiding temporary table and token-key allocations.
  Grouped output and exact token boundaries retain the same matching behavior.
- Double Metaphone folds input and builds both codes in 128-byte stack
  buffers that move to the heap only when they fill, and `double_metaphone()`
  inserts its `primary` and `alternate` keys as strings interned at startup.
  `double_metaphone()` and `double_metaphone_match()` take about 42-45% less
  time on name lists. Codes and match results are unchanged;
  `tests/double_metaphone_corpus_digest.phpt` pins them for a generated
  corpus at several code lengths.

## [0.4.6] - 2026-10-26

### Fixed

- The 0.4.5 prebuilt Linux and macOS binaries failed on PHP 8.4 releases
  before 8.4.27 and PHP 8.5 releases before 8.5.12 with
  `undefined symbol: smart_str_ferealloc`, because they were compiled against
  newer PHP headers. Prebuilt binaries are now compiled against the oldest
  patch release of each PHP minor (8.4.1 and 8.5.0), and the release workflow
  rejects a binary that imports a symbol that release does not export or that
  fails to load and run on the oldest and newest patch. Source builds were
  unaffected.

## [0.4.5] - 2026-10-26

### Performance

- Double Metaphone encodes directly from its padded folding buffer instead of
  allocating a second full-input copy. Both the encoder and match helper retain
  their existing keys, matching rules, and folded-input limit.

### Fixed

- `bmpm_match()` no longer treats identical prefixed inputs as a match when
  their encoding contains only empty prefix groups, with no phonetic tokens.
  Regression coverage: `tests/bmpm_match_empty_prefix.phpt`.
- CI test guards preserve failing runner exit statuses in ASAN and Windows
  jobs, including the Windows release build, even after a passing test summary.

## [0.4.4] - 2026-10-12

### Changed

- `bmpm()` / `bmpm_match()`: resource-budget overruns now throw catchable
  `ValueError` exceptions instead of terminating the request with `E_ERROR`.
  Callers can catch the exception and continue; normal `finally` blocks and
  object cleanup run. Short inputs can still exceed a budget.
- Match Rating streams encoding into a six-byte codex, using constant temporary
  memory even for long inputs in `match_rating()` and `match_rating_compare()`.
- Daitch-Mokotoff Soundex stops applying rules once every branch has its final
  six digits, avoiding unnecessary suffix work without changing code order.
- Daitch-Mokotoff Soundex reuses unchanged branch transitions for repeated
  branching rules, avoiding repeated work while preserving code order and
  the 4096-byte input limit.
- `dm_soundex()` / `dm_soundex_match()`: capped executed branch/replacement
  expansions at 32,768 per encoded operand, excluding reused transitions.
  Inputs that exceed this budget now throw catchable `ValueError` exceptions
  without returning partial codes. Match operands have independent budgets;
  in-budget encodings retain their code order and 128-branch cap.
- NYSIIS stops transcoding once the requested key prefix is stable, avoiding
  unnecessary suffix work while preserving final cleanup and unlimited output.
- NYSIIS compacts its key in the existing cleaned-input buffer, avoiding a
  second input-sized temporary allocation without changing encoded keys.

### Fixed

- `bmpm()` / `bmpm_match()`: capped serialized output at 256 times the original
  input byte length, including separators and prefix punctuation. Each match
  operand has its own cap. Oversized output raises `ValueError` without returning
  a partial encoding.
- Documented the exact BMPM resource counters and corrected the vendored Hebrew
  helper-file description: no loaded rule set includes those files.
- The arginfo consistency guard rejects octal, nonliteral, incomplete, or
  duplicate BMPM accuracy declarations instead of accepting decimal-looking values.
- `bmpm()` / `bmpm_match()` / `dm_soundex()` / `dm_soundex_match()`: fold the
  Unicode KELVIN SIGN (U+212A) to lowercase ASCII `k`, matching Commons Codec.

## [0.4.3] - 2026-09-04

### Fixed

- CI: Windows lanes locate the lane-matching `php.exe` instead of assuming
  `build/php-bin/php.exe`; release gates reuse the located binary.


## [0.4.2] - 2026-09-04

### Changed

- `bmpm_match()`: each operand gets a full per-encode work allowance instead of
  sharing one budget, so two individually-legal inputs no longer fail together.
- `dm_soundex()` / `dm_soundex_match()`: branch-set saturation keeps the first
  128 distinct codes (deterministic) instead of raising `E_ERROR`.
- Rule data: Daitch-Mokotoff tables moved from `src/bmpm_data.h` to generated
  `src/dm_data.h` (contents identical); the generator validates language rows.
- Oracle parity matrix grows to 684 rows with a forced-language BMPM mode.

### Fixed

- CI: warning gate no longer masks `make` failures; Windows job fails closed on
  all-SKIP; `timeout-minutes` everywhere; warnings gated on macOS and Windows.
- Parity checker: fixture tests for every fail-closed guard; exact oracle pins
  in budget tests; golden regen-and-diff runs in CI.
- Docs: MRA identical-raw exception, stub `@throws`/fatal notes, dead `J`
  advance removed from `double_metaphone()` (no behavior change).


## [0.4.1] - 2026-08-30

### Security

- `bmpm()` / `bmpm_match()`: cap each encode's phoneme set, output, text copying,
  and language-guess work, failing hard on crafted super-linear input (CWE-400;
  E_ERROR fatal, not ValueError).
- `dm_soundex()` / `dm_soundex_match()`: cap the live branch set at 128 distinct
  codes, so fork-alternation input can't fork to ~1700 codes and burn CPU (CWE-400).

### Changed

- `dm_soundex()`: fail hard on corrupt DM rule data instead of silently
  clipping over-cap code alternatives, matching the BMPM engine.

## [0.4.0] - 2026-07-26

### Changed

- BREAKING: `BMPM_APPROX` is now `10` and `BMPM_EXACT` is now `20` (were `1`
  and `2`), so they no longer overlap the name-type values `0`/`1`/`2` and a
  misplaced `bmpm($name, BMPM_APPROX)` is rejected. Only code passing the
  integers `1`/`2` as `$accuracy` needs updating.
- `bmpm()` / `bmpm_match()`: forced `$language = "any"` now raises `ValueError`;
  it is the default ruleset label. Pass an empty string for auto-detect.
- `double_metaphone()`: stops encoding once both codes reach `max_length`. Same
  results, less work on long inputs.
- Match helpers skip the second encode when the first operand is unencodable or
  the two operands are identical.
- `bmpm()`: `BMPM_MAX_PREFIX_DEPTH` lowered from 16 to 6, bounding the prefix
  dual-encode fan-out. Still above realistic name nesting.
- `bmpm()` MINIT hard-fails on an oversize generated language list, language
  bracket, or phoneme alternative list instead of silently clipping it.
- Internal BMPM rule-type tokens renamed to `BMPM_RT_APPROX` / `BMPM_RT_EXACT`
  so they cannot collide with the public accuracy constants.
- Shared `PHONETIC_MAX_RULED_INPUT` (4096) for BMPM and DM Soundex caps;
  generated `DMS_CAP_*` macros size DM replacement alt buffers.
- `match_rating_compare()`: skip second encode when the first cleans to empty.
- `config.w32`: require PHP 8.1+ (parity with `config.m4`).
- Docs: forced-language API note; Double Metaphone unmapped non-ASCII fold;
  DM index example queries every non-`000000` code; LICENSE Section 2.
- CI: PIE smoke pins a false `bmpm_match` and Double Metaphone match strengths;
  Windows jobs assert `php_phonetic.dll` was produced after the builder step.
- `scripts/check_arginfo.php` locks `PH_BMPM_*` accuracy ints to the stub;
  smoke no longer hardcodes the version string; regen_arginfo docs fixed.
- `scripts/regen_arginfo.sh`: prefers `$HOME/php-install-PHP-8.1/bin/php` when
  `PHP_BIN` is unset; documents tokenizer/gen_stub requirements.

### Fixed

- `double_metaphone()`: JOSE/SAN `J` branch no longer applies the double-J
  advance (Commons Codec `handleJ` advances by 1 on that arm only).
- `double_metaphone_match()`: a code counts as unencodable only when both the
  primary and the alternate are empty, so `"-EW"` (`""`/`"F"`) still crosses at
  strength `1` in either argument order.
- `dm_soundex()`: U+0085 is kept, not stripped. Java's `Character.isWhitespace`
  excludes it, so Commons Codec keeps it too.
- `bmpm()` MINIT: zero-initialize ruleset/language indexes so a mid-build abort
  cannot free garbage pointers on unload.
- `bmpm()`: overflow-safe allocation for phoneme-set growth and prefix pair
  buffers.
- `bmpm()`: the final-rule merge sorts once instead of an O(R²) insert-sort, and
  hashes duplicates only when the phoneme texts are wide enough to pay for it.
- `bmpm()`: rule-matching inner loops compare code points inline again; routing
  1-3 element compares through `memcmp()` cost 5-6% of encode time.
- `nysiis()`: corrected a source comment that claimed parity with Commons Codec's
  `SoundexUtils.clean`; the ASCII-only cleaning is a deliberate restriction.
- `scripts/gen_bmpm_data.php`: `src/bmpm_data.h` is written to a temp file and
  renamed into place, so an interrupted run can't leave a truncated header.
- Docs: Cyrillic lowercasing is `bmpm()`-only; DM `"000000"` dual meaning; MRA
  identity short-circuit; forced-language `"any"`; NFC vs NFD.
- Docs/tests: empty/unencodable match contracts, BMPM validation and accuracy
  values, `bmpm_match` accuracy forwarding, and word-final `J` alternate space.
- Tests: match-helper oracle pins, cleaned-empty identity pins, multi-code
  `dm_soundex_match`, dual-sentinel, MRA first3+last3, SEPHARDIC/`any` errors.

## [0.3.0] - 2026-07-09

### Fixed

- `double_metaphone()`: four rules now follow the published Philips algorithm
  (`thumb` `0M|TM`, `high`/`hugh` `H`, `jose` `HS|HS`, `mooch` `MK`).
- `double_metaphone()`: leading/trailing whitespace (any byte `<= U+0020`) is
  trimmed, so `"\tOtto"` and `"\nKNIGHT"` keep their word-start anchors.
- `double_metaphone()`: `-gier` uses the French soft-G branch anywhere, not only
  word-final, so `brigier` codes `PRJ|PRJR` and `angiera` codes `ANJR|ANJR`.
- `double_metaphone()`: malformed UTF-8 folds byte-wise instead of swallowing
  the letters after a stray lead byte.
- UTF-8 decoding (all encoders): overlong, UTF-16 surrogate, and above-U+10FFFF
  sequences fold the lead byte to Latin-1 rather than decoding as a code point.
- `bmpm()` and `dm_soundex()`: U+1E9E (`ẞ`) folds to `ß`, so `STRAẞE` encodes
  like `Straße`.
- `bmpm_match()`: token intersection handles the `(remainder)-(combined)` prefix
  group syntax, so `bmpm_match("van Smith", "Smith")` is true.
- `bmpm()` / `bmpm_match()`: a forced `$language` is honoured inside the
  prefix/`d'` split (deliberate divergence from Commons Codec).
- `bmpm()` / `bmpm_match()`: the invalid-`$language` exception preview is
  binary-safe (non-printables as `?`) and bounded to 32 bytes.
- `bmpm()`: leading/trailing control characters (`<= U+0020`) are trimmed.
- `dm_soundex_match()`: two inputs that match no rule no longer compare equal via
  the padded `"000000"` sentinel.
- U+0130 (`İ`) lower-cases to `i` in `bmpm()` and `dm_soundex()`, so `İstanbul`
  matches `istanbul`.

### Security

- `match_rating()` and `match_rating_compare()` no longer write past the clean
  buffer on a bare Latin-1 `0xDF` that expands to `SS`.
- `bmpm()` and `bmpm_match()` reject input over 4096 bytes with a `ValueError`,
  matching the Daitch-Mokotoff cap.

### Changed

- The five comparison helpers' parameters are named `$a`/`$b` (affects
  named-argument calls only).
- `composer.json` license is the SPDX expression `BSD-3-Clause AND Apache-2.0`
  (was a disjunctive array).
- The README BMPM token-splitting recipe splits on `(`, `)`, `|`, `-` with
  `PREG_SPLIT_NO_EMPTY`, matching `bmpm_match()`'s tokenizer.
- Performance: `bmpm()` decodes input once and pre-parses rules at init;
  Double Metaphone, Daitch-Mokotoff, and NYSIIS drop per-call allocations.

### For contributors

- macOS CI builds with `--enable-phonetic-dev`, enforcing the same warning-clean
  build as Linux.
- Generated BMPM table decoding fails module init if a checked-in table exceeds
  the C buffer caps.
- CI preflights `extension_loaded("phonetic")` and fails on any
  skipped/borked/leaked test, so a silent load failure can't pass green.
- `scripts/pie-smoke.sh` disables automatic manual-build fallback when the
  post-install module check fails (opt in with `ALLOW_MANUAL_FALLBACK=1`).

## [0.2.0] - 2026-06-30

### Added

- `nysiis(string $string, int $max_length = 6): string`. NYSIIS encoder (clean-room), with parity to Apache Commons Codec's `Nysiis`. `$max_length <= 0` returns the full, non-truncated key.
- `match_rating(string $string): string`. Match Rating Approach codex (clean-room), with parity to Apache Commons Codec.
- `double_metaphone_match(string $a, string $b, int $max_length = 4): int`. Double Metaphone match strength: `2` when the primary keys agree, `1` when an alternate key crosses, `0` for no match.
- `bmpm_match(string $a, string $b, int $name_type = BMPM_GENERIC, int $accuracy = BMPM_APPROX, string $language = ""): bool`. True when two names share a Beider-Morse phoneme token.
- `dm_soundex_match(string $a, string $b): bool`. True when two names share a Daitch-Mokotoff code.
- `nysiis_match(string $a, string $b, int $max_length = 6): bool`. True when two names produce the same NYSIIS key.
- `match_rating_compare(string $a, string $b): bool`. Match Rating Approach homophone test (`isEncodeEquals`), applying the length and minimum-rating rules.
- Prebuilt binaries attached to releases: Linux (glibc x86_64 and arm64) and macOS (arm64) for PHP 8.4 and 8.5, alongside the existing Windows DLLs.

### Fixed

- `match_rating()`: count UTF-8 code points, not bytes, in the trivial-input
  guard, so a lone multi-byte letter has no code (`match_rating("é")` is now `""`).
- `match_rating()`: expand `ß` to `SS` before folding accents, so
  `match_rating("Straße")` returns `"STRS"`.

### Security

- `dm_soundex()` and `dm_soundex_match()`: reject input over 4096 bytes with a
  `ValueError`, so untrusted long input cannot become a multi-second CPU sink.
- `bmpm()`: skip and reject zero-length rule patterns, closing a latent
  infinite-loop path against a corrupted rule set.

### Performance

- `dm_soundex()`: O(1) hashed branch-set dedup for branchy input (threshold-gated
  so short names keep the linear path), making long input scale linearly.
- `match_rating_compare()`: stack scratch buffer in the comparison pass instead of
  two heap allocations per call.

## [0.1.0] - 2026-06-30

### Added

- `double_metaphone(string $string, int $max_length = 4): array`. Clean-room Double Metaphone (Lawrence Philips), returning `['primary' => …, 'alternate' => …]`.
- `bmpm(string $string, int $name_type = BMPM_GENERIC, int $accuracy = BMPM_APPROX, string $language = ""): string`. Beider-Morse Phonetic Matching, with parity to Apache Commons Codec's default `BeiderMorseEncoder`. Constants: `BMPM_GENERIC`, `BMPM_ASHKENAZI`, `BMPM_SEPHARDIC`, `BMPM_APPROX`, `BMPM_EXACT`.
- `dm_soundex(string $string): array`. Daitch-Mokotoff Soundex (branching mode), returning the distinct 6-digit codes, with parity to Apache Commons Codec.
- Beider-Morse and Daitch-Mokotoff rule data vendored from Apache Commons Codec (Apache-2.0). Requires PHP 8.1+.

### Fixed

- `double_metaphone()`: skip non-letter bytes instead of duplicating the previous
  phoneme (matching Commons Codec), so `"Smith-Jones"` codes like `"Smith Jones"`.
- `double_metaphone()`: locale-independent ASCII uppercasing (no longer affected
  by `LC_CTYPE`, e.g. a Turkish locale).
- `bmpm()`: bounded the GENERIC `d'`/name-prefix recursion (`BMPM_MAX_PREFIX_DEPTH`)
  to prevent a native stack-overflow crash on crafted deeply-nested input.
- `bmpm()`: size the word buffers to the input instead of a fixed 64, so names
  with more than 64 words no longer silently drop the excess.
- `bmpm()`: lowercase Cyrillic-script input so raw Cyrillic names (e.g. `Иванов`)
  match Commons Codec. Greek script remains a known limitation (final-sigma).
- `bmpm()`: validate UTF-8 continuation bytes when decoding, so malformed
  multi-byte input decodes as single raw bytes, consistent with the other encoders.
- `bmpm()` and `double_metaphone()`: reject input longer than `INT_MAX` bytes,
  closing an integer-narrowing heap overflow reachable only with a multi-GB `memory_limit`.

### Performance

- `dm_soundex()`: first-byte rule dispatch index and load-time pattern lengths,
  about 5.6x faster encoding.
- `bmpm()`: pre-decode rule contexts at load, skip language-guess rules whose
  required literals are absent, and small-string-optimize phoneme text (~24% faster).

[Unreleased]: https://github.com/iliaal/phonetic/compare/0.5.0...HEAD
[0.5.0]: https://github.com/iliaal/phonetic/releases/tag/0.5.0
[0.4.6]: https://github.com/iliaal/phonetic/releases/tag/0.4.6
[0.4.5]: https://github.com/iliaal/phonetic/releases/tag/0.4.5
[0.4.4]: https://github.com/iliaal/phonetic/releases/tag/0.4.4
[0.4.3]: https://github.com/iliaal/phonetic/releases/tag/0.4.3
[0.4.2]: https://github.com/iliaal/phonetic/releases/tag/0.4.2
[0.4.1]: https://github.com/iliaal/phonetic/releases/tag/0.4.1
[0.4.0]: https://github.com/iliaal/phonetic/releases/tag/0.4.0
[0.3.0]: https://github.com/iliaal/phonetic/releases/tag/0.3.0
[0.2.0]: https://github.com/iliaal/phonetic/releases/tag/0.2.0
[0.1.0]: https://github.com/iliaal/phonetic/releases/tag/0.1.0
