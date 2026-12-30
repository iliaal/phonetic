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

/* Daitch-Mokotoff Soundex engine. Rule data (dmrules.txt) is vendored from
 * Apache Commons Codec (Apache-2.0) and compiled in via the generated
 * dm_data.h. This engine replicates Commons Codec 1.17.1
 * DaitchMokotoffSoundex.soundex() (branching enabled). */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "php.h"
#include "php_phonetic.h"
#include "phonetic_utf8.h"
#include "dm_data.h"

#include <string.h>

#define DMS_MAX 6

/* Bound per-character branching work on untrusted input. */
#define DMS_MAX_INPUT PHONETIC_MAX_RULED_INPUT

/* Match Java Character.isWhitespace: exclude no-break spaces and U+0085. */
static int dms_is_ws(uint32_t cp)
{
	if (cp >= 0x09 && cp <= 0x0D) return 1;
	if (cp >= 0x1C && cp <= 0x1F) return 1;
	if (cp == 0x20) return 1;
	if (cp == 0x1680) return 1;
	if (cp >= 0x2000 && cp <= 0x2006) return 1;     /* 0x2007 (figure space) excluded */
	if (cp >= 0x2008 && cp <= 0x200A) return 1;
	if (cp == 0x2028 || cp == 0x2029) return 1;
	if (cp == 0x205F) return 1;
	if (cp == 0x3000) return 1;
	return 0;
}

typedef struct {
	char code[8];             /* accumulated digits, NUL-terminated, zero-padded */
	int  len;
	char lastrep[4];          /* last replacement applied (<= 3 chars), zero-padded */
	int  lastlen;             /* strlen(lastrep) */
	int  last_null;           /* 1 while no replacement has been applied yet */
} dms_branch;

/* Linear scans avoid hash overhead for small sets; hash larger sets to
 * avoid quadratic deduplication. */
#define DMS_HASH_MIN 16

/* Bound per-character work by retaining the first 128 distinct branches
 * in insertion order; later branches are discarded deterministically. */
#define DMS_MAX_BRANCHES 128
#define DMS_MAX_WORK 32768

/* Parsed alternatives (at most DMS_CAP_CODE_LEN chars) fit a zero-padded lastrep row. */
typedef char dms_alt_fits_lastrep[DMS_CAP_CODE_LEN < sizeof(((dms_branch *) 0)->lastrep) ? 1 : -1];

/* Branches kept inline in the set before the first heap allocation. */
#define DMS_INLINE_BRANCHES 8

typedef struct {
	dms_branch *b;      /* inl until the set outgrows it, then heap */
	int         n;
	int         cap;
	int        *hash;   /* open addressing: slot holds (b-index + 1); 0 = empty */
	int         hmask;  /* (hash size - 1), a power-of-two mask; 0 when unbuilt */
	dms_branch  inl[DMS_INLINE_BRANCHES];
} dms_set;

/* Sets point into themselves, so they are used in place and never copied. */
static void dms_set_init(dms_set *s)
{
	s->b = s->inl;
	s->n = 0;
	s->cap = DMS_INLINE_BRANCHES;
	s->hash = NULL;
	s->hmask = 0;
}

static void dms_set_free(dms_set *s)
{
	if (s->b != s->inl) {
		efree(s->b);
	}
	if (s->hash) {
		efree(s->hash);
	}
	s->b = s->inl;
	s->n = 0;
	s->cap = DMS_INLINE_BRANCHES;
	s->hash = NULL;
	s->hmask = 0;
}

/* Codes compare as one zero-padded word: bytes past the NUL stay zero
 * because branches start zeroed, codes only grow, and nothing writes past
 * the NUL at index DMS_MAX, so code[7] is always 0. */
typedef char dms_code_is_one_word[sizeof(((dms_branch *) 0)->code) == sizeof(uint64_t) ? 1 : -1];

static zend_always_inline uint64_t dms_code_word(const char *s)
{
	uint64_t w;
	memcpy(&w, s, sizeof w);
	return w;
}

static zend_always_inline unsigned dms_code_hash(const char *s)
{
	uint64_t w = dms_code_word(s);

	w = (w ^ (w >> 32)) * 0x9E3779B97F4A7C15ull;   /* fold so every digit reaches the slot bits */
	return (unsigned) (w >> 32);
}

