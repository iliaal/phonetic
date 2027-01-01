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

/* Double Metaphone (Lawrence Philips, C/C++ Users Journal, June 2000).
 * Clean-room implementation of the published algorithm; no third-party data. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <limits.h>
#include <string.h>

#include "php.h"
#include "php_phonetic.h"
#include "phonetic_utf8.h"

/* The '-' sentinel cannot match a phonetic cluster. Accessors check windows
 * outside the padding; word-end space comparisons remain explicit. */
#define DMET_PREPAD  2
#define DMET_POSTPAD 8
#define DMET_SENTINEL '-'
#define DMET_MAX_FOLDED_INPUT (INT_MAX - (DMET_PREPAD + DMET_POSTPAD + 1))
#define DMET_INLINE 128
#define DMET_FOLD_OOM (-2)

/* Byte buffer that lives on the caller's stack until it outgrows DMET_INLINE.
 * Typical names need no heap allocation for the folded input or either code. */
typedef struct {
	char *v;
	size_t len;
	size_t size;
	char inl[DMET_INLINE];
} dmet_buf;

static zend_string *dmet_key_primary;
static zend_string *dmet_key_alternate;

static zend_always_inline void dmet_buf_init(dmet_buf *b)
{
	b->v = b->inl;
	b->len = 0;
	b->size = DMET_INLINE;
}

/* Newer engines defer the fatal memory-limit error until returning to PHP.
 * Stop allocating and release the live buffers before reaching the hard limit. */
static zend_always_inline bool dmet_has_oom(void)
{
#ifdef ZEND_HAS_OOM
	return ZEND_HAS_OOM();
#else
	return false;
#endif
}

/* Page-sized steps, like smart_str, keep peak memory on huge inputs at base levels. */
static zend_never_inline bool dmet_buf_grow(dmet_buf *b, size_t n)
{
	size_t size = ZEND_MM_ALIGNED_SIZE_EX(zend_safe_address_guarded(1, b->len, n), 4096);

	bool from_inline = b->v == b->inl;
	b->v = from_inline ? emalloc(size) : erealloc(b->v, size);
	if (dmet_has_oom()) return false;
	if (from_inline) {
		memcpy(b->v, b->inl, b->len);
	}
	b->size = size;
	return true;
}

static zend_always_inline bool dmet_buf_putl(dmet_buf *b, const char *s, size_t n)
{
	if (UNEXPECTED(b->size - b->len < n)) {
		if (!dmet_buf_grow(b, n)) return false;
	}
	memcpy(b->v + b->len, s, n);
	b->len += n;
	return true;
}

static zend_always_inline bool dmet_buf_putc(dmet_buf *b, char c)
{
	if (UNEXPECTED(b->len == b->size)) {
		if (!dmet_buf_grow(b, 1)) return false;
	}
	b->v[b->len++] = c;
	return true;
}

/* Phoneme literals are one or two bytes. */
static zend_always_inline bool dmet_buf_puts(dmet_buf *b, const char *s)
{
	return dmet_buf_putl(b, s, s[1] ? 2 : 1);
}

static zend_always_inline void dmet_buf_free(dmet_buf *b)
{
	if (b->v != b->inl) {
		efree(b->v);
	}
}

static zend_always_inline int dmet_is_vowel(char c)
{
	return c == 'A' || c == 'E' || c == 'I' || c == 'O' || c == 'U' || c == 'Y';
}

static zend_always_inline char dmet_at(const char *buf, int total, int i)
{
	if (i < 0 || i >= total) {
		return DMET_SENTINEL;
	}
	return buf[i];
}

/* SAT supplies sizeof(literal)-1, avoiding strlen in the matching loop. */
static zend_always_inline int dmet_string_at(const char *buf, int total, int i, const char *s, size_t n)
{
	if (i < 0 || (size_t)i + n > (size_t)total) {
		return 0;
	}
	return memcmp(buf + i, s, n) == 0;
}

/* Map an accented Latin code point to its base ASCII spelling (upper case).
 * C-cedilla maps to S rather than C: in the canonical algorithm the cedilla
 * carries the /s/ sound (façade), not a hard /k/. Combining marks and code
 * points outside Latin-1 fall through to NULL and are dropped. */
