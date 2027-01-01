/*
  +----------------------------------------------------------------------+
  | Copyright (c) 2026, Ilia Alshanetsky                                 |
  | Copyright (c) 2026, Advanced Internet Designs Inc.                   |
  +----------------------------------------------------------------------+
  | This source file is subject to the BSD 3-Clause license that is      |
  | bundled with this package in the file LICENSE.                       |
  +----------------------------------------------------------------------+
  | Author: Ilia Alshanetsky <ilia@ilia.ws>                              |
  +----------------------------------------------------------------------+
*/

/* NYSIIS, reimplemented from the published algorithm; Commons Codec is the oracle.
 * Unlike Commons Codec, cleaning keeps only ASCII letters. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdint.h>
#include <string.h>

#include "php.h"
#include "php_phonetic.h"

static zend_always_inline int ny_is_vowel(char c)
{
	return c == 'A' || c == 'E' || c == 'I' || c == 'O' || c == 'U';
}

static size_t ny_clean(const char *src, size_t len, char *out)
{
	size_t i, n = 0;
	for (i = 0; i < len; i++) {
		unsigned int c = (unsigned char) src[i] | 0x20u;
		if (c - 'a' <= 'z' - 'a') {
			out[n++] = (char) (c - ('a' - 'A'));
		}
	}
	return n;
}

/* Write lookahead replacements in place, so the next window sees them. */
static zend_always_inline char ny_transcode(char prev, char curr, char next, char aNext, char *at)
{
	if (curr == 'E' && next == 'V') {
		at[1] = 'F';
		return 'A';
	}
	if (ny_is_vowel(curr)) {
		return 'A';
	}
	switch (curr) {
	case 'Q': return 'G';
	case 'Z': return 'S';
	case 'M': return 'N';
	case 'K':
		if (next == 'N') { at[1] = 'N'; return 'N'; }
		return 'C';
	case 'S':
		if (next == 'C' && aNext == 'H') { at[1] = at[2] = 'S'; }
		break;
	case 'P':
		if (next == 'H') { at[1] = 'F'; return 'F'; }
		break;
	case 'H':
		if (!ny_is_vowel(prev) || !ny_is_vowel(next)) { return prev; }
		break;
	case 'W':
		if (ny_is_vowel(prev)) { return prev; }
		break;
	default:
		break;
	}
	return curr;
}

#define NY_LOCAL_CAP 129

/* Defer to the engine's fatal error after releasing all live scratch storage. */
static zend_always_inline bool ny_has_oom(void)
{
#ifdef ZEND_HAS_OOM
	return ZEND_HAS_OOM();
#else
	return false;
#endif
}

/* Most names fit on the stack; reserve space for two lookahead bytes. */
static zend_always_inline char *ny_buffer(size_t len, char local[NY_LOCAL_CAP])
{
	if (len <= NY_LOCAL_CAP - 2) {
		return local;
	}
	char *key = emalloc(len + 2);
	if (ny_has_oom()) {
		efree(key);
		return NULL;
	}
	return key;
}