/* (Re)build the index over the current b[0..n-1], sized to keep load <= 0.5. */
static void dms_hash_build(dms_set *s)
{
	int size = 32, i;

	while (size < s->cap * 2) {
		size <<= 1;
	}
	if (s->hash) {
		efree(s->hash);
	}
	s->hash = ecalloc((size_t) size, sizeof(int));
	s->hmask = size - 1;
	for (i = 0; i < s->n; i++) {
		unsigned slot = dms_code_hash(s->b[i].code) & (unsigned) s->hmask;
		while (s->hash[slot]) {
			slot = (slot + 1) & (unsigned) s->hmask;
		}
		s->hash[slot] = i + 1;
	}
}

static void dms_set_push(dms_set *s, const dms_branch *br)
{
	if (s->n >= DMS_MAX_BRANCHES) {
		return;
	}
	if (s->n == s->cap) {
		s->cap *= 2;
		if (s->b == s->inl) {
			s->b = emalloc((size_t) s->cap * sizeof(dms_branch));
			memcpy(s->b, s->inl, sizeof s->inl);
		} else {
			s->b = erealloc(s->b, (size_t) s->cap * sizeof(dms_branch));
		}
		if (s->hash) {
			dms_hash_build(s);
		}
	}
	s->b[s->n] = *br;
	if (!s->hash && s->n + 1 >= DMS_HASH_MIN) {
		dms_hash_build(s);
	}
	if (s->hash) {
		unsigned slot = dms_code_hash(br->code) & (unsigned) s->hmask;
		while (s->hash[slot]) {
			slot = (slot + 1) & (unsigned) s->hmask;
		}
		s->hash[slot] = s->n + 1;
	}
	s->n++;
}

/* Index of a branch whose accumulated code equals `code`, or -1. Insertion
 * order in b[] is preserved either way, so output is identical to the scan. */
static int dms_set_find(const dms_set *s, const char *code)
{
	int i;

	if (s->hash) {
		unsigned slot = dms_code_hash(code) & (unsigned) s->hmask;
		int idx;
		while ((idx = s->hash[slot]) != 0) {
			if (dms_code_word(s->b[idx - 1].code) == dms_code_word(code)) {
				return idx - 1;
			}
			slot = (slot + 1) & (unsigned) s->hmask;
		}
		return -1;
	}
	for (i = 0; i < s->n; i++) {
		if (dms_code_word(s->b[i].code) == dms_code_word(code)) {
			return i;
		}
	}
	return -1;
}

/* Insert preserving first occurrence (mirrors LinkedHashSet<Branch>, where
 * Branch identity is its accumulated string). */
static void dms_set_push_dedup(dms_set *s, const dms_branch *br)
{
	if (dms_set_find(s, br->code) < 0) {
		dms_set_push(s, br);
	}
}

/* Empty the set for reuse, keeping the branch and hash allocations so the
 * per-character generation swap in dms_encode doesn't allocate. */
static void dms_set_reset(dms_set *s)
{
	s->n = 0;
	if (s->hash) {
		memset(s->hash, 0, ((size_t) s->hmask + 1) * sizeof(int));
	}
}

/* Commons Codec Branch.processNextReplacement. A replacement is skipped when
 * the previous replacement already ends with it, unless forced (mn/nm). */
static void dms_process(dms_branch *br, const char *rep, int replen, int force)
{
	int append;

	if (br->last_null || force) {
		append = 1;
	} else {
		int ll = br->lastlen;
		if (replen > ll) {
			append = 1;
		} else {
			int k;
			append = 0;
			for (k = 0; k < replen; k++) {
				if (br->lastrep[ll - replen + k] != rep[k]) {
					append = 1;
					break;
				}
			}
		}
	}

	if (append && br->len < DMS_MAX) {
		int i;
		for (i = 0; i < replen && br->len < DMS_MAX; i++) {
			br->code[br->len++] = rep[i];
		}
		br->code[br->len] = '\0';
	}

	/* Update lastrep even when no digits were appended; oversized rules are corrupt. */
	if (replen > (int) sizeof(br->lastrep) - 1) {
		zend_error_noreturn(E_CORE_ERROR,
			"phonetic: DM rule code alternative exceeds %d chars",
			(int) (sizeof(br->lastrep) - 1));
	}
	/* rep is a zero-padded row of at least sizeof(lastrep) bytes. */
	memcpy(br->lastrep, rep, sizeof br->lastrep);
	br->lastlen = replen;
	br->last_null = 0;
}