static const char *dmet_fold_cp(unsigned cp)
{
	switch (cp) {
		case 0xC0: case 0xC1: case 0xC2: case 0xC3: case 0xC4: case 0xC5:
			return "A";
		case 0xC6: return "AE";
		case 0xC7: return "S";
		case 0xC8: case 0xC9: case 0xCA: case 0xCB: return "E";
		case 0xCC: case 0xCD: case 0xCE: case 0xCF: return "I";
		case 0xD0: return "D";
		case 0xD1: return "N";
		case 0xD2: case 0xD3: case 0xD4: case 0xD5: case 0xD6: case 0xD8:
			return "O";
		case 0xD9: case 0xDA: case 0xDB: case 0xDC: return "U";
		case 0xDD: return "Y";
		case 0xDE: return "TH";
		case 0xDF: return "SS";
		case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE4: case 0xE5:
			return "A";
		case 0xE6: return "AE";
		case 0xE7: return "S";
		case 0xE8: case 0xE9: case 0xEA: case 0xEB: return "E";
		case 0xEC: case 0xED: case 0xEE: case 0xEF: return "I";
		case 0xF0: return "D";
		case 0xF1: return "N";
		case 0xF2: case 0xF3: case 0xF4: case 0xF5: case 0xF6: case 0xF8:
			return "O";
		case 0xF9: case 0xFA: case 0xFB: case 0xFC: return "U";
		case 0xFD: case 0xFF: return "Y";
		case 0xFE: return "TH";
		default: return NULL;
	}
}

/* Test whole words without reading past the supplied string. The high-bit
 * mask is endian-independent; the tail handles unaligned lengths. */
static zend_always_inline int dmet_all_ascii(const char *src, size_t len)
{
	while (len >= sizeof(uint64_t)) {
		uint64_t word;
		memcpy(&word, src, sizeof word);
		if (word & UINT64_C(0x8080808080808080)) return 0;
		src += sizeof word;
		len -= sizeof word;
	}
	while (len--) {
		if ((unsigned char) *src++ >= 0x80) return 0;
	}
	return 1;
}

/* Preserve ASCII separators and spaces, but drop unmapped non-ASCII.
 * Dropping a separator such as NBSP can join S + CH into SCH. */
static int dmet_fold(const char *src, size_t len, dmet_buf *out)
{
	size_t i = 0;

	/* Reserve the raw length only when every byte survives folding. */
	if (len > out->size - out->len && len <= (size_t) DMET_MAX_FOLDED_INPUT
			&& dmet_all_ascii(src, len)) {
		if (!dmet_buf_grow(out, len + DMET_POSTPAD)) return DMET_FOLD_OOM;
		char *dst = out->v + out->len;
		for (size_t j = 0; j < len; j++) {
			unsigned char c = (unsigned char) src[j];
			dst[j] = (c >= 'a' && c <= 'z') ? (char) (c - 'a' + 'A') : (char) c;
		}
		out->len += len;
		return -1; /* Use the existing whole-buffer Slavo classification. */
	}

	/* A short ASCII prefix fits without growing the buffer. Classify an
	 * entirely ASCII name here; otherwise fold the suffix as usual and
	 * classify the complete folded text. */
	if (len <= out->size - out->len) {
		char *dst = out->v + out->len;
		int slavo = 0;
		char prev = 0;
		for (; i < len; i++) {
			unsigned char c = (unsigned char) src[i];
			if (c >= 0x80) break;
			char u = (c >= 'a' && c <= 'z') ? (char) (c - 'a' + 'A') : (char) c;
			dst[i] = u;
			slavo |= u == 'W' || u == 'K' || (u == 'Z' && prev == 'C');
			prev = u;
		}
		out->len += i;
		if (i == len) return slavo;
	}

	while (i < len) {
		int clen;
		uint32_t cp = ph_u8_next(src + i, len - i, &clen);

		i += (size_t) clen;
		if (cp < 0x80) {
			/* Avoid LC_CTYPE-dependent toupper(): setlocale() must not change encoding. */
			char u = (cp >= 'a' && cp <= 'z') ? (char) (cp - 'a' + 'A') : (char) cp;
			if (!dmet_buf_putc(out, u)) return DMET_FOLD_OOM;
		} else {
			const char *mapped = dmet_fold_cp((unsigned) cp);

			if (mapped) {
				if (!dmet_buf_puts(out, mapped)) return DMET_FOLD_OOM;
			}
		}
	}
	return -1; /* Classify the complete folded result on the general path. */
}

/* Classify complete folded text when the short ASCII path could not. */
static int dmet_is_slavo(const char *folded, size_t len)
{
	if (memchr(folded, 'W', len) || memchr(folded, 'K', len)) {
		return 1;
	}
	for (size_t i = 1; i < len; i++) {
		if (folded[i - 1] == 'C' && folded[i] == 'Z') return 1;
	}
	return 0;
}

