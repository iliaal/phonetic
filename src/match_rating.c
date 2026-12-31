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

/* Match Rating Approach (Western Airlines, 1977), reimplemented from the
 * published algorithm; Commons Codec is the parity oracle. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdint.h>
#include <string.h>

#include "php.h"
#include "php_phonetic.h"
#include "phonetic_utf8.h"

static zend_always_inline int mra_is_vowel(char c)
{
	return c == 'A' || c == 'E' || c == 'I' || c == 'O' || c == 'U';
}

/* Commons Codec's PLAIN_ASCII/UNICODE correspondence; returns uppercase ASCII. */
static char mra_deaccent(uint32_t cp)
{
	switch (cp) {
	/* grave */
	case 0x00C0: case 0x00E0: return 'A';
	case 0x00C8: case 0x00E8: return 'E';
	case 0x00CC: case 0x00EC: return 'I';
	case 0x00D2: case 0x00F2: return 'O';
	case 0x00D9: case 0x00F9: return 'U';
	/* acute */
	case 0x00C1: case 0x00E1: return 'A';
	case 0x00C9: case 0x00E9: return 'E';
	case 0x00CD: case 0x00ED: return 'I';
	case 0x00D3: case 0x00F3: return 'O';
	case 0x00DA: case 0x00FA: return 'U';
	case 0x00DD: case 0x00FD: return 'Y';
	/* circumflex */
	case 0x00C2: case 0x00E2: return 'A';
	case 0x00CA: case 0x00EA: return 'E';
	case 0x00CE: case 0x00EE: return 'I';
	case 0x00D4: case 0x00F4: return 'O';
	case 0x00DB: case 0x00FB: return 'U';
	case 0x0176: case 0x0177: return 'Y';
	/* tilde */
	case 0x00C3: case 0x00E3: return 'A';
	case 0x00D5: case 0x00F5: return 'O';
	case 0x00D1: case 0x00F1: return 'N';
	/* umlaut */
	case 0x00C4: case 0x00E4: return 'A';
	case 0x00CB: case 0x00EB: return 'E';
	case 0x00CF: case 0x00EF: return 'I';
	case 0x00D6: case 0x00F6: return 'O';
	case 0x00DC: case 0x00FC: return 'U';
	case 0x0178: case 0x00FF: return 'Y';
	/* ring */
	case 0x00C5: case 0x00E5: return 'A';
	/* cedilla */
	case 0x00C7: case 0x00E7: return 'C';
	/* double acute */
	case 0x0150: case 0x0151: return 'O';
	case 0x0170: case 0x0171: return 'U';
	default:
		return 0;
	}
}

/* Uppercase ASCII and map stripped whitespace/punctuation to a space.
 * NUL, digits and all other punctuation keep their original byte. */
static const unsigned char mra_ascii_clean[128] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
	0x08, 0x20, 0x20, 0x20, 0x20, 0x20, 0x0e, 0x0f,
	0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
	0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
	0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x20, 0x20,
	0x28, 0x29, 0x2a, 0x2b, 0x20, 0x20, 0x20, 0x2f,
	0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37,
	0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f,
	0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
	0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f,
	0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57,
	0x58, 0x59, 0x5a, 0x5b, 0x5c, 0x5d, 0x5e, 0x5f,
	0x60, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
	0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f,
	0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57,
	0x58, 0x59, 0x5a, 0x7b, 0x7c, 0x7d, 0x7e, 0x7f,
};

/* Decoding only the first character is enough: any remaining byte starts a
 * second code point (including the Latin-1 fallback for invalid UTF-8). */
static int mra_trivial(const char *s, size_t len)
{
	int clen;

	if (len <= 1) {
		return 1;
	}
	(void) ph_u8_next(s, len, &clen);
	return (size_t) clen == len;
}

/* Feed one cleaned character through vowel removal and non-overlapping
 * consonant-pair removal, retaining only the first three and last three bytes. */
static zend_always_inline void mra_append(char c, char out[6], size_t *n, char *pending)
{
	if (*n != 0 && mra_is_vowel(c)) {
		return;
	}
	if (*pending != 0 && *pending == c) {
		*pending = 0;
		return;
	}
	*pending = (c >= 'A' && c <= 'Z' && !mra_is_vowel(c)) ? c : 0;
	if (*n < 6) {
		out[(*n)++] = c;
	} else {
		out[3] = out[4];
		out[4] = out[5];
		out[5] = c;
	}
}

/* Full MRA pipeline in constant temporary space. The tail must still be read:
 * the codex includes its last three characters after cleaning and pair removal. */