static size_t ny_encode(const char *src, size_t srclen, zend_long max_length, char *s)
{
	char *key;
	size_t n, klen, i;
	zend_ulong stop_length = max_length > 0 ? (zend_ulong) max_length + 3 : (zend_ulong) -1;

	n = ny_clean(src, srclen, s);
	if (n == 0) {
		return 0;
	}

	/* Prefix substitutions are mutually exclusive and preserve length. */
	if (n >= 3 && s[0] == 'M' && s[1] == 'A' && s[2] == 'C') {
		s[1] = 'C';
	} else if (n >= 2 && s[0] == 'K' && s[1] == 'N') {
		s[0] = 'N';
	} else if (s[0] == 'K') {
		s[0] = 'C';
	} else if (n >= 2 && s[0] == 'P' && (s[1] == 'H' || s[1] == 'F')) {
		s[0] = 'F'; s[1] = 'F';
	} else if (n >= 3 && s[0] == 'S' && s[1] == 'C' && s[2] == 'H') {
		s[1] = 'S'; s[2] = 'S';
	}

	/* Last-character rules (EE|IE -> Y, then DT|RT|RD|NT|ND -> D). */
	if (n >= 2 && ((s[n - 2] == 'E' && s[n - 1] == 'E')
			|| (s[n - 2] == 'I' && s[n - 1] == 'E'))) {
		s[n - 2] = 'Y';
		n--;
	}
	if (n >= 2) {
		char a = s[n - 2], b = s[n - 1];
		if ((a == 'D' && b == 'T') || (a == 'R' && b == 'T') || (a == 'R' && b == 'D')
				|| (a == 'N' && b == 'T') || (a == 'N' && b == 'D')) {
			s[n - 2] = 'D';
			n--;
		}
	}

	/* The historical missing lookahead is a space. Pad after suffix rewrites. */
	s[n] = s[n + 1] = ' ';

	/* The key never grows past the current read position. Compact into s:
	 * writes behind i cannot affect later windows, and a write at i keeps
	 * the transcoded character needed as the next window's predecessor. */
	key = s;
	klen = 0;
	key[klen++] = s[0];

	for (i = 1; i < n; i++) {
		char prev = s[i - 1];
		char curr = s[i];
		char next = s[i + 1];
		char aNext = s[i + 2];
		s[i] = ny_transcode(prev, curr, next, aNext, s + i);
		if (s[i] != s[i - 1]) {
			key[klen++] = s[i];
			/* Final cleanup can touch the last three characters (AYS -> Y).
			 * Once those lie beyond the requested prefix, later output cannot
			 * affect the returned key. Nonpositive limits still encode fully. */
			if (klen >= stop_length) {
				break;
			}
		}
	}

	if (klen > 1) {
		char last = key[klen - 1];
		if (last == 'S') {
			klen--;
			last = key[klen - 1];
		}
		if (klen > 2 && key[klen - 2] == 'A' && last == 'Y') {
			key[klen - 2] = key[klen - 1];
			klen--;
		}
		if (last == 'A') {
			klen--;
		}
	}

	if (max_length > 0 && klen > (size_t) max_length) {
		klen = (size_t) max_length;
	}
	return klen;
}

/* NYSIIS ignores every non-ASCII-letter byte. For long fixed-width input
 * fields, remove padding before sizing the scratch buffer. Word-sized runs
 * of spaces or NUL padding are common; memcpy permits unaligned fields. */
static zend_always_inline int ny_padding_word(const char *src)
{
	uint64_t word;
	memcpy(&word, src, sizeof word);
	return word == UINT64_C(0x2020202020202020) || word == 0;
}

static zend_always_inline int ny_is_letter(unsigned char byte)
{
	return ((unsigned int) byte | 0x20u) - 'a' <= 'z' - 'a';
}

static zend_never_inline char *ny_encode_long(const char *src, size_t len,
	zend_long max_length, char local[NY_LOCAL_CAP], size_t *key_len)
{
	while (len >= sizeof(uint64_t) && ny_padding_word(src)) {
		src += sizeof(uint64_t);
		len -= sizeof(uint64_t);
	}
	while (len != 0 && !ny_is_letter((unsigned char) *src)) {
		src++;
		len--;
	}
	while (len >= sizeof(uint64_t) && ny_padding_word(src + len - sizeof(uint64_t))) {
		len -= sizeof(uint64_t);
	}
	while (len != 0 && !ny_is_letter((unsigned char) src[len - 1])) {
		len--;
	}

	char *key = ny_buffer(len, local);
	if (UNEXPECTED(key == NULL)) return NULL;
	*key_len = ny_encode(src, len, max_length, key);
	return key;
}

static zend_always_inline char *ny_encode_input(zend_string *input,
	zend_long max_length, char local[NY_LOCAL_CAP], size_t *key_len)
{
	const char *src = ZSTR_VAL(input);
	size_t len = ZSTR_LEN(input);
	if (len > NY_LOCAL_CAP - 2 &&
			(!ny_is_letter((unsigned char) src[0]) || !ny_is_letter((unsigned char) src[len - 1]))) {
		return ny_encode_long(src, len, max_length, local, key_len);
	}
	char *key = ny_buffer(len, local);
	if (UNEXPECTED(key == NULL)) return NULL;
	*key_len = ny_encode(src, len, max_length, key);
	return key;
}