/* Core encoder. `buf` is borrowed from the caller and contains folded ASCII
 * between DMET_PREPAD and DMET_POSTPAD sentinel bytes. Emits primary and alternate
 * codes into the supplied buffers. When max_length > 0, stop once both codes
 * have reached that length (still post-truncate multi-char emissions that
 * overshoot). max_length <= 0 means unlimited (full codes). */
static bool dmet_encode(const char *buf, size_t len, dmet_buf *primary, dmet_buf *secondary,
	zend_long max_length, int slavo)
{
	int total, start, end, pos;
	const char *pc, *sc;
	int adv;
	size_t cap = (max_length > 0) ? (size_t) max_length : 0;

	if (len == 0) {
		return true;
	}

	/* Check signed cursor capacity after folding, which can expand Latin letters. */
	if (len > (size_t) DMET_MAX_FOLDED_INPUT) {
		return true;
	}

	total = DMET_PREPAD + (int) len + DMET_POSTPAD;

	start = DMET_PREPAD;
	end = DMET_PREPAD + (int) len - 1;
	/* Java String.trim() removes all bytes <= 0x20, including controls. */
	while (start <= end && (unsigned char) buf[start] <= ' ') {
		start++;
	}
	while (end >= start && (unsigned char) buf[end] <= ' ') {
		end--;
	}
	if (start > end) {
		return true;
	}

	if (slavo < 0) {
		slavo = dmet_is_slavo(buf + DMET_PREPAD, len);
	}

#define B(i)       dmet_at(buf, total, (i))
#define SAT(i, s)  dmet_string_at(buf, total, (i), "" s, sizeof(s) - 1)

	pos = start;
	if (SAT(pos, "GN") || SAT(pos, "KN") || SAT(pos, "PN")
			|| SAT(pos, "WR") || SAT(pos, "PS")) {
		pos++;
	}
	if (B(start) == 'X') {
		if (!dmet_buf_putc(primary, 'S') || !dmet_buf_putc(secondary, 'S')) return false;
		pos++;
	}

	pc = NULL;
	sc = NULL;
	adv = 1;

	while (pos <= end) {
		char c = B(pos);

		if (c == ' ') {
			pos++;
			continue;
		}

		if (dmet_is_vowel(c)) {
			pc = (pos == start) ? "A" : NULL;
			sc = pc;
			adv = 1;
		} else {
			switch (c) {
			case 'B':
				pc = sc = "P";
				adv = (B(pos + 1) == 'B') ? 2 : 1;
				break;

			case 'C':
				if (pos > start + 1 && !dmet_is_vowel(B(pos - 2)) && SAT(pos - 1, "ACH")
						&& B(pos + 2) != 'I'
						&& (B(pos + 2) != 'E' || SAT(pos - 2, "BACHER") || SAT(pos - 2, "MACHER"))) {
					pc = sc = "K";
					adv = 2;
				} else if (pos == start && SAT(start, "CAESAR")) {
					pc = sc = "S";
					adv = 2;
				} else if (SAT(pos, "CHIA")) {
					pc = sc = "K";
					adv = 2;
				} else if (SAT(pos, "CH")) {
					if (pos > start && SAT(pos, "CHAE")) {
						pc = "K";
						sc = "X";
						adv = 2;
					} else if (pos == start
							&& (SAT(pos + 1, "HARAC") || SAT(pos + 1, "HARIS")
								|| SAT(pos + 1, "HOR") || SAT(pos + 1, "HYM")
								|| SAT(pos + 1, "HIA") || SAT(pos + 1, "HEM"))
							&& !SAT(start, "CHORE")) {
						pc = sc = "K";
						adv = 2;
					} else if (SAT(start, "VAN ") || SAT(start, "VON ") || SAT(start, "SCH")
							|| SAT(pos - 2, "ORCHES") || SAT(pos - 2, "ARCHIT") || SAT(pos - 2, "ORCHID")
							|| B(pos + 2) == 'T' || B(pos + 2) == 'S'
							|| ((B(pos - 1) == 'A' || B(pos - 1) == 'O' || B(pos - 1) == 'U' || B(pos - 1) == 'E'
									|| pos == start)
								&& (B(pos + 2) == 'L' || B(pos + 2) == 'R' || B(pos + 2) == 'N'
									|| B(pos + 2) == 'M' || B(pos + 2) == 'B' || B(pos + 2) == 'H'
									|| B(pos + 2) == 'F' || B(pos + 2) == 'V' || B(pos + 2) == 'W'
									/* germanic CH at word end ('mooch') or before a space */
									|| B(pos + 2) == ' ' || pos + 2 > end))) {
						pc = sc = "K";
						adv = 2;
					} else {
						if (pos > start) {
							if (SAT(start, "MC")) {
								pc = sc = "K";
							} else {
								pc = "X";
								sc = "K";
							}
						} else {
							pc = sc = "X";
						}
						adv = 2;
					}
				} else if (SAT(pos, "CZ") && !SAT(pos - 2, "WICZ")) {
					pc = "S";
					sc = "X";
					adv = 2;
				} else if (SAT(pos + 1, "CIA")) {
					pc = sc = "X";
					adv = 3;
				} else if (SAT(pos, "CC") && !(pos == start + 1 && B(start) == 'M')) {
					if ((B(pos + 2) == 'I' || B(pos + 2) == 'E' || B(pos + 2) == 'H')
							&& !SAT(pos + 2, "HU")) {
						if ((pos == start + 1 && B(start) == 'A')
								|| SAT(pos - 1, "UCCEE") || SAT(pos - 1, "UCCES")) {
							pc = sc = "KS";
						} else {
							pc = sc = "X";
						}
						adv = 3;
					} else {
						pc = sc = "K";
						adv = 2;
					}
				} else if (SAT(pos, "CK") || SAT(pos, "CG") || SAT(pos, "CQ")) {
					pc = sc = "K";
					adv = 2;
				} else if (SAT(pos, "CI") || SAT(pos, "CE") || SAT(pos, "CY")) {
					if (SAT(pos, "CIO") || SAT(pos, "CIE") || SAT(pos, "CIA")) {
						pc = "S";
						sc = "X";
					} else {
						pc = sc = "S";
					}
					adv = 2;
				} else {
					if (SAT(pos + 1, " C") || SAT(pos + 1, " Q") || SAT(pos + 1, " G")) {
						pc = sc = "K";
						adv = 3;
					} else if ((B(pos + 1) == 'C' || B(pos + 1) == 'K' || B(pos + 1) == 'Q')
							&& !(SAT(pos + 1, "CE") || SAT(pos + 1, "CI"))) {
						pc = sc = "K";
						adv = 2;
					} else {
						pc = sc = "K";
						adv = 1;
					}
				}
				break;

			case 'D':
				if (SAT(pos, "DG")) {
					if (B(pos + 2) == 'I' || B(pos + 2) == 'E' || B(pos + 2) == 'Y') {
						pc = sc = "J";
						adv = 3;
					} else {
						pc = sc = "TK";
						adv = 2;
					}
				} else if (SAT(pos, "DT") || SAT(pos, "DD")) {
					pc = sc = "T";
					adv = 2;
				} else {
					pc = sc = "T";
					adv = 1;
				}
				break;

			case 'F':
				pc = sc = "F";
				adv = (B(pos + 1) == 'F') ? 2 : 1;
				break;

			case 'G':
				if (B(pos + 1) == 'H') {
					if (pos > start && !dmet_is_vowel(B(pos - 1))) {
						pc = sc = "K";
						adv = 2;
					} else if (pos == start) {
						if (B(pos + 2) == 'I') {
							pc = sc = "J";
						} else {
							pc = sc = "K";
						}
						adv = 2;
					} else if ((pos > start + 1 && (B(pos - 2) == 'B' || B(pos - 2) == 'H' || B(pos - 2) == 'D'))
							|| (pos > start + 2 && (B(pos - 3) == 'B' || B(pos - 3) == 'H' || B(pos - 3) == 'D'))
							|| (pos > start + 3 && (B(pos - 4) == 'B' || B(pos - 4) == 'H'))) {
						/* Parker's rule: silent GH after B/H/D within four letters
						 * ('hugh', 'bought') */
						pc = sc = NULL;
						adv = 2;
					} else {
						if (pos > start + 2 && B(pos - 1) == 'U'
								&& (B(pos - 3) == 'C' || B(pos - 3) == 'G' || B(pos - 3) == 'L'
									|| B(pos - 3) == 'R' || B(pos - 3) == 'T')) {
							pc = sc = "F";
						} else if (pos > start && B(pos - 1) != 'I') {
							pc = sc = "K";
						} else {
							pc = sc = NULL;   /* GH after initial I ('sigh') */
						}
						adv = 2;
					}
				} else if (B(pos + 1) == 'N') {
					if (pos == start + 1 && dmet_is_vowel(B(start)) && !slavo) {
						pc = "KN";
						sc = "N";
						adv = 2;
					} else if (!SAT(pos + 2, "EY") && B(pos + 1) != 'Y' && !slavo) {
						pc = "N";
						sc = "KN";
						adv = 2;
					} else {
						pc = sc = "KN";
						adv = 2;
					}
				} else if (SAT(pos + 1, "LI") && !slavo) {
					pc = "KL";
					sc = "L";
					adv = 2;
				} else if (pos == start
						&& (B(pos + 1) == 'Y'
							|| SAT(pos + 1, "ES") || SAT(pos + 1, "EP") || SAT(pos + 1, "EB")
							|| SAT(pos + 1, "EL") || SAT(pos + 1, "EY") || SAT(pos + 1, "IB")
							|| SAT(pos + 1, "IL") || SAT(pos + 1, "IN") || SAT(pos + 1, "IE")
							|| SAT(pos + 1, "EI") || SAT(pos + 1, "ER"))) {
					pc = "K";
					sc = "J";
					adv = 2;
				} else if ((SAT(pos + 1, "ER") || B(pos + 1) == 'Y')
						&& !(SAT(start, "DANGER") || SAT(start, "RANGER") || SAT(start, "MANGER"))
						&& B(pos - 1) != 'E' && B(pos - 1) != 'I'
						&& !(SAT(pos - 1, "RGY") || SAT(pos - 1, "OGY"))) {
					pc = "K";
					sc = "J";
					adv = 2;
				} else if (B(pos + 1) == 'E' || B(pos + 1) == 'I' || B(pos + 1) == 'Y'
						|| SAT(pos - 1, "AGGI") || SAT(pos - 1, "OGGI")) {
					if (SAT(start, "VON ") || SAT(start, "VAN ") || SAT(start, "SCH")
							|| SAT(pos + 1, "ET")) {
						pc = sc = "K";
						adv = 2;
					} else if (SAT(pos + 1, "IER")) {
						pc = sc = "J";
						adv = 2;
					} else {
						pc = "J";
						sc = "K";
						adv = 2;
					}
				} else if (B(pos + 1) == 'G') {
					pc = sc = "K";
					adv = 2;
				} else {
					pc = sc = "K";
					adv = 1;
				}
				break;

			case 'H':
				if ((pos == start || dmet_is_vowel(B(pos - 1))) && dmet_is_vowel(B(pos + 1))) {
					pc = sc = "H";
					adv = 2;
				} else {
					pc = sc = NULL;
					adv = 1;
				}
				break;

			case 'J':
				if (SAT(pos, "JOSE") || SAT(start, "SAN ")) {
					/* pos + 4 > end: the word is exactly "JOSE" (bare, no tail) */
					if ((pos == start && (B(pos + 4) == ' ' || pos + 4 > end))
							|| SAT(start, "SAN ")) {
						pc = sc = "H";
					} else {
						pc = "J";
						sc = "H";
					}
					/* Commons handleJ advances by 1 on the JOSE/SAN arm only;
					 * the double-J skip applies to the remaining branches. */
					adv = 1;
				} else if (pos == start && !SAT(pos, "JOSE")) {
					pc = "J";
					sc = "A";
					adv = (B(pos + 1) == 'J') ? 2 : 1;
				} else if (dmet_is_vowel(B(pos - 1)) && !slavo
						&& (B(pos + 1) == 'A' || B(pos + 1) == 'O')) {
					pc = "J";
					sc = "H";
					adv = 1;
				} else if (pos == end) {
					pc = "J";
					sc = " ";
					adv = 1;
				} else if (!(B(pos + 1) == 'L' || B(pos + 1) == 'T' || B(pos + 1) == 'K'
							|| B(pos + 1) == 'S' || B(pos + 1) == 'N' || B(pos + 1) == 'M'
							|| B(pos + 1) == 'B' || B(pos + 1) == 'Z')
						&& !(B(pos - 1) == 'S' || B(pos - 1) == 'K' || B(pos - 1) == 'L')) {
					pc = sc = "J";
					adv = (B(pos + 1) == 'J') ? 2 : 1;
				} else {
					pc = sc = NULL;
					adv = (B(pos + 1) == 'J') ? 2 : 1;
				}
				break;

			case 'K':
				pc = sc = "K";
				adv = (B(pos + 1) == 'K') ? 2 : 1;
				break;

			case 'L':
				if (B(pos + 1) == 'L') {
					if ((pos == end - 2
							&& (SAT(pos - 1, "ILLO") || SAT(pos - 1, "ILLA") || SAT(pos - 1, "ALLE")))
							|| ((SAT(end - 1, "AS") || SAT(end - 1, "OS")
									|| B(end) == 'A' || B(end) == 'O')
								&& SAT(pos - 1, "ALLE"))) {
						pc = "L";
						sc = NULL;
					} else {
						pc = sc = "L";
					}
					adv = 2;
				} else {
					pc = sc = "L";
					adv = 1;
				}
				break;

			case 'M':
				/* silent B in -UMB / -UMBER: U before, B after ('dumb', 'thumb') */
				if ((SAT(pos - 1, "UMB") && (pos + 1 == end || SAT(pos + 2, "ER")))
						|| B(pos + 1) == 'M') {
					pc = sc = "M";
					adv = 2;
				} else {
					pc = sc = "M";
					adv = 1;
				}
				break;

			case 'N':
				pc = sc = "N";
				adv = (B(pos + 1) == 'N') ? 2 : 1;
				break;

			case 'P':
				if (B(pos + 1) == 'H') {
					pc = sc = "F";
					adv = 2;
				} else if (B(pos + 1) == 'P' || B(pos + 1) == 'B') {
					pc = sc = "P";
					adv = 2;
				} else {
					pc = sc = "P";
					adv = 1;
				}
				break;

			case 'Q':
				pc = sc = "K";
				adv = (B(pos + 1) == 'Q') ? 2 : 1;
				break;

			case 'R':
				if (pos == end && !slavo && SAT(pos - 2, "IE")
						&& !(SAT(pos - 4, "ME") || SAT(pos - 4, "MA"))) {
					pc = NULL;
					sc = "R";
				} else {
					pc = sc = "R";
				}
				adv = (B(pos + 1) == 'R') ? 2 : 1;
				break;

			case 'S':
				if (SAT(pos - 1, "ISL") || SAT(pos - 1, "YSL")) {
					pc = sc = NULL;
					adv = 1;
				} else if (pos == start && SAT(start, "SUGAR")) {
					pc = "X";
					sc = "S";
					adv = 1;
				} else if (SAT(pos, "SH")) {
					if (SAT(pos + 1, "HEIM") || SAT(pos + 1, "HOEK")
							|| SAT(pos + 1, "HOLM") || SAT(pos + 1, "HOLZ")) {
						pc = sc = "S";
					} else {
						pc = sc = "X";
					}
					adv = 2;
				} else if (SAT(pos, "SIO") || SAT(pos, "SIA") || SAT(pos, "SIAN")) {
					if (!slavo) {
						pc = "S";
						sc = "X";
					} else {
						pc = sc = "S";
					}
					adv = 3;
				} else if ((pos == start
							&& (B(pos + 1) == 'M' || B(pos + 1) == 'N'
								|| B(pos + 1) == 'L' || B(pos + 1) == 'W'))
						|| B(pos + 1) == 'Z') {
					pc = "S";
					sc = "X";
					adv = (B(pos + 1) == 'Z') ? 2 : 1;
				} else if (SAT(pos, "SC")) {
					if (B(pos + 2) == 'H') {
						if (SAT(pos + 3, "OO") || SAT(pos + 3, "ER") || SAT(pos + 3, "EN")
								|| SAT(pos + 3, "UY") || SAT(pos + 3, "ED") || SAT(pos + 3, "EM")) {
							if (SAT(pos + 3, "ER") || SAT(pos + 3, "EN")) {
								pc = "X";
								sc = "SK";
							} else {
								pc = sc = "SK";
							}
						} else if (pos == start && !dmet_is_vowel(B(start + 3)) && B(start + 3) != 'W') {
							pc = "X";
							sc = "S";
						} else {
							pc = sc = "X";
						}
					} else if (B(pos + 2) == 'I' || B(pos + 2) == 'E' || B(pos + 2) == 'Y') {
						pc = sc = "S";
					} else {
						pc = sc = "SK";
					}
					adv = 3;
				} else if (pos == end && (SAT(pos - 2, "AI") || SAT(pos - 2, "OI"))) {
					pc = NULL;
					sc = "S";
					adv = 1;
				} else {
					pc = sc = "S";
					adv = (B(pos + 1) == 'S' || B(pos + 1) == 'Z') ? 2 : 1;
				}
				break;

			case 'T':
				if (SAT(pos, "TION")) {
					pc = sc = "X";
					adv = 3;
				} else if (SAT(pos, "TIA") || SAT(pos, "TCH")) {
					pc = sc = "X";
					adv = 3;
				} else if (SAT(pos, "TH") || SAT(pos, "TTH")) {
					if (SAT(pos + 2, "OM") || SAT(pos + 2, "AM")
							|| SAT(start, "VON ") || SAT(start, "VAN ") || SAT(start, "SCH")) {
						pc = sc = "T";
					} else {
						pc = "0";
						sc = "T";
					}
					adv = 2;
				} else if (B(pos + 1) == 'T' || B(pos + 1) == 'D') {
					pc = sc = "T";
					adv = 2;
				} else {
					pc = sc = "T";
					adv = 1;
				}
				break;

			case 'V':
				pc = sc = "F";
				adv = (B(pos + 1) == 'V') ? 2 : 1;
				break;

			case 'W':
				if (SAT(pos, "WR")) {
					pc = sc = "R";
					adv = 2;
				} else if (pos == start && (dmet_is_vowel(B(pos + 1)) || SAT(pos, "WH"))) {
					if (dmet_is_vowel(B(pos + 1))) {
						pc = "A";
						sc = "F";
					} else {
						pc = sc = "A";
					}
					adv = 1;
				} else if ((pos == end && dmet_is_vowel(B(pos - 1)))
						|| SAT(pos - 1, "EWSKI") || SAT(pos - 1, "EWSKY")
						|| SAT(pos - 1, "OWSKI") || SAT(pos - 1, "OWSKY")
						|| SAT(start, "SCH")) {
					pc = NULL;
					sc = "F";
					adv = 1;
				} else if (SAT(pos, "WICZ") || SAT(pos, "WITZ")) {
					pc = "TS";
					sc = "FX";
					adv = 4;
				} else {
					pc = sc = NULL;
					adv = 1;
				}
				break;

			case 'X':
				if (!(pos == end
						&& (SAT(pos - 3, "IAU") || SAT(pos - 3, "EAU")
							|| SAT(pos - 2, "AU") || SAT(pos - 2, "OU")))) {
					pc = sc = "KS";
				} else {
					pc = sc = NULL;
				}
				adv = (B(pos + 1) == 'C' || B(pos + 1) == 'X') ? 2 : 1;
				break;

			case 'Z':
				if (B(pos + 1) == 'H') {
					pc = sc = "J";
				} else if (SAT(pos + 1, "ZO") || SAT(pos + 1, "ZI") || SAT(pos + 1, "ZA")
						|| (slavo && pos > start && B(pos - 1) != 'T')) {
					pc = "S";
					sc = "TS";
				} else {
					pc = sc = "S";
				}
				adv = (B(pos + 1) == 'Z' || B(pos + 1) == 'H') ? 2 : 1;
				break;

			default:
				/* Clear the prior action so punctuation cannot repeat its phoneme. */
				pc = sc = NULL;
				adv = 1;
				break;
			}
		}

		if ((pc && !dmet_buf_puts(primary, pc))
				|| (sc && !dmet_buf_puts(secondary, sc))) {
			return false;
		}
		pos += adv;

		/* Commons Codec stops when both codes have reached maxCodeLength.
		 * Keep post-truncation for multi-char emissions that overshoot. */
		if (cap > 0) {
			if (primary->len >= cap && secondary->len >= cap) {
				break;
			}
		}
	}

#undef B
#undef SAT

	return true;
}