static size_t mra_encode(const char *src, size_t len, char out[6])
{
	size_t i = 0, n = 0;
	char pending = 0;

	/* Edge spaces and tabs are discarded by cleaning. Leave raw equality
	 * and trivial-input checks outside this optimization. */
	if (UNEXPECTED(len >= 32 && (src[0] == ' ' || src[0] == '\t'
		|| src[len - 1] == ' ' || src[len - 1] == '\t'))) {
		ph_trim_space_tab_words(&src, &len);
	}

	while (i < len) {
		unsigned char c = (unsigned char) src[i];
		if (c < 0x80) {
			i++;
			c = mra_ascii_clean[c];
			if (c != ' ') {
				mra_append((char) c, out, &n, &pending);
			}
			continue;
		}

		int clen;
		uint32_t cp = ph_u8_next(src + i, len - i, &clen);
		i += (size_t) clen;
		if (cp == 0x00DF) {
			/* Uppercasing expands both UTF-8 ß and its Latin-1 fallback to SS. */
			mra_append('S', out, &n, &pending);
			mra_append('S', out, &n, &pending);
		} else {
			char a = mra_deaccent(cp);
			if (a != 0) {
				mra_append(a, out, &n, &pending);
			}
			/* Drop unmapped non-ASCII; Commons Codec retains it. */
		}
	}
	return n;
}

static int mra_min_rating(int sum_length)
{
	if (sum_length <= 4) return 5;
	if (sum_length <= 7) return 4;
	if (sum_length <= 11) return 3;
	if (sum_length == 12) return 2;
	return 1;
}

static int mra_iequals(const char *a, size_t al, const char *b, size_t bl)
{
	size_t i;
	if (al != bl) {
		return 0;
	}
	/* Long exact duplicates can avoid folding every byte, especially padded fields. */
	if (al >= 32 && (a == b || memcmp(a, b, al) == 0)) {
		return 1;
	}
	for (i = 0; i < al; i++) {
		unsigned char x = (unsigned char) a[i];
		unsigned char y = (unsigned char) b[i];
		if (x >= 'a' && x <= 'z') x -= ('a' - 'A');
		if (y >= 'a' && y <= 'z') y -= ('a' - 'A');
		if (x != y) {
			return 0;
		}
	}
	return 1;
}

/* Count up to six matching positions in pairs, then four-bit groups. */
static zend_always_inline unsigned mra_count_positions(unsigned positions)
{
	positions -= (positions >> 1) & 0x15u;
	positions = (positions & 0x33u) + ((positions >> 2) & 0x33u);
	return (positions + (positions >> 4)) & 0x0fu;
}

/* Keep left- and right-aligned matches in a mask for each original key.
 * Both passes compare the original characters; an index removed by both
 * passes still counts only once. */
static int mra_ltr_rtl(const char *a, size_t na, const char *b, size_t nb)
{
	if (na > 6 || nb > 6) {
		return 0;
	}
	size_t limit = na < nb ? na : nb;
	unsigned removed_a = 0, removed_b = 0;

	for (size_t i = 0; i < limit; i++) {
		if (a[i] == b[i]) {
			removed_a |= 1u << i;
			removed_b |= 1u << i;
		}
		size_t ar = na - 1 - i, br = nb - 1 - i;
		if (a[ar] == b[br]) {
			removed_a |= 1u << ar;
			removed_b |= 1u << br;
		}
	}

	int la = (int) na - (int) mra_count_positions(removed_a);
	int lb = (int) nb - (int) mra_count_positions(removed_b);
	return 6 - (la > lb ? la : lb);
}

PHP_FUNCTION(match_rating)
{
	zend_string *input;
	char res[6];
	size_t reslen = 0;

	ZEND_PARSE_PARAMETERS_START(1, 1)
		Z_PARAM_STR(input)
	ZEND_PARSE_PARAMETERS_END();

	if (mra_trivial(ZSTR_VAL(input), ZSTR_LEN(input))) {
		RETURN_EMPTY_STRING();
	}

	reslen = mra_encode(ZSTR_VAL(input), ZSTR_LEN(input), res);
	RETVAL_STRINGL(res, reslen);
}

PHP_FUNCTION(match_rating_compare)
{
	zend_string *a, *b;
	char na[6], nb[6];
	size_t nal, nbl;
	int diff, sum, min_rating, count;

	ZEND_PARSE_PARAMETERS_START(2, 2)
		Z_PARAM_STR(a)
		Z_PARAM_STR(b)
	ZEND_PARSE_PARAMETERS_END();

	if (mra_trivial(ZSTR_VAL(a), ZSTR_LEN(a)) || mra_trivial(ZSTR_VAL(b), ZSTR_LEN(b))) {
		RETURN_FALSE;
	}
	/* Compare raw inputs before cleaning, including punctuation-only strings. */
	if (mra_iequals(ZSTR_VAL(a), ZSTR_LEN(a), ZSTR_VAL(b), ZSTR_LEN(b))) {
		RETURN_TRUE;
	}

	nal = mra_encode(ZSTR_VAL(a), ZSTR_LEN(a), na);
	if (nal == 0) {
		RETURN_FALSE;
	}
	nbl = mra_encode(ZSTR_VAL(b), ZSTR_LEN(b), nb);

	if (nbl == 0) {
		RETURN_FALSE;
	}

	diff = (int) nal - (int) nbl;
	if (diff < 0) {
		diff = -diff;
	}
	if (diff >= 3) {
		RETURN_FALSE;
	}

	sum = (int) nal + (int) nbl;
	min_rating = mra_min_rating(sum);
	count = mra_ltr_rtl(na, nal, nb, nbl);

	RETURN_BOOL(count >= min_rating);
}