/* Read-only after MINIT: cached lengths and first-byte buckets avoid
 * rescanning all rules and measuring patterns for each input character. */
static int *g_dms_plen;        /* [dm_rules_count] strlen(pattern) */
static int *g_dms_order;       /* [dm_rules_count] rule indices grouped by first byte */
static uint64_t *g_dms_pword; /* [dm_rules_count] pattern bytes, zero-padded, in order[] position */
static uint64_t *g_dms_pmask; /* [dm_rules_count] 0xFF over the pattern's bytes, in order[] position */
static int  g_dms_off[256];
static int  g_dms_cnt[256];

/* A rule code column split on '|' into zero-padded rows, so a replacement's
 * lastrep compares as one word. */
typedef struct {
	char alts[DMS_CAP_CODE_ALTS][sizeof(((dms_branch *) 0)->lastrep)];
	int  altlen[DMS_CAP_CODE_ALTS];
	int  nalts;
} dms_field;

/* Code columns parsed once at MINIT. g_dms_field_of[rule * 3 + k] (k: at_start,
 * before_vowel, default) points at g_dms_fields, where columns with the same
 * text share one entry: dms_encode keys its transition cache on that pointer. */
static dms_field *g_dms_fields;
static const dms_field **g_dms_field_of;

/* The generator enforces both caps; exceeding either means corrupt rule data. */
static void dms_parse_field(const char *p, dms_field *f)
{
	int wl = 0;

	memset(f, 0, sizeof *f);
	for (;;) {
		if (*p == '|' || *p == '\0') {
			f->altlen[f->nalts] = wl;
			f->nalts++;
			if (*p == '\0') {
				break;
			}
			if (f->nalts >= DMS_CAP_CODE_ALTS) {
				zend_error_noreturn(E_CORE_ERROR,
					"phonetic: DM rule code field exceeds %d alternatives",
					DMS_CAP_CODE_ALTS);
			}
			wl = 0;
			p++;
		} else {
			if (wl >= DMS_CAP_CODE_LEN) {
				zend_error_noreturn(E_CORE_ERROR,
					"phonetic: DM rule code alternative exceeds %d chars",
					DMS_CAP_CODE_LEN);
			}
			f->alts[f->nalts][wl++] = *p;
			p++;
		}
	}
}

static const char *dms_field_text(size_t i)
{
	const dm_rule *rule = &dm_rules[i / 3];

	switch (i % 3) {
		case 0:  return rule->at_start;
		case 1:  return rule->before_vowel;
		default: return rule->default_code;
	}
}

static void dms_init_fields(void)
{
	size_t i, j, n = dm_rules_count * 3, nuniq = 0;

	g_dms_fields   = pemalloc(n * sizeof(dms_field), 1);
	g_dms_field_of = pemalloc(n * sizeof(dms_field *), 1);
	for (i = 0; i < n; i++) {
		const char *text = dms_field_text(i);

		/* Equal text means equal replacements, so a transition cached for
		 * one rule's column also holds for any other rule with that text. */
		for (j = 0; j < i; j++) {
			if (strcmp(dms_field_text(j), text) == 0) {
				break;
			}
		}
		if (j < i) {
			g_dms_field_of[i] = g_dms_field_of[j];
		} else {
			dms_parse_field(text, &g_dms_fields[nuniq]);
			g_dms_field_of[i] = &g_dms_fields[nuniq++];
		}
	}
}

typedef struct {
	uint32_t cp;
	const char *to;
	size_t to_len;
} dms_fold_entry;

static dms_fold_entry g_dms_folds[sizeof(dm_foldings) / sizeof(dm_foldings[0])];
static size_t g_dms_folds_count;