/* Fold + encode one string; max_length <= 0 means full untruncated codes. */
static int dmet_codes(const char *in, size_t len, uint32_t arg_num, dmet_buf *primary, dmet_buf *secondary,
	zend_long max_length)
{
	dmet_buf folded;
	size_t folded_len;

	/* Fold directly into the padded buffer consumed by the encoder. */
	dmet_buf_init(&folded);
	dmet_buf_putl(&folded, "--", DMET_PREPAD);
	int slavo = dmet_fold(in, len, &folded);
	if (slavo == DMET_FOLD_OOM) {
		dmet_buf_free(&folded);
		return FAILURE;
	}
	folded_len = folded.len - DMET_PREPAD;
	if (folded_len > (size_t) DMET_MAX_FOLDED_INPUT) {
		dmet_buf_free(&folded);
		zend_argument_value_error(arg_num, "must not exceed %d bytes after folding", DMET_MAX_FOLDED_INPUT);
		return FAILURE;
	}
	if (folded_len > 0) {
		if (!dmet_buf_putl(&folded, "--------", DMET_POSTPAD)
				|| !dmet_encode(folded.v, folded_len, primary, secondary, max_length, slavo)) {
			dmet_buf_free(&folded);
			return FAILURE;
		}
	}
	dmet_buf_free(&folded);
	return SUCCESS;
}