static zend_string *ny_encode_string(zend_string *input, zend_long max_length)
{
	char local[NY_LOCAL_CAP];
	size_t len;
	char *key = ny_encode_input(input, max_length, local, &len);
	if (UNEXPECTED(key == NULL)) return NULL;
	zend_string *out = len != 0 ? zend_string_init(key, len, 0) : ZSTR_EMPTY_ALLOC();
	if (key != local) {
		efree(key);
	}
	if (ny_has_oom()) {
		zend_string_release(out);
		return NULL;
	}
	return out;
}

static zend_never_inline zend_bool ny_match_long(zend_string *a, zend_string *b,
	zend_long max_length, char ka[NY_LOCAL_CAP], char kb[NY_LOCAL_CAP])
{
	size_t len_a, len_b;
	char *first = ny_encode_input(a, max_length, ka, &len_a);
	zend_bool matched = 0;
	if (UNEXPECTED(first == NULL)) return 0;

	if (len_a != 0) {
		/* Retain only the encoded key before allocating the second scratch
		 * buffer. Padded fields and ordinary bounded keys fit on the stack. */
		if (first != ka) {
			if (len_a <= NY_LOCAL_CAP) {
				memcpy(ka, first, len_a);
				efree(first);
				first = ka;
			} else {
				first = erealloc(first, len_a);
				if (ny_has_oom()) {
					efree(first);
					return 0;
				}
			}
		}
		char *second = ny_encode_input(b, max_length, kb, &len_b);
		if (EXPECTED(second != NULL)) {
			matched = len_a == len_b && memcmp(first, second, len_a) == 0;
			if (second != kb) {
				efree(second);
			}
		}
	}
	if (first != ka) {
		efree(first);
	}
	return matched;
}

PHP_FUNCTION(nysiis)
{
	zend_string *input;
	zend_long max_length = 6;

	ZEND_PARSE_PARAMETERS_START(1, 2)
		Z_PARAM_STR(input)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(max_length)
	ZEND_PARSE_PARAMETERS_END();

	zend_string *result = ny_encode_string(input, max_length);
	if (UNEXPECTED(result == NULL)) return;
	RETURN_STR(result);
}

PHP_FUNCTION(nysiis_match)
{
	zend_string *a, *b;
	zend_long max_length = 6;
	char ka[NY_LOCAL_CAP], kb[NY_LOCAL_CAP];
	size_t len_a, len_b;

	ZEND_PARSE_PARAMETERS_START(2, 3)
		Z_PARAM_STR(a)
		Z_PARAM_STR(b)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(max_length)
	ZEND_PARSE_PARAMETERS_END();

	/* Only an initial A can disappear when cleanup strips S then A.
	 * Encode that case once to distinguish an empty key from e.g. "A". */
	if (zend_string_equals(a, b)) {
		const char *name = ZSTR_VAL(a);
		for (size_t i = 0; i < ZSTR_LEN(a); i++) {
			unsigned int c = (unsigned char) name[i] | 0x20u;
			if (c - 'a' <= 'z' - 'a') {
				if (c == 'a') {
					char *key = ny_encode_input(a, max_length, ka, &len_a);
					if (UNEXPECTED(key == NULL)) return;
					if (key != ka) {
						efree(key);
					}
					RETURN_BOOL(len_a != 0);
				}
				RETURN_TRUE;
			}
		}
		RETURN_FALSE;
	}

	/* Do not keep two heap-sized work areas live for long operands. */
	if (ZSTR_LEN(a) > NY_LOCAL_CAP - 2 || ZSTR_LEN(b) > NY_LOCAL_CAP - 2) {
		RETURN_BOOL(ny_match_long(a, b, max_length, ka, kb));
	}

	len_a = ny_encode(ZSTR_VAL(a), ZSTR_LEN(a), max_length, ka);
	if (len_a == 0) {
		RETURN_FALSE;
	}
	len_b = ny_encode(ZSTR_VAL(b), ZSTR_LEN(b), max_length, kb);
	RETURN_BOOL(len_a == len_b && memcmp(ka, kb, len_a) == 0);
}