static void dms_init_folds(void)
{
	g_dms_folds_count = 0;
	for (size_t f = 0; f < dm_foldings_count; f++) {
		const dm_folding *fold = &dm_foldings[f];
		char bytes[DMS_CAP_FOLD_FROM];
		int consumed;
		uint32_t cp = ph_u8_next(fold->from, (size_t) fold->from_len, &consumed);
		size_t pos;

		/* Only a non-ASCII code point with the original canonical spelling
		 * can reach the lookup. The former byte scan could not match other keys. */
		if (cp < 0x80 || consumed != fold->from_len
				|| ph_u8_encode_cp(cp, bytes) != fold->from_len) {
			continue;
		}
		/* Stable insertion keeps the first rule for duplicate keys. */
		pos = g_dms_folds_count++;
		while (pos > 0 && g_dms_folds[pos - 1].cp > cp) {
			g_dms_folds[pos] = g_dms_folds[pos - 1];
			pos--;
		}
		g_dms_folds[pos].cp = cp;
		g_dms_folds[pos].to = fold->to;
		g_dms_folds[pos].to_len = strlen(fold->to);
	}
}

static const dms_fold_entry *dms_find_fold(uint32_t cp)
{
	size_t lo = 0, hi = g_dms_folds_count;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (g_dms_folds[mid].cp < cp) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	return lo < g_dms_folds_count && g_dms_folds[lo].cp == cp ? &g_dms_folds[lo] : NULL;
}

void dms_minit(void)
{
	size_t r;
	int b, pos;
	int fillpos[256];

	dms_init_folds();
	dms_init_fields();
	g_dms_plen   = pemalloc(dm_rules_count * sizeof(int), 1);
	g_dms_order  = pemalloc(dm_rules_count * sizeof(int), 1);

	memset(g_dms_cnt, 0, sizeof g_dms_cnt);
	for (r = 0; r < dm_rules_count; r++) {
		const char *pat = dm_rules[r].pattern;
		int pb = (int) strlen(pat);
		g_dms_plen[r]   = pb;
		if (pb > 0) {
			g_dms_cnt[(unsigned char) pat[0]]++;
		}
	}

	pos = 0;
	for (b = 0; b < 256; b++) {
		g_dms_off[b] = pos;
		pos += g_dms_cnt[b];
	}

	memcpy(fillpos, g_dms_off, sizeof fillpos);
	for (r = 0; r < dm_rules_count; r++) {
		if (g_dms_plen[r] > 0) {
			unsigned char fb = (unsigned char) dm_rules[r].pattern[0];
			g_dms_order[fillpos[fb]++] = (int) r;
		}
	}
	/* Stable longest-first buckets let encoding stop at the first match.
	 * Equal-length rules keep their source order, as in the full scan. */
	for (b = 0; b < 256; b++) {
		int start = g_dms_off[b], end = start + g_dms_cnt[b];
		for (pos = start + 1; pos < end; pos++) {
			int rr = g_dms_order[pos], j = pos;
			while (j > start && g_dms_plen[g_dms_order[j - 1]] < g_dms_plen[rr]) {
				g_dms_order[j] = g_dms_order[j - 1];
				j--;
			}
			g_dms_order[j] = rr;
		}
	}

	/* One masked word compare per rule. Patterns hold no NUL byte, so the
	 * zero padding after the cleaned input also rejects overlong patterns. */
	g_dms_pword = pemalloc(dm_rules_count * sizeof(uint64_t), 1);
	g_dms_pmask = pemalloc(dm_rules_count * sizeof(uint64_t), 1);
	for (pos = 0; pos < g_dms_off[255] + g_dms_cnt[255]; pos++) {
		unsigned char pw[sizeof(uint64_t)] = {0}, pm[sizeof(uint64_t)] = {0};
		int rr = g_dms_order[pos], pb = g_dms_plen[rr];

		if (pb > (int) sizeof(uint64_t)) {
			zend_error_noreturn(E_CORE_ERROR,
				"phonetic: DM rule pattern exceeds %d bytes", (int) sizeof(uint64_t));
		}
		memcpy(pw, dm_rules[rr].pattern, (size_t) pb);
		memset(pm, 0xFF, (size_t) pb);
		memcpy(&g_dms_pword[pos], pw, sizeof pw);
		memcpy(&g_dms_pmask[pos], pm, sizeof pm);
	}
}