void dmet_minit(void)
{
	dmet_key_primary = zend_string_init_interned("primary", sizeof("primary") - 1, 1);
	dmet_key_alternate = zend_string_init_interned("alternate", sizeof("alternate") - 1, 1);
}

static zend_always_inline bool dmet_add_code(zval *result, zend_string *key,
	const dmet_buf *buffer, size_t len)
{
	zval code;
	ZVAL_STRINGL(&code, buffer->v, len);
	if (dmet_has_oom()) {
		zval_ptr_dtor(&code);
		return false;
	}
	zend_hash_add_new(Z_ARRVAL_P(result), key, &code);
	return !dmet_has_oom();
}

PHP_FUNCTION(double_metaphone)
{
	zend_string *input;
	zend_long max_length = 4;
	dmet_buf primary, secondary;
	size_t plen, slen;

	ZEND_PARSE_PARAMETERS_START(1, 2)
		Z_PARAM_STR(input)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(max_length)
	ZEND_PARSE_PARAMETERS_END();

	dmet_buf_init(&primary);
	dmet_buf_init(&secondary);
	if (dmet_codes(ZSTR_VAL(input), ZSTR_LEN(input), 1, &primary, &secondary, max_length) == FAILURE) {
		dmet_buf_free(&primary);
		dmet_buf_free(&secondary);
		if (dmet_has_oom()) return;
		RETURN_THROWS();
	}

	plen = primary.len;
	slen = secondary.len;

	/* Trim multi-character emissions that overshoot the encoder's early-exit cap. */
	if (max_length > 0) {
		if (plen > (size_t) max_length) {
			plen = (size_t) max_length;
		}
		if (slen > (size_t) max_length) {
			slen = (size_t) max_length;
		}
	}

	/* Interned keys skip a key allocation and hash per element. */
	array_init_size(return_value, 2);
	if (dmet_has_oom() || !dmet_add_code(return_value, dmet_key_primary, &primary, plen)
			|| !dmet_add_code(return_value, dmet_key_alternate, &secondary, slen)) {
		zval_ptr_dtor(return_value);
		ZVAL_NULL(return_value);
	}

	dmet_buf_free(&primary);
	dmet_buf_free(&secondary);
}