void dms_mshutdown(void)
{
	if (g_dms_plen)   { pefree(g_dms_plen, 1);   g_dms_plen = NULL; }
	if (g_dms_order)  { pefree(g_dms_order, 1);  g_dms_order = NULL; }
	if (g_dms_pword)  { pefree(g_dms_pword, 1);  g_dms_pword = NULL; }
	if (g_dms_pmask)  { pefree(g_dms_pmask, 1);  g_dms_pmask = NULL; }
	if (g_dms_fields) { pefree(g_dms_fields, 1); g_dms_fields = NULL; }
	/* Cast drops const from the pointed-to entries only; MSVC warns (C4090) otherwise. */
	if (g_dms_field_of) { pefree((void *) g_dms_field_of, 1); g_dms_field_of = NULL; }
}

/* Cleaned-input buffer: starts on the caller's stack and moves to the heap
 * only when a long input outgrows it. */
#define DMS_CLEAN_INLINE 256
#define DMS_CLEAN_PAD    sizeof(uint64_t)

typedef struct {
	char  *p;
	size_t len;
	size_t cap;
	char   inl[DMS_CLEAN_INLINE];
} dms_buf;

static void dms_buf_append(dms_buf *b, const char *s, size_t n)
{
	/* Appends are at most DMS_CLEAN_PAD bytes and cap starts at 256, so one doubling fits. */
	if (n > b->cap - b->len) {
		size_t cap = b->cap * 2;
		if (b->p == b->inl) {
			b->p = emalloc(cap);
			memcpy(b->p, b->inl, b->len);
		} else {
			b->p = erealloc(b->p, cap);
		}
		b->cap = cap;
	}
	memcpy(b->p + b->len, s, n);
	b->len += n;
}

/* A word of ASCII spaces and/or tabs becomes bytes 0x00 or 0x29
 * after xor with spaces. Reconstruct each byte from its low bit to
 * recognize exactly those two values. Both are stripped whitespace and
 * neither can continue a preceding multibyte sequence. */
static zend_always_inline int dms_padding_word(const char *src)
{
	uint64_t word;
	memcpy(&word, src, sizeof(word));
	word ^= UINT64_C(0x2020202020202020);
	return word == (word & UINT64_C(0x0101010101010101)) * 0x29u;
}

static zend_never_inline void dms_trim_padding_words(const char **src, size_t *len)
{
	while (*len >= sizeof(uint64_t) && dms_padding_word(*src)) {
		*src += sizeof(uint64_t);
		*len -= sizeof(uint64_t);
	}
	while (*len >= sizeof(uint64_t) && dms_padding_word(*src + *len - sizeof(uint64_t))) {
		*len -= sizeof(uint64_t);
	}
}

/* Clean the input: drop whitespace, lower-case, then apply accent/ligature
 * folding. Output is a UTF-8 byte run. */
static void dms_cleanup(const char *s, size_t len, dms_buf *out)
{
	size_t i = 0;

	while (i < len) {
		int cl;
		uint32_t cp;
		unsigned char b = (unsigned char) s[i];

		/* ASCII fast path: same whitespace set and lowercasing as below. */
		if (b < 0x80) {
			i++;
			if ((b >= 0x09 && b <= 0x0D) || (b >= 0x1C && b <= 0x20)) {
				continue;
			}
			if (b >= 'A' && b <= 'Z') {
				b += 'a' - 'A';
			}
			if (out->len == out->cap) {
				char ch = (char) b;
				dms_buf_append(out, &ch, 1);
			} else {
				out->p[out->len++] = (char) b;
			}
			continue;
		}

		cp = ph_u8_next(s + i, len - i, &cl);
		i += cl;

		if (dms_is_ws(cp)) {
			continue;
		}

		cp = ph_lc_latin(cp);

		if (cp < 0x80) {
			char c = (char) cp;
			dms_buf_append(out, &c, 1);
			continue;
		}

		{
			const dms_fold_entry *fold = dms_find_fold(cp);
			if (fold != NULL) {
				dms_buf_append(out, fold->to, fold->to_len);
			} else {
				char tmp[DMS_CAP_FOLD_FROM];
				int width = ph_u8_encode_cp(cp, tmp);
				dms_buf_append(out, tmp, (size_t) width);
			}
		}
	}
}

static int dms_is_vowel(char c)
{
	return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u';
}

/* Return whether any rule matched, or -1 after throwing a budget error.
 * Unencodable input still emits 000000 for oracle parity, but cannot match. */
static int dms_encode(const char *buf, size_t buflen, dms_set *out)
{
	dms_set setA, setB;
	dms_set *cur = &setA, *next = &setB;
	dms_branch init;
	uint32_t last_char = 0;
	const dms_field *transition[2] = {NULL, NULL};
	int transition_force[2] = {0, 0};
	int generation = 0;
	unsigned work = 0;
	size_t index = 0;
	int i, coded = 0;

	dms_set_init(&setA);
	dms_set_init(&setB);
	memset(&init, 0, sizeof init);
	init.last_null = 1;
	dms_set_push(cur, &init);

	while (index < buflen) {
		int cplen;
		uint32_t cp = ph_u8_next(buf + index, buflen - index, &cplen);
		int best = -1;
		int best_bytes = 0;
		const dms_field *field;
		int at_start;
		int force;

		/* Choose the longest matching pattern within this first-byte bucket.
		 * buf has DMS_CLEAN_PAD zero bytes after buflen (see dms_codes). */
		{
			unsigned char fb = (unsigned char) buf[index];
			int off = g_dms_off[fb], end = off + g_dms_cnt[fb], t;
			uint64_t w;

			memcpy(&w, buf + index, sizeof w);
			for (t = off; t < end; t++) {
				if ((w & g_dms_pmask[t]) != g_dms_pword[t]) {
					continue;
				}
				/* Matching UTF-8 patterns are prefixes of the same input, so
				 * byte length has the same ordering as code-point length.
				 * The bucket is longest-first, with ties in source order. */
				best = g_dms_order[t];
				best_bytes = g_dms_plen[best];
				break;
			}
		}

		if (best < 0) {
			index += cplen;
			continue;
		}
		coded = 1;

		at_start = (last_char == 0);
		if (at_start) {
			field = g_dms_field_of[(size_t) best * 3];
		} else {
			size_t na = index + (size_t) best_bytes;
			char nx = (na < buflen) ? buf[na] : '\0';
			field = g_dms_field_of[(size_t) best * 3 + (dms_is_vowel(nx) ? 1 : 2)];
		}

		force = (last_char == 'm' && cp == 'n') || (last_char == 'n' && cp == 'm');

		/* A cached transition is valid only while both generations retain
		 * their codes, insertion order, and replacement-suppression state.
		 * field is interned by text, so rules with equal columns share it. */
		if (transition[generation] != field || transition_force[generation] != force) {
			int previous_n = next->n;
			int unchanged = 1;
			const int nalts = field->nalts;

			dms_set_reset(next);
			for (i = 0; i < cur->n && next->n < DMS_MAX_BRANCHES; i++) {
				int ai;
				for (ai = 0; ai < nalts && next->n < DMS_MAX_BRANCHES; ai++) {
					dms_branch nb = cur->b[i];
					if (work >= DMS_MAX_WORK) {
						zend_value_error("phonetic: DM Soundex encode exceeds work budget");
						coded = -1;
						goto done;
					}
					work++;
					dms_process(&nb, field->alts[ai], field->altlen[ai], force);
					if (dms_set_find(next, nb.code) >= 0) {
						continue;
					}
					if (unchanged) {
						if (next->n >= previous_n) {
							unchanged = 0;
						} else {
							const dms_branch *old = &next->b[next->n];
							unchanged = old->len == nb.len &&
								old->last_null == nb.last_null &&
								dms_code_word(old->code) == dms_code_word(nb.code) &&
								memcmp(old->lastrep, nb.lastrep, sizeof nb.lastrep) == 0;
						}
					}
					dms_set_push(next, &nb);
				}
			}
			if (!unchanged || next->n != previous_n) {
				transition[generation ^ 1] = NULL;
			}
			transition[generation] = field;
			transition_force[generation] = force;
		}
		{
			dms_set *tmp = cur;
			cur = next;
			next = tmp;
		}
		generation ^= 1;

		last_char = cp;
		index += (size_t) best_bytes;

		/* Once every branch has six digits, later replacements cannot change
		 * any code or its insertion order. Partial branches must keep running. */
		for (i = 0; i < cur->n; i++) {
			if (cur->b[i].len < DMS_MAX) {
				break;
			}
		}
		if (i == cur->n) {
			break;
		}
	}

	for (i = 0; i < cur->n; i++) {
		dms_branch *br = &cur->b[i];
		while (br->len < DMS_MAX) {
			br->code[br->len++] = '0';
		}
		br->code[DMS_MAX] = '\0';
		dms_set_push_dedup(out, br);
	}
done:
	dms_set_free(&setA);
	dms_set_free(&setB);
	return coded;
}