static zend_always_inline int dmet_code_eq(const dmet_buf *x, const dmet_buf *y, size_t cap)
{
	size_t xl = x->len;
	size_t yl = y->len;

	if (xl > cap) xl = cap;
	if (yl > cap) yl = cap;
	if (xl == 0 || xl != yl) {
		return 0;
	}
	return memcmp(x->v, y->v, xl) == 0;
}

PHP_FUNCTION(double_metaphone_match)
{
	zend_string *a, *b;
	zend_long max_length = 4;
	dmet_buf pa, sa, pb, sb;
	size_t cap;
	int pa_set, sa_set;
	int result = 0;

	ZEND_PARSE_PARAMETERS_START(2, 3)
		Z_PARAM_STR(a)
		Z_PARAM_STR(b)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(max_length)
	ZEND_PARSE_PARAMETERS_END();

	dmet_buf_init(&pa);
	dmet_buf_init(&sa);
	dmet_buf_init(&pb);
	dmet_buf_init(&sb);

	if (dmet_codes(ZSTR_VAL(a), ZSTR_LEN(a), 1, &pa, &sa, max_length) == FAILURE) {
		goto out_throw;
	}

	/* max_length <= 0 means "no limit": compare the full codes. */
	cap = (max_length > 0) ? (size_t) max_length : (size_t) -1;

	pa_set = pa.len > 0;
	sa_set = sa.len > 0;

	/* An alternate-only code ("-EW" -> ""/"F") can match; checking only the
	 * primary would make the result depend on argument order. */
	if (!pa_set && !sa_set) {
		goto out;
	}
	/* Identical operands: the primary agrees with itself where it exists,
	 * otherwise the alternate is the only code that can cross. */
	if (zend_string_equals(a, b)) {
		result = pa_set ? 2 : 1;
		goto out;
	}

	if (dmet_codes(ZSTR_VAL(b), ZSTR_LEN(b), 2, &pb, &sb, max_length) == FAILURE) {
		goto out_throw;
	}

	if (dmet_code_eq(&pa, &pb, cap)) {
		result = 2;                                       /* primaries agree */
	} else if (dmet_code_eq(&pa, &sb, cap) || dmet_code_eq(&sa, &pb, cap)
			|| dmet_code_eq(&sa, &sb, cap)) {
		result = 1;                                       /* an alternate crosses */
	}

out:
	dmet_buf_free(&pa);
	dmet_buf_free(&sa);
	dmet_buf_free(&pb);
	dmet_buf_free(&sb);
	RETURN_LONG(result);

out_throw:
	dmet_buf_free(&pa);
	dmet_buf_free(&sa);
	dmet_buf_free(&pb);
	dmet_buf_free(&sb);
	if (dmet_has_oom()) return;
	RETURN_THROWS();
}