/* Encode `input` into its Daitch-Mokotoff code set. Returns 1 when the input
 * actually coded (at least one rule matched), 0 otherwise, or -1 on error. */
static int dms_codes(zend_string *input, dms_set *out)
{
	dms_buf cleaned;
	int coded;

	dms_set_init(out);
	if (ZSTR_LEN(input) == 0) {
		return 0;
	}
	cleaned.p = cleaned.inl;
	cleaned.len = 0;
	cleaned.cap = sizeof cleaned.inl;
	const char *src = ZSTR_VAL(input);
	size_t len = ZSTR_LEN(input);
	/* Avoid changing the hot cleanup loop for ordinary names. */
	if (UNEXPECTED(len >= 32 && (src[0] == ' ' || src[0] == '\t'
		|| src[len - 1] == ' ' || src[len - 1] == '\t'))) {
		dms_trim_padding_words(&src, &len);
	}
	dms_cleanup(src, len, &cleaned);
	/* Zero padding lets dms_encode read a full pattern word at any index. */
	{
		static const char pad[DMS_CLEAN_PAD] = {0};
		dms_buf_append(&cleaned, pad, DMS_CLEAN_PAD);
		cleaned.len -= DMS_CLEAN_PAD;
	}
	coded = dms_encode(cleaned.p, cleaned.len, out);
	if (cleaned.p != cleaned.inl) {
		efree(cleaned.p);
	}
	return coded;
}

PHP_FUNCTION(dm_soundex)
{
	zend_string *input;
	dms_set out;
	int i;

	ZEND_PARSE_PARAMETERS_START(1, 1)
		Z_PARAM_STR(input)
	ZEND_PARSE_PARAMETERS_END();

	if (ZSTR_LEN(input) > DMS_MAX_INPUT) {
		zend_argument_value_error(1, "must not exceed %d bytes", DMS_MAX_INPUT);
		RETURN_THROWS();
	}

	/* Empty input maps to an empty list (API contract); any non-empty input
	 * runs the engine, matching the oracle even when nothing codes. */
	if (ZSTR_LEN(input) == 0) {
		array_init(return_value);
		return;
	}

	if (dms_codes(input, &out) < 0) {
		dms_set_free(&out);
		RETURN_THROWS();
	}
	array_init_size(return_value, (uint32_t) out.n);
	for (i = 0; i < out.n; i++) {
		add_next_index_stringl(return_value, out.b[i].code, DMS_MAX);
	}
	dms_set_free(&out);
}

PHP_FUNCTION(dm_soundex_match)
{
	zend_string *a, *b;
	dms_set sa, sb;
	int i, ca, cb;
	zend_bool matched = 0;

	ZEND_PARSE_PARAMETERS_START(2, 2)
		Z_PARAM_STR(a)
		Z_PARAM_STR(b)
	ZEND_PARSE_PARAMETERS_END();

	if (ZSTR_LEN(a) > DMS_MAX_INPUT) {
		zend_argument_value_error(1, "must not exceed %d bytes", DMS_MAX_INPUT);
		RETURN_THROWS();
	}
	if (ZSTR_LEN(b) > DMS_MAX_INPUT) {
		zend_argument_value_error(2, "must not exceed %d bytes", DMS_MAX_INPUT);
		RETURN_THROWS();
	}

	/* Require a rule match on both sides; padded 000000 alone is not a homophone. */
	ca = dms_codes(a, &sa);
	if (ca < 0) {
		dms_set_free(&sa);
		RETURN_THROWS();
	}
	if (!ca) {
		dms_set_free(&sa);
		RETURN_FALSE;
	}
	if (zend_string_equals(a, b)) {
		dms_set_free(&sa);
		RETURN_TRUE;
	}
	cb = dms_codes(b, &sb);
	if (cb < 0) {
		dms_set_free(&sa);
		dms_set_free(&sb);
		RETURN_THROWS();
	}

	if (cb) {
		for (i = 0; i < sa.n; i++) {
			if (dms_set_find(&sb, sa.b[i].code) >= 0) {
				matched = 1;
				break;
			}
		}
	}

	dms_set_free(&sa);
	dms_set_free(&sb);

	RETURN_BOOL(matched);
}
