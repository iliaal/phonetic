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

/* Beider-Morse Phonetic Matching engine. Rule data is vendored from Apache
 * Commons Codec (Apache-2.0) and compiled in via the generated bmpm_data.h.
 *
 * The engine reproduces the semantics of Commons Codec's PhoneticEngine with
 * its default BeiderMorseEncoder settings (concat = true, maxPhonemes = 20).
 * All transliteration matching runs over Unicode code points so multi-byte
 * patterns and character classes line up with the reference (which matches on
 * Java chars); generated phoneme output is pure ASCII. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#include <intrin.h>
#endif

#include "php.h"
#include "php_phonetic.h"
#include "phonetic_utf8.h"
#include "bmpm_data.h"

#define BMPM_MAX_PHONEMES 20

/* Final passes multiply the per-application cap (20 -> 400 -> 8000), and
 * prefix recursion multiplies encodes. Charge merged phonemes and text bytes
 * across the entire recursion tree; each bmpm_match operand gets its own budget. */
#define BMPM_MAX_ENCODE_PHONEMES 2048
#define BMPM_MAX_ENCODE_BYTES    (4U * 1024U * 1024U)
#define BMPM_MAX_OUTPUT_RATIO    256U

/* pb_apply recopies accumulated text on each rule hit: O(length^2) work can
 * produce few distinct phonemes. The 32 MiB copy budget also admits the
 * 4096-byte repeated-'a' boundary test (~8.4 MB copied). */
#define BMPM_MAX_ENCODE_WORK     (32UL * 1024 * 1024)

/* Prefix recursion repeats language guessing even when no phonemes form.
 * Charge input length x rule count separately from text copies; 4 Mi units
 * leaves headroom above the 4096-byte boundary test (~1 M units). */
#define BMPM_MAX_ENCODE_GUESS    (4UL * 1024 * 1024)

typedef struct {
	size_t phonemes;   /* distinct phonemes merged so far across this encode */
	size_t bytes;      /* phoneme-text bytes merged so far across this encode */
	size_t work;       /* phoneme-text bytes copied by pb_apply this encode */
	size_t guess;      /* language-guess scan units (input len x rule count) */
	size_t output;     /* serialized leaf text, separators, and prefix punctuation */
	size_t output_limit;
} bm_budget;

static zend_always_inline zend_result bm_budget_charge_work(bm_budget *bud, size_t amt)
{
	bud->work += amt;
	if (bud->work > BMPM_MAX_ENCODE_WORK) {
		zend_value_error("phonetic: BMPM encode exceeds work budget");
		return FAILURE;
	}
	return SUCCESS;
}

static zend_always_inline zend_result bm_budget_charge_guess(bm_budget *bud, size_t amt)
{
	bud->guess += amt;
	if (bud->guess > BMPM_MAX_ENCODE_GUESS) {
		zend_value_error("phonetic: BMPM encode exceeds language-guess budget");
		return FAILURE;
	}
	return SUCCESS;
}

static zend_result bm_budget_charge_output(bm_budget *bud, size_t amt)
{
	if (amt > bud->output_limit - bud->output) {
		zend_value_error("phonetic: BMPM encode exceeds output size budget");
		return FAILURE;
	}
	bud->output += amt;
	return SUCCESS;
}

/* Estimate linear dedupe cost as incoming count x widest text. Hash above
 * this threshold to avoid repeated long comparisons; small sets avoid allocations. */
#define BM_FINAL_HASH_MIN_WORK 128

/* Final phoneme sets up to this size are sorted by insertion. */
#define BM_FINAL_INSERTION_SORT_MAX 32

#define BMPM_MAX_INPUT PHONETIC_MAX_RULED_INPUT

/* Keep in sync with phonetic.stub.php. Accuracy values must stay disjoint
 * from name-type values 0/1/2 so misplaced constants fail validation. */
#define PH_BMPM_APPROX 10
#define PH_BMPM_EXACT  20

/* Each GENERIC prefix branches into remainder/combined encodes. At this
 * depth, encode inline without branching to bound recursion and fan-out. */
#define BMPM_MAX_PREFIX_DEPTH 6

typedef uint32_t langset_t;
#define LS_NONE 0u
#define LS_ANY  0xFFFFFFFFu

/* Lowercase supported Latin and Cyrillic; accent handling stays in the rules.
 * Greek final sigma requires positional logic,
 * so Greek case folding is unsupported. */
static uint32_t bm_lc_cp(uint32_t c)
{
	if (c >= 0x0410 && c <= 0x042F) return c + 0x20;   /* \u0410-\u042F -> \u0430-\u044F */
	if (c >= 0x0400 && c <= 0x040F) return c + 0x50;   /* incl. YO (U+0401) */
	if (c >= 0x0460 && c <= 0x0481) return (c & 1u) ? c : c + 1;
	if (c >= 0x048A && c <= 0x04BF) return (c & 1u) ? c : c + 1;
	if (c == 0x04C0) return 0x04CF;
	if (c >= 0x04C1 && c <= 0x04CE) return (c & 1u) ? c + 1 : c;
	if (c >= 0x04D0 && c <= 0x052F) return (c & 1u) ? c : c + 1;
	return ph_lc_latin(c);
}

static const bmpm_language_list *bm_nt_langs(int nt)
{
	size_t i;
	for (i = 0; i < bmpm_language_lists_count; i++) {
		if (bmpm_language_lists[i].name_type == nt) {
			return &bmpm_language_lists[i];
		}
	}
	return NULL;
}

static langset_t ls_full(int nt)
{
	const bmpm_language_list *l = bm_nt_langs(nt);
	/* langset_t is 32 bits; CAP is 31 so full masks stay in range. Generator
	 * enforces the same bound; fail hard on corrupt tables. */
	if (l == NULL || l->count == 0 || l->count > BMPM_CAP_LANGUAGES) {
		zend_error_noreturn(E_CORE_ERROR,
			"phonetic: language list for name type exceeds BMPM_CAP_LANGUAGES (%d)",
			BMPM_CAP_LANGUAGES);
	}
	return (langset_t) ((1u << l->count) - 1u);
}

static int bm_lang_index(int nt, const char *name, size_t len)
{
	const bmpm_language_list *l = bm_nt_langs(nt);
	size_t i;
	if (l == NULL) {
		return -1;
	}
	for (i = 0; i < l->count; i++) {
		if (strlen(l->languages[i]) == len && memcmp(l->languages[i], name, len) == 0) {
			return (int) i;
		}
	}
	return -1;
}

static langset_t bm_parse_lang_list(int nt, const char *s)
{
	langset_t mask = 0;
	const char *p = s;
	while (*p) {
		const char *start = p;
		int idx;
		while (*p && *p != '+') p++;
		idx = bm_lang_index(nt, start, (size_t) (p - start));
		if (idx >= 0) {
			if ((unsigned) idx >= BMPM_CAP_LANGUAGES) {
				zend_error_noreturn(E_CORE_ERROR,
					"phonetic: language index exceeds BMPM_CAP_LANGUAGES (%d)",
					BMPM_CAP_LANGUAGES);
			}
			mask |= (1u << idx);
		}
		if (*p == '+') p++;
	}
	return mask;
}

static langset_t ls_restrict(langset_t a, langset_t b)
{
	if (a == LS_ANY) return b;
	if (b == LS_ANY) return a;
	return a & b;
}

static langset_t ls_merge(langset_t a, langset_t b)
{
	if (a == LS_NONE) return b;
	if (a == LS_ANY) return b;
	if (b == LS_NONE) return a;
	if (b == LS_ANY) return LS_ANY;
	return a | b;
}

/* Index of the lowest set bit; ls is guaranteed non-zero by the caller. */
static int ls_ctz(uint32_t ls)
{
#if defined(__GNUC__) || defined(__clang__)
	return __builtin_ctz(ls);
#elif defined(_MSC_VER)
	unsigned long idx;
	_BitScanForward(&idx, ls);
	return (int) idx;
#else
	int n = 0;
	while (!(ls & 1u)) { ls >>= 1; n++; }
	return n;
#endif
}

static int ls_singleton_lang(int nt, langset_t ls, const char **name)
{
	if (ls == LS_ANY || ls == LS_NONE) return 0;
	if ((ls & (ls - 1)) != 0) return 0;       /* more than one bit */
	int idx = ls_ctz(ls);
	*name = bm_nt_langs(nt)->languages[idx];
	return 1;
}

static int bm_classmember(const uint32_t *cls, int cn, uint32_t c)
{
	int i;
	for (i = 0; i < cn; i++) {
		if (cls[i] == c) return 1;
	}
	return 0;
}

static int bm_seqeq(const uint32_t *a, int an, const uint32_t *b, int bn)
{
	int i;
	if (an != bn) return 0;
	for (i = 0; i < an; i++) if (a[i] != b[i]) return 0;
	return 1;
}

static int bm_prefixeq(const uint32_t *seg, int sn, const uint32_t *p, int pn)
{
	int i;
	if (pn > sn) return 0;
	for (i = 0; i < pn; i++) if (seg[i] != p[i]) return 0;
	return 1;
}

static int bm_suffixeq(const uint32_t *seg, int sn, const uint32_t *p, int pn)
{
	int i;
	if (pn > sn) return 0;
	for (i = 0; i < pn; i++) if (seg[sn - pn + i] != p[i]) return 0;
	return 1;
}

typedef struct {
	int             is_class;
	int             negate;
	uint32_t        lit;
	const uint32_t *cls;
	int             cn;
} atom_t;

static int bm_atom_match(const atom_t *a, uint32_t c)
{
	if (a->is_class) {
		int m = bm_classmember(a->cls, a->cn, c);
		return a->negate ? !m : m;
	}
	return c == a->lit;
}

static int bm_atoms_match_at(const uint32_t *seg, int sn, const atom_t *atoms, int na, int p)
{
	int k;
	for (k = 0; k < na; k++) {
		if (p + k >= sn) return 0;
		if (!bm_atom_match(&atoms[k], seg[p + k])) return 0;
	}
	return 1;
}

/* Parse the restricted regex grammar (leading "^", trailing "$", literal and
 * character-class atoms) into an atom array. Class atoms' cls pointers index
 * into R, so R must outlive the parsed atoms. Returns the atom count. */
static int bm_parse_regex(const uint32_t *R, int Rn, atom_t *atoms, int cap, int *as_out, int *ae_out)
{
	int as = 0, ae = 0, pos = 0, end = Rn;
	int na = 0;

	if (Rn > 0 && R[0] == '^') { as = 1; pos = 1; }
	if (end > pos && R[end - 1] == '$') { ae = 1; end--; }

	while (pos < end && na < cap) {
		if (R[pos] == '[') {
			int j = pos + 1, neg = 0, cs;
			if (j < end && R[j] == '^') { neg = 1; j++; }
			cs = j;
			while (j < end && R[j] != ']') j++;
			atoms[na].is_class = 1;
			atoms[na].negate = neg;
			atoms[na].cls = R + cs;
			atoms[na].cn = j - cs;
			na++;
			pos = (j < end) ? j + 1 : end;
		} else {
			atoms[na].is_class = 0;
			atoms[na].negate = 0;
			atoms[na].lit = R[pos];
			na++;
			pos++;
		}
	}

	*as_out = as;
	*ae_out = ae;
	return na;
}

static int bm_atoms_find(int as, int ae, const atom_t *atoms, int na, const uint32_t *seg, int sn)
{
	if (as && ae) {
		if (sn != na) return 0;
		return bm_atoms_match_at(seg, sn, atoms, na, 0);
	}
	if (as) {
		if (sn < na) return 0;
		return bm_atoms_match_at(seg, sn, atoms, na, 0);
	}
	if (ae) {
		if (sn < na) return 0;
		return bm_atoms_match_at(seg, sn, atoms, na, sn - na);
	}
	{
		int p;
		if (na == 0) return 1;
		for (p = 0; p + na <= sn; p++) {
			if (bm_atoms_match_at(seg, sn, atoms, na, p)) return 1;
		}
		return 0;
	}
}

static int bm_decode_buf_or_fail(const char *s, uint32_t *buf, int cap, const char *what)
{
	int n = ph_u8_decode_buf(s, buf, cap);
	if (n < 0) {
		zend_error_noreturn(E_CORE_ERROR, "phonetic: generated BMPM %s exceeds %d code points", what, cap);
	}
	return n;
}

/* Per-rule MINIT tables (context code points, regex atoms, phoneme
 * alternatives) are carved from a few large chunks instead of one malloc
 * each; MSHUTDOWN frees the chunk list. A request never exceeds a chunk:
 * see bm_minit_requests_fit below. */
typedef struct bm_chunk {
	struct bm_chunk *next;
	size_t           used;
	size_t           size;
} bm_chunk;

#define BM_CHUNK_HDR  ZEND_MM_ALIGNED_SIZE(sizeof(bm_chunk))
#define BM_CHUNK_SIZE ((size_t) 64 * 1024)

static bm_chunk *g_minit_chunks;

static void *bm_minit_alloc(size_t n)
{
	bm_chunk *c = g_minit_chunks;
	void *p;

	n = ZEND_MM_ALIGNED_SIZE(n);
	if (c == NULL || c->size - c->used < n) {
		c = pemalloc(BM_CHUNK_HDR + BM_CHUNK_SIZE, 1);
		c->next = g_minit_chunks;
		c->used = 0;
		c->size = BM_CHUNK_SIZE;
		g_minit_chunks = c;
	}
	p = (char *) c + BM_CHUNK_HDR + c->used;
	c->used += n;
	return p;
}

/* A rule context compiled at MINIT into the matcher Commons Codec's
 * pattern() dispatch selects for it, including literal '.' handling. */
typedef enum {
	CTX_ANY,         /* "^" or "$" alone */
	CTX_EQ,          /* ^lit$, including "^$" */
	CTX_PREFIX,      /* ^lit */
	CTX_SUFFIX,      /* lit$ */
	CTX_CLASS_ONLY,  /* ^[cls]$ */
	CTX_CLASS_FIRST, /* ^[cls] */
	CTX_CLASS_LAST,  /* [cls]$ */
	CTX_REGEX        /* anything else: pre-parsed atoms */
} ctx_kind;

typedef struct {
	uint32_t       *R;      /* MINIT chunk; content, cls and atoms point into it */
	ctx_kind        kind;
	const uint32_t *s;      /* literal content or class members */
	int             sn;
	int             should; /* class membership result that matches */
	atom_t         *atoms;  /* CTX_REGEX only, MINIT chunk */
	int             na, as, ae;
} ctx_t;

/* Predecode at MINIT: side 0 adds trailing '$', side 1 leading '^'. */
static void bm_build_ctx(const char *raw, int side, ctx_t *ctx)
{
	uint32_t rb[BMPM_CAP_CONTEXT_CPS];
	int rn = bm_decode_buf_or_fail(raw, rb, BMPM_CAP_CONTEXT_CPS, "rule context");
	int Rn = 0, i, sw, ew, cn, boxes = 0;
	uint32_t *R = bm_minit_alloc((size_t) (rn + 1) * sizeof(uint32_t));
	const uint32_t *content;

	if (side == 1) {
		R[Rn++] = '^';
		for (i = 0; i < rn; i++) R[Rn++] = rb[i];
	} else {
		for (i = 0; i < rn; i++) R[Rn++] = rb[i];
		R[Rn++] = '$';
	}
	ctx->R = R;
	ctx->atoms = NULL;

	sw = R[0] == '^';
	ew = R[Rn - 1] == '$';
	content = R + (sw ? 1 : 0);
	cn = Rn - (sw ? 1 : 0) - (ew ? 1 : 0);
	ctx->s = content;
	ctx->sn = cn;
	for (i = 0; i < cn; i++) if (content[i] == '[') { boxes = 1; break; }

	if (!boxes) {
		if (sw && ew) ctx->kind = CTX_EQ;
		else if (cn == 0) ctx->kind = CTX_ANY;
		else ctx->kind = sw ? CTX_PREFIX : CTX_SUFFIX;
		return;
	}
	if (content[0] == '[' && content[cn - 1] == ']') {
		const uint32_t *inner = content + 1;
		int in_n = cn - 2, hasInner = 0;
		for (i = 0; i < in_n; i++) if (inner[i] == '[') { hasInner = 1; break; }
		if (!hasInner) {
			int negate = in_n > 0 && inner[0] == '^';
			ctx->s = inner + (negate ? 1 : 0);
			ctx->sn = in_n - (negate ? 1 : 0);
			ctx->should = !negate;
			ctx->kind = sw && ew ? CTX_CLASS_ONLY : sw ? CTX_CLASS_FIRST : CTX_CLASS_LAST;
			return;
		}
	}
	{
		atom_t tmp[BMPM_CAP_CONTEXT_CPS];
		ctx->kind = CTX_REGEX;
		ctx->na = bm_parse_regex(R, Rn, tmp, BMPM_CAP_CONTEXT_CPS, &ctx->as, &ctx->ae);
		ctx->atoms = bm_minit_alloc((ctx->na ? (size_t) ctx->na : 1) * sizeof(atom_t));
		if (ctx->na) memcpy(ctx->atoms, tmp, (size_t) ctx->na * sizeof(atom_t));
	}
}

static zend_always_inline int bm_ctx_match(const ctx_t *ctx, const uint32_t *seg, int sn)
{
	switch (ctx->kind) {
		case CTX_ANY:         return 1;
		case CTX_EQ:          return bm_seqeq(seg, sn, ctx->s, ctx->sn);
		case CTX_PREFIX:      return bm_prefixeq(seg, sn, ctx->s, ctx->sn);
		case CTX_SUFFIX:      return bm_suffixeq(seg, sn, ctx->s, ctx->sn);
		case CTX_CLASS_ONLY:  return sn == 1 && bm_classmember(ctx->s, ctx->sn, seg[0]) == ctx->should;
		case CTX_CLASS_FIRST: return sn > 0 && bm_classmember(ctx->s, ctx->sn, seg[0]) == ctx->should;
		case CTX_CLASS_LAST:  return sn > 0 && bm_classmember(ctx->s, ctx->sn, seg[sn - 1]) == ctx->should;
		case CTX_REGEX:       return bm_atoms_find(ctx->as, ctx->ae, ctx->atoms, ctx->na, seg, sn);
	}
	return 0;
}

/* t != NULL iff tn > PHON_INL; otherwise text lives in inl[].
 * Never store a self-pointer: phon_t arrays move during realloc/memmove. */
#define PHON_INL 23
typedef struct {
	char     *t;
	size_t    tn;
	size_t    cap;
	langset_t langs;
	char      inl[PHON_INL + 1];
} phon_t;
#define PHON_T(p) ((p)->t ? (p)->t : (p)->inl)

typedef struct {
	phon_t *a;
	size_t  n;
	size_t  cap;
} pbuilder;

static void pb_init(pbuilder *pb)
{
	pb->a = NULL;
	pb->n = 0;
	pb->cap = 0;
}

static void pb_reserve(pbuilder *pb, size_t need)
{
	if (need > pb->cap) {
		size_t nc = pb->cap ? pb->cap * 2 : 8;
		if (nc < need) {
			nc = need;
		}
		if (nc > SIZE_MAX / sizeof(phon_t)) {
			php_error_docref(NULL, E_ERROR, "phonetic: BMPM phoneme set exceeds allocation limit");
		}
		pb->a = safe_erealloc(pb->a, nc, sizeof(phon_t), 0);
		pb->cap = nc;
	}
}

static size_t pb_next_text_cap(size_t cap, size_t need)
{
	size_t nc = cap > PHON_INL ? cap : PHON_INL + 1;
	while (nc < need) {
		if (nc > SIZE_MAX / 2) {
			return need;
		}
		nc *= 2;
	}
	return nc;
}

static void pb_free(pbuilder *pb)
{
	size_t i;
	for (i = 0; i < pb->n; i++) if (pb->a[i].t) efree(pb->a[i].t);
	if (pb->a) efree(pb->a);
	pb->a = NULL;
	pb->n = pb->cap = 0;
}

static void pb_seed(pbuilder *pb, langset_t langs)
{
	phon_t *p;
	pb_reserve(pb, 1);
	p = &pb->a[0];
	p->t = NULL;
	p->tn = 0;
	p->cap = PHON_INL;
	p->langs = langs;
	p->inl[0] = '\0';
	pb->n = 1;
}

static zend_never_inline void phon_append_heap(phon_t *p, const char *s, size_t sn)
{
	size_t tot = p->tn + sn;
	if (p->t) {
		if (tot > p->cap) {
			p->cap = pb_next_text_cap(p->cap, tot);
			p->t = erealloc(p->t, p->cap + 1);
		}
	} else {
		p->cap = pb_next_text_cap(PHON_INL, tot);
		p->t = emalloc(p->cap + 1);
		memcpy(p->t, p->inl, p->tn);
	}
	memcpy(p->t + p->tn, s, sn);
	p->t[tot] = '\0';
	p->tn = tot;
}

static zend_always_inline void phon_append(phon_t *p, const char *s, size_t sn)
{
	size_t tot = p->tn + sn;
	if (EXPECTED(tot <= PHON_INL)) {
		/* p is inline here (heap text already exceeds PHON_INL) */
		memcpy(p->inl + p->tn, s, sn);
		p->inl[tot] = '\0';
		p->tn = tot;
	} else {
		phon_append_heap(p, s, sn);
	}
}

static void pb_append_all(pbuilder *pb, const char *s, size_t sn)
{
	size_t i;
	for (i = 0; i < pb->n; i++) phon_append(&pb->a[i], s, sn);
}

/* A text shorter than ALT_HEAD is also in head[], zero-filled, so that it can
 * be appended with one fixed-size copy. */
#define ALT_HEAD 8
typedef struct {
	const char *t;
	int         tn;
	langset_t   langs;
	char        head[ALT_HEAD];
} alt_t;

static zend_always_inline void phon_append_alt(phon_t *p, const alt_t *alt)
{
	if (EXPECTED(alt->tn < ALT_HEAD && p->tn <= sizeof(p->inl) - ALT_HEAD)) {
		memcpy(p->inl + p->tn, alt->head, ALT_HEAD);
		p->tn += (size_t) alt->tn;
	} else {
		phon_append(p, alt->t, (size_t) alt->tn);
	}
}

/* Fill one alt from a phoneme segment, including an optional trailing
 * [lang+list] language restriction. */
static void bm_alt_from_seg(const char *seg, int l, int nt, alt_t *alt)
{
	int o = -1, j;

	for (j = 0; j < l; j++) {
		if (seg[j] == '[') {
			o = j;
			break;
		}
	}
	if (o >= 0 && l > 0 && seg[l - 1] == ']') {
		char lb[BMPM_CAP_LANG_BRACKET + 1];
		int cln = l - 1 - (o + 1);
		if (cln < 0) cln = 0;
		if (cln > BMPM_CAP_LANG_BRACKET) {
			zend_error_noreturn(E_CORE_ERROR,
				"phonetic: generated BMPM language bracket exceeds %d bytes",
				BMPM_CAP_LANG_BRACKET);
		}
		memcpy(lb, seg + o + 1, (size_t) cln);
		lb[cln] = '\0';
		alt->t = seg;
		alt->tn = o;
		alt->langs = bm_parse_lang_list(nt, lb);
	} else {
		alt->t = seg;
		alt->tn = l;
		alt->langs = LS_ANY;
	}
}

/* Match Java's trailing-empty split behavior, then add a silent alternative
 * when the body starts or ends with '|'. */
static int bm_parse_phoneme_expr(const char *raw, int nt, alt_t *alts, int cap)
{
	size_t len = strlen(raw);
	int na = 0;
	/* Array room includes the optional trailing silent alternative. */
	const int seg_cap = BMPM_CAP_PHONEME_ALTS + 1;

	if (len >= 2 && raw[0] == '(' && raw[len - 1] == ')') {
		const char *body = raw + 1;
		int blen = (int) len - 2;
		int has_bar = 0, i;
		for (i = 0; i < blen; i++) if (body[i] == '|') { has_bar = 1; break; }

		if (!has_bar) {
			bm_alt_from_seg(body, blen, nt, &alts[na++]);
		} else {
			/* split on '|', then drop trailing empty segments (Java) */
			struct { int s, l; } segs[BMPM_CAP_PHONEME_ALTS + 1];
			int ns = 0, start = 0;
			for (i = 0; i <= blen; i++) {
				if (i == blen || body[i] == '|') {
					if (ns >= seg_cap) {
						zend_error_noreturn(E_CORE_ERROR,
							"phonetic: generated BMPM phoneme alternatives exceed %d",
							BMPM_CAP_PHONEME_ALTS);
					}
					segs[ns].s = start;
					segs[ns].l = i - start;
					ns++;
					start = i + 1;
				}
			}
			while (ns > 0 && segs[ns - 1].l == 0) ns--;
			for (i = 0; i < ns; i++) {
				if (na >= cap) {
					zend_error_noreturn(E_CORE_ERROR,
						"phonetic: generated BMPM phoneme alternatives exceed %d",
						BMPM_CAP_PHONEME_ALTS);
				}
				bm_alt_from_seg(body + segs[i].s, segs[i].l, nt, &alts[na++]);
			}
		}

		if (body[0] == '|' || (blen > 0 && body[blen - 1] == '|')) {
			if (na >= cap) {
				zend_error_noreturn(E_CORE_ERROR,
					"phonetic: generated BMPM phoneme alternatives exceed %d",
					BMPM_CAP_PHONEME_ALTS);
			}
			alts[na].t = ""; alts[na].tn = 0; alts[na].langs = LS_ANY;
			na++;
		}
	} else {
		bm_alt_from_seg(raw, (int) len, nt, &alts[na++]);
	}
	return na;
}

/* Preserve PhonemeBuilder.apply's iteration order and mid-product cap. */
static zend_result pb_apply(pbuilder *pb, const alt_t *alts, int na, int max, bm_budget *bud)
{
	pbuilder out;
	size_t li, cap = (size_t) max;
	int ai;

	/* One unrestricted alternative over at most max phonemes keeps every
	 * phoneme and its languages, so extend the texts in place. */
	if (na == 1 && alts[0].langs == LS_ANY && pb->n <= cap) {
		for (li = 0; li < pb->n; li++) {
			if (pb->a[li].langs == LS_NONE) break;
		}
		if (li == pb->n) {
			for (li = 0; li < pb->n; li++) {
				if (bm_budget_charge_work(bud, pb->a[li].tn + (size_t) alts[0].tn) == FAILURE) {
					return FAILURE;
				}
				phon_append_alt(&pb->a[li], &alts[0]);
			}
			return SUCCESS;
		}
	}

	pb_init(&out);
	pb_reserve(&out, MIN(pb->n * (size_t) na, cap));
	for (li = 0; li < pb->n && out.n < cap; li++) {
		const phon_t *src = &pb->a[li];
		for (ai = 0; ai < na && out.n < cap; ai++) {
			langset_t ls = ls_restrict(src->langs, alts[ai].langs);
			phon_t *p;
			if (ls == LS_NONE) continue;
			if (bm_budget_charge_work(bud, src->tn + (size_t) alts[ai].tn) == FAILURE) {
				pb_free(&out);
				return FAILURE;
			}
			p = &out.a[out.n++];
			*p = *src;
			p->langs = ls;
			if (UNEXPECTED(src->t)) {
				p->cap = src->tn + (size_t) alts[ai].tn;
				p->t = emalloc(p->cap + 1);
				memcpy(p->t, src->t, src->tn);
			}
			phon_append_alt(p, &alts[ai]);
		}
	}
	pb_free(pb);
	*pb = out;
	return SUCCESS;
}

/* Per-rule pre-decoded pattern (code points + length), pointing into the
 * ruleset's flat arena. Built once at MINIT, read-only thereafter. */
typedef struct {
	const uint32_t *pat;
	int             plen;
	ctx_t           lctx;    /* lcontext + '$' (side 0), compiled at MINIT */
	ctx_t           rctx;    /* '^' + rcontext (side 1) */
	alt_t          *alts;    /* pre-parsed phoneme alternatives (4th column) */
	int             nalts;
} rule_decoded;

/* Pure-ASCII flat rule representation for final rulesets. Phoneme text is
 * ASCII (generated from ASCII rule outputs), so rulesets whose patterns and
 * non-regex contexts are all ASCII can match bytes directly without widening
 * each phoneme to uint32_t or chasing through decoded[r]. */
static zend_always_inline int bm_seqeq8(const uint8_t *a, int an, const uint8_t *b, int bn)
{
	return an == bn && (an == 0 || memcmp(a, b, (size_t) an) == 0);
}

static zend_always_inline int bm_prefixeq8(const uint8_t *seg, int sn, const uint8_t *p, int pn)
{
	return pn <= sn && (pn == 0 || memcmp(seg, p, (size_t) pn) == 0);
}

static zend_always_inline int bm_suffixeq8(const uint8_t *seg, int sn, const uint8_t *p, int pn)
{
	return pn <= sn && (pn == 0 || memcmp(seg + sn - pn, p, (size_t) pn) == 0);
}

/* Byte-level equivalent of bm_atoms_find() for ASCII-path segments: same
 * anchors, same atom order, no widening copy of the segment. A byte equals a
 * code point only when both have the same value, so comparing the byte with
 * the uint32_t literal or class member keeps bm_atoms_find()'s result. */
static zend_always_inline int bm_atom_match8(const atom_t *a, uint32_t c)
{
	if (a->is_class) {
		int m = bm_classmember(a->cls, a->cn, c);
		return a->negate ? !m : m;
	}
	return c == a->lit;
}

static zend_always_inline int bm_atoms_match_at8(const uint8_t *seg, int sn, const atom_t *atoms, int na, int p)
{
	int k;
	for (k = 0; k < na; k++) {
		if (p + k >= sn) return 0;
		if (!bm_atom_match8(&atoms[k], seg[p + k])) return 0;
	}
	return 1;
}

static int bm_atoms_find8(int as, int ae, const atom_t *atoms, int na, const uint8_t *seg, int sn)
{
	if (as && ae) {
		if (sn != na) return 0;
		return bm_atoms_match_at8(seg, sn, atoms, na, 0);
	}
	if (as) {
		if (sn < na) return 0;
		return bm_atoms_match_at8(seg, sn, atoms, na, 0);
	}
	if (ae) {
		if (sn < na) return 0;
		return bm_atoms_match_at8(seg, sn, atoms, na, sn - na);
	}
	{
		int p;
		if (na == 0) return 1;
		for (p = 0; p + na <= sn; p++) {
			if (bm_atoms_match_at8(seg, sn, atoms, na, p)) return 1;
		}
		return 0;
	}
}

typedef struct {
	uint8_t  kind;
	uint8_t  sn;
	uint8_t  should;
	union {
		const uint8_t *s;
		struct { uint64_t lo, hi; } cls;
		const ctx_t   *full;
	} u;
} actx_t;

static zend_always_inline int bm_actx_cls_match(const actx_t *c, uint8_t ch)
{
	int m;
	if (ch < 64) {
		m = (int) ((c->u.cls.lo >> ch) & 1u);
	} else if (ch < 128) {
		m = (int) ((c->u.cls.hi >> (ch - 64)) & 1u);
	} else {
		m = 0;
	}
	return m == c->should;
}

static zend_always_inline int bm_actx_match(const actx_t *c, const uint8_t *seg, int sn)
{
	switch (c->kind) {
		case CTX_ANY:         return 1;
		case CTX_EQ:          return bm_seqeq8(seg, sn, c->u.s, c->sn);
		case CTX_PREFIX:      return bm_prefixeq8(seg, sn, c->u.s, c->sn);
		case CTX_SUFFIX:      return bm_suffixeq8(seg, sn, c->u.s, c->sn);
		case CTX_CLASS_ONLY:  return sn == 1 && bm_actx_cls_match(c, seg[0]);
		case CTX_CLASS_FIRST: return sn > 0 && bm_actx_cls_match(c, seg[0]);
		case CTX_CLASS_LAST:  return sn > 0 && bm_actx_cls_match(c, seg[sn - 1]);
		case CTX_REGEX:
			return bm_atoms_find8(c->u.full->as, c->u.full->ae, c->u.full->atoms, c->u.full->na, seg, sn);
	}
	return 0;
}

typedef struct {
	uint8_t        plen;
	uint8_t        c1;
	uint8_t        skip_c1;
	uint8_t        nalts;
	const uint8_t *pat;
	actx_t         rctx;
	actx_t         lctx;
	alt_t         *alts;
} arule_t;

/* Set of byte values. */
typedef struct {
	uint64_t bits[4];
} byteset_t;

static zend_always_inline int byteset_has(const byteset_t *set, uint8_t b)
{
	return (int) ((set->bits[b >> 6] >> (b & 63)) & 1u);
}

static void byteset_add(byteset_t *set, uint8_t b)
{
	set->bits[b >> 6] |= (uint64_t) 1 << (b & 63);
}

/* Add the bytes that can follow the first byte of a match of this rule, 0 for
 * the end of the text, since phonemes hold no NUL. The set may hold bytes the
 * rule then rejects, but never lacks one that it accepts. */
static void bm_arule_add_next(byteset_t *set, const arule_t *ar)
{
	const actx_t *c = &ar->rctx;

	if (ar->plen > 1) {
		byteset_add(set, ar->c1);
	} else if (c->kind == CTX_EQ) {
		byteset_add(set, c->sn ? c->u.s[0] : 0);
	} else if (c->kind == CTX_PREFIX && c->sn > 0) {
		byteset_add(set, c->u.s[0]);
	} else if (c->kind == CTX_CLASS_ONLY || c->kind == CTX_CLASS_FIRST) {
		/* Members, or with should == 0 every other byte but the end. */
		uint64_t flip = c->should ? 0 : ~(uint64_t) 0;
		set->bits[0] |= (c->u.cls.lo ^ flip) & ~(uint64_t) 1;
		set->bits[1] |= c->u.cls.hi ^ flip;
		set->bits[2] |= flip;
		set->bits[3] |= flip;
	} else if (c->kind == CTX_REGEX && c->u.full->as && c->u.full->na > 0) {
		int b;
		for (b = 1; b < 256; b++) {
			if (bm_atom_match8(&c->u.full->atoms[0], (uint32_t) b)) byteset_add(set, (uint8_t) b);
		}
	} else {
		memset(set, 0xff, sizeof(*set));
	}
}

/* One bucket entry: the rule, its pattern length and second code point
 * (0 for one-code-point patterns), so a length or second-code-point reject
 * skips the decoded rule. */
typedef struct {
	int      r;
	int      plen;
	uint32_t c1;
} bk_rule;

/* Bucket by first code point, preserving original rule order for first-match
 * semantics. bk_off/bk_cnt index slices of order[]; bk_cp is sorted. */
typedef struct {
	rule_decoded *decoded;   /* [count], parallel to rs->rules */
	uint32_t     *arena;     /* flat decoded-pattern storage */
	bk_rule      *order;     /* [count], rules grouped by bucket */
	uint32_t     *bk_cp;     /* [nbk], sorted distinct first code points */
	int          *bk_off;    /* [nbk] */
	int          *bk_cnt;    /* [nbk] */
	int           nbk;
	size_t        count;
	int           ascii_bk[128];   /* bucket for ASCII code points, -1 if none */
	arule_t      *aorder;          /* flat ASCII rules in bucket order for final rulesets, or NULL */
	int           abk_off[128];
	int           abk_cnt[128];
	byteset_t    *anext;           /* [nbk] bytes that can follow a match's first byte, with aorder */
} ruleset_index;

static ruleset_index *g_rs_index;   /* [bmpm_rulesets_count] */

/* Ruleset index by [name type][rule type][slot], filled at MINIT with
 * bm_find_ruleset_idx so lookups during encode skip the strcmp scan. */
#define BM_RS_SLOT_ANY    0
#define BM_RS_SLOT_COMMON 1
#define BM_RS_SLOT_LANG0  2
static int g_rs_lookup[BMPM_NAME_TYPES][BMPM_RULE_TYPES][BM_RS_SLOT_LANG0 + BMPM_CAP_LANGUAGES];

static int bm_find_ruleset_idx(int nt, int rt, const char *lang)
{
	size_t i;
	for (i = 0; i < bmpm_rulesets_count; i++) {
		const bmpm_ruleset *r = &bmpm_rulesets[i];
		if (r->name_type == nt && r->rule_type == rt && strcmp(r->language, lang) == 0) {
			return (int) i;
		}
	}
	return -1;
}

/* Locate the bucket for code point c; returns its [off,cnt) slice into order[]. */
static int rs_dispatch(const ruleset_index *ix, uint32_t c, int *off, int *cnt)
{
	int lo = 0, hi = ix->nbk - 1;
	if (c < 128) {
		int k = ix->ascii_bk[c];
		if (k < 0) return 0;
		*off = ix->bk_off[k]; *cnt = ix->bk_cnt[k];
		return 1;
	}
	while (lo <= hi) {
		int mid = (lo + hi) >> 1;
		uint32_t v = ix->bk_cp[mid];
		if (v == c) { *off = ix->bk_off[mid]; *cnt = ix->bk_cnt[mid]; return 1; }
		if (v < c) lo = mid + 1;
		else hi = mid - 1;
	}
	return 0;
}

/* Walk the transliteration rules once across cp[0..n), mutating the builder.
 * Unmatched positions are dropped (no literal append), matching the main pass
 * in PhoneticEngine.encode. */
static zend_result bm_run_main(pbuilder *pb, const bmpm_ruleset *rs, const ruleset_index *ix,
                     const uint32_t *cp, int n, int max, bm_budget *bud)
{
	int i = 0;
	if (rs == NULL || rs->rules == NULL) return SUCCESS;
	while (i < n) {
		int adv = 1, off = 0, cnt = 0;
		if (rs_dispatch(ix, cp[i], &off, &cnt)) {
			int t;
			for (t = 0; t < cnt; t++) {
				const bk_rule *e = &ix->order[off + t];
				int r = e->r;
				int plen = e->plen;
				/* The bucket fixed pat[0] == cp[i]; check the rest. */
				if (plen > n - i) continue;
				if (plen > 1 && (cp[i + 1] != e->c1
						|| !bm_seqeq(cp + i + 2, plen - 2, ix->decoded[r].pat + 2, plen - 2))) continue;
				if (!bm_ctx_match(&ix->decoded[r].rctx, cp + i + plen, n - i - plen)) continue;
				if (!bm_ctx_match(&ix->decoded[r].lctx, cp, i)) continue;
				if (pb_apply(pb, ix->decoded[r].alts, ix->decoded[r].nalts, max, bud) == FAILURE) {
					return FAILURE;
				}
				adv = plen;
				break;
			}
		}
		i += adv;
	}
	return SUCCESS;
}

/* Phoneme comparator from Rule.Phoneme.COMPARATOR: char-by-char, shorter wins
 * ties when it is a prefix of the longer. Phoneme text is ASCII. */
static int bm_phon_cmp(const char *a, size_t an, const char *b, size_t bn)
{
	size_t i;
	for (i = 0; i < an; i++) {
		if (i >= bn) return 1;
		int c = (int) (unsigned char) a[i] - (int) (unsigned char) b[i];
		if (c != 0) return c;
	}
	if (an < bn) return -1;
	return 0;
}

static int bm_phon_qcmp(const void *va, const void *vb)
{
	const phon_t *a = (const phon_t *) va;
	const phon_t *b = (const phon_t *) vb;
	return bm_phon_cmp(PHON_T(a), a->tn, PHON_T(b), b->tn);
}

/* Transcribe one ASCII phoneme through a final ruleset into sub.
 * Uses the flat byte-level table when available (all bundled final rulesets
 * qualify), otherwise falls back to the general code-point matcher.
 * Unmatched bytes copy through unchanged; append each run at once. */
static zend_result bm_final_transcribe(pbuilder *sub, const ruleset_index *ix,
                                       const uint8_t *pt, int tn, int max, bm_budget *bud)
{
	int lit = -1, i = 0;

	if (EXPECTED(ix->aorder != NULL)) {
		while (i < tn) {
			int adv = 1, found = 0;
			unsigned char ch = pt[i];
			int cnt = ch < 128 ? ix->abk_cnt[ch] : 0;
			if (cnt > 0 && byteset_has(&ix->anext[ix->ascii_bk[ch]], pt[i + 1])) {
				const arule_t *base = ix->aorder + ix->abk_off[ch];
				int rem = tn - i;
				int t;
				for (t = 0; t < cnt; t++) {
					const arule_t *ar = &base[t];
					int plen = ar->plen;
					if (plen > rem) {
						/* All remaining rules in this c1 run require at least 2 bytes. */
						if (rem < 2 && plen > 1) {
							t = ar->skip_c1 - 1;
						}
						continue;
					}
					if (plen > 1) {
						if (pt[i + 1] != ar->c1) {
							t = ar->skip_c1 - 1;
							continue;
						}
						if (plen > 2 && memcmp(pt + i + 2, ar->pat + 2, (size_t) (plen - 2)) != 0) {
							continue;
						}
					}
					if (!bm_actx_match(&ar->rctx, pt + i + plen, rem - plen)) continue;
					if (!bm_actx_match(&ar->lctx, pt, i)) continue;
					if (lit >= 0) {
						pb_append_all(sub, (const char *) pt + lit, (size_t) (i - lit));
						lit = -1;
					}
					if (pb_apply(sub, ar->alts, ar->nalts, max, bud) == FAILURE) {
						return FAILURE;
					}
					found = 1;
					adv = plen;
					break;
				}
			}
			if (!found && lit < 0) lit = i;
			i += adv;
		}
		if (lit >= 0) {
			pb_append_all(sub, (const char *) pt + lit, (size_t) (tn - lit));
		}
		return SUCCESS;
	}

	{
		uint32_t stk[512];
		uint32_t *tcp = tn <= 512 ? stk : safe_emalloc((size_t) tn, sizeof(uint32_t), 0);
		for (i = 0; i < tn; i++) tcp[i] = pt[i];
		lit = -1;
		i = 0;
		while (i < tn) {
			int adv = 1, found = 0, off = 0, cnt = 0;
			if (rs_dispatch(ix, tcp[i], &off, &cnt)) {
				int t;
				for (t = 0; t < cnt; t++) {
					const bk_rule *e = &ix->order[off + t];
					int r = e->r;
					int plen = e->plen;
					if (plen > tn - i) continue;
					if (plen > 1 && (tcp[i + 1] != e->c1
							|| !bm_seqeq(tcp + i + 2, plen - 2, ix->decoded[r].pat + 2, plen - 2))) continue;
					if (!bm_ctx_match(&ix->decoded[r].rctx, tcp + i + plen, tn - i - plen)) continue;
					if (!bm_ctx_match(&ix->decoded[r].lctx, tcp, i)) continue;
					if (lit >= 0) {
						pb_append_all(sub, (const char *) pt + lit, (size_t) (i - lit));
						lit = -1;
					}
					if (pb_apply(sub, ix->decoded[r].alts, ix->decoded[r].nalts, max, bud) == FAILURE) {
						if (tcp != stk) efree(tcp);
						return FAILURE;
					}
					found = 1;
					adv = plen;
					break;
				}
			}
			if (!found && lit < 0) lit = i;
			i += adv;
		}
		if (lit >= 0) {
			pb_append_all(sub, (const char *) pt + lit, (size_t) (tn - lit));
		}
		if (tcp != stk) efree(tcp);
		return SUCCESS;
	}
}

/* Apply a final ruleset (common, then language-specific). Re-transcribes each
 * phoneme's text, then collapses duplicates by text while unioning language
 * sets, leaving the result ordered by the phoneme comparator. */
static zend_result bm_apply_final(pbuilder *pb, const bmpm_ruleset *rs, const ruleset_index *ix,
                        int max, bm_budget *bud)
{
	pbuilder result;
	pbuilder sub;   /* per-phoneme builder; its array is reused across phonemes */
	size_t pi;

	if (rs == NULL || rs->rules == NULL || rs->count == 0) {
		return SUCCESS; /* finalRules.isEmpty() -> unchanged */
	}

	pb_init(&result);
	pb_init(&sub);
	/* Hash long or numerous phonemes; linear scans avoid per-text allocations
	 * for small sets. Both paths union languages and sort once below. */
	{
		HashTable seen;
		size_t widest = 0;
		int hashed;

		for (pi = 0; pi < pb->n; pi++) {
			if (pb->a[pi].tn > widest) {
				widest = pb->a[pi].tn;
			}
		}
		hashed = pb->n * widest > BM_FINAL_HASH_MIN_WORK;
		if (hashed) {
			zend_hash_init(&seen, 32, NULL, NULL, 0);
		}

		for (pi = 0; pi < pb->n; pi++) {
			phon_t *P = &pb->a[pi];
			size_t si;

			/* The previous phoneme's texts were moved to result or freed. */
			sub.n = 0;
			pb_seed(&sub, P->langs);

			if (bm_final_transcribe(&sub, ix, (const uint8_t *) PHON_T(P), (int) P->tn, max, bud) == FAILURE) {
				pb_free(&sub);
				if (hashed) zend_hash_destroy(&seen);
				pb_free(&result);
				return FAILURE;
			}

			for (si = 0; si < sub.n; si++) {
				phon_t *np = &sub.a[si];
				phon_t *hit = NULL;

				if (hashed) {
					zval *existing = zend_hash_str_find(&seen, PHON_T(np), np->tn);
					if (existing) {
						hit = &result.a[Z_LVAL_P(existing)];
					}
				} else {
					size_t k;
					for (k = 0; k < result.n; k++) {
						if (result.a[k].tn == np->tn
								&& memcmp(PHON_T(&result.a[k]), PHON_T(np), np->tn) == 0) {
							hit = &result.a[k];
							break;
						}
					}
				}

				if (hit) {
					hit->langs = ls_merge(hit->langs, np->langs);
					if (np->t) {
						efree(np->t);
						np->t = NULL;
					}
				} else {
					size_t idx = result.n;
					/* Charge new distinct phonemes before allocation; all recursive leaves share bud. */
					bud->phonemes++;
					bud->bytes += np->tn;
					if (bud->phonemes > BMPM_MAX_ENCODE_PHONEMES
							|| bud->bytes > BMPM_MAX_ENCODE_BYTES) {
						zend_value_error("phonetic: BMPM encode exceeds phoneme-set budget");
						pb_free(&sub);
						if (hashed) zend_hash_destroy(&seen);
						pb_free(&result);
						return FAILURE;
					}
					pb_reserve(&result, result.n + 1);
					/* Transfer ownership so pb_free(&sub) cannot free the moved text. */
					result.a[idx] = *np;
					np->t = NULL;
					result.n++;
					if (hashed) {
						zval zidx;
						ZVAL_LONG(&zidx, (zend_long) idx);
						zend_hash_str_update(&seen, PHON_T(&result.a[idx]), result.a[idx].tn, &zidx);
					}
				}
			}
		}
		sub.n = 0;
		pb_free(&sub);

		if (hashed) {
			zend_hash_destroy(&seen);
		}
	}

	if (result.n > BM_FINAL_INSERTION_SORT_MAX) {
		qsort(result.a, result.n, sizeof(phon_t), bm_phon_qcmp);
	} else {
		/* Texts are distinct after the merge, so the order is total and any
		 * sort yields the same sequence; insertion sort avoids qsort's setup. */
		size_t k;
		for (k = 1; k < result.n; k++) {
			phon_t key = result.a[k];
			size_t j = k;
			while (j > 0 && bm_phon_qcmp(&result.a[j - 1], &key) > 0) {
				result.a[j] = result.a[j - 1];
				j--;
			}
			result.a[j] = key;
		}
	}

	pb_free(pb);
	*pb = result;
	return SUCCESS;
}

static zend_string *pb_makestring(const pbuilder *pb, bm_budget *bud)
{
	size_t i;
	size_t len = pb->n ? pb->n - 1 : 0;
	zend_string *out;
	char *d;
	for (i = 0; i < pb->n; i++) {
		len += pb->a[i].tn;
	}
	if (bm_budget_charge_output(bud, len) == FAILURE) {
		return NULL;
	}
	if (len == 0) {
		return ZSTR_EMPTY_ALLOC();
	}
	out = zend_string_alloc(len, 0);
	d = ZSTR_VAL(out);
	for (i = 0; i < pb->n; i++) {
		if (i) *d++ = '|';
		memcpy(d, PHON_T(&pb->a[i]), pb->a[i].tn);
		d += pb->a[i].tn;
	}
	*d = '\0';
	return out;
}

/* Join a prefix split's two encodes as "(rest)-(combined)" and release both. */
static zend_string *bm_pair_string(zend_string *renc, zend_string *cenc, bm_budget *bud)
{
	zend_string *out = NULL;

	/* Leaves are charged once; recursive pairs add only their punctuation. */
	if (bm_budget_charge_output(bud, 5) == SUCCESS) {
		char *d;
		out = zend_string_alloc(ZSTR_LEN(renc) + ZSTR_LEN(cenc) + 5, 0);
		d = ZSTR_VAL(out);
		*d++ = '(';
		memcpy(d, ZSTR_VAL(renc), ZSTR_LEN(renc));
		d += ZSTR_LEN(renc);
		memcpy(d, ")-(", 3);
		d += 3;
		memcpy(d, ZSTR_VAL(cenc), ZSTR_LEN(cenc));
		d += ZSTR_LEN(cenc);
		*d++ = ')';
		*d = '\0';
	}
	zend_string_release(renc);
	zend_string_release(cenc);
	return out;
}

/* One language-guessing rule, decoded and regex-parsed once at MINIT. The
 * atoms' class pointers index into R, and the accept mask is pre-resolved
 * against the name type's language list. Read-only after MINIT. */
typedef struct {
	uint32_t *R;
	int       as, ae;
	atom_t   *atoms;
	int       na;
	int       anchor;    /* index of the literal atom that picks the rule's bucket */
	langset_t keep;      /* languages left possible by a match */
	uint64_t  req[4];    /* bm_cp_bit set of literal atoms the rule needs present to match */
} lang_parsed;

/* One bucket per bm_cp_bit() of the anchor literal. */
#define BM_GUESS_BUCKETS 256

typedef struct {
	lang_parsed *rules;                     /* grouped by bucket */
	size_t       count;
	uint32_t     off[BM_GUESS_BUCKETS + 1]; /* bucket b is rules[off[b]..off[b + 1]) */
} langset_index;

static langset_index *g_lang_index;   /* [bmpm_lang_sets_count] */

static int bm_find_lang_slot(int nt)
{
	size_t i;
	for (i = 0; i < bmpm_lang_sets_count; i++) {
		if (bmpm_lang_sets[i].name_type == nt) return (int) i;
	}
	return 0;
}

/* Presence-set bit for a code point: exact for ASCII, hashed into the upper
 * 128 bits otherwise, so a clear bit proves the code point is absent. */
static zend_always_inline unsigned bm_cp_bit(uint32_t c)
{
	return c < 128 ? c : 128 + ((c * 0x9E3779B1u) >> 25);
}

/* Requires already-lowercased code points. */
static langset_t bm_guess_languages(int nt, const uint32_t *cp, int n, bm_budget *bud)
{
	int i;
	const langset_index *li = &g_lang_index[bm_find_lang_slot(nt)];
	langset_t mask = ls_full(nt);
	uint64_t present[4] = { 0, 0, 0, 0 };   /* code points the input contains (see bm_cp_bit) */
	uint64_t live[4];                       /* buckets that still hold a usable rule */
	uint32_t r;

	if (bm_budget_charge_guess(bud, (size_t) n * li->count) == FAILURE) {
		return LS_NONE;
	}

	for (i = 0; i < n; i++) {
		unsigned bit = bm_cp_bit(cp[i]);
		present[bit >> 6] |= (uint64_t) 1 << (bit & 63);
	}

	/* A match puts the anchor literal on some input position, which fixes where
	 * the pattern starts. A match only narrows the mask, so rule order does not
	 * matter, and once no rule of a bucket can still match and narrow the mask,
	 * later positions skip the bucket. */
	memcpy(live, present, sizeof live);
	for (i = 0; i < n; i++) {
		unsigned b = bm_cp_bit(cp[i]);
		uint64_t bit = (uint64_t) 1 << (b & 63);
		if (!(live[b >> 6] & bit)) {
			continue;
		}
		live[b >> 6] &= ~bit;
		for (r = li->off[b]; r < li->off[b + 1]; r++) {
			const lang_parsed *lp = &li->rules[r];
			int p = i - lp->anchor;
			if ((mask & ~lp->keep) == 0
					|| (lp->req[0] & ~present[0]) | (lp->req[1] & ~present[1])
					| (lp->req[2] & ~present[2]) | (lp->req[3] & ~present[3])) {
				continue;
			}
			if (p >= 0 && (!lp->as || p == 0) && (!lp->ae || p + lp->na == n)
					&& bm_atoms_match_at(cp, n, lp->atoms, lp->na, p)) {
				mask &= lp->keep;
			} else {
				live[b >> 6] |= bit;
			}
		}
	}
	return mask == 0 ? LS_ANY : mask;
}

/* GENERIC prefixes in the HashSet iteration order observed from the reference
 * (OpenJDK); the prefix-recursion loop returns on the first startsWith match,
 * so order is observable for nested prefixes such as "de la". */
static const char *const gen_prefix_order[] = {
	"de", "van", "di", "dos", "del", "do", "dal", "della",
	"du", "des", "von", "dela", "de la", "da"
};
static const int gen_prefix_count = 14;

static const char *const ash_prefixes[] = { "bar", "ben", "da", "de", "van", "von" };
static const int ash_prefix_count = 6;

static const char *const sep_prefixes[] = {
	"al", "el", "da", "dal", "de", "del", "dela", "de la",
	"della", "des", "di", "do", "dos", "du", "van", "von"
};
static const int sep_prefix_count = 16;

static int bm_cp_eq_ascii(const uint32_t *w, int wl, const char *s)
{
	int i;
	if ((int) strlen(s) != wl) return 0;
	for (i = 0; i < wl; i++) if (w[i] != (uint32_t) (unsigned char) s[i]) return 0;
	return 1;
}

static int bm_is_prefix_word(int nt, const uint32_t *w, int wl)
{
	const char *const *list;
	int count, i;
	if (nt == BMPM_ASH) { list = ash_prefixes; count = ash_prefix_count; }
	else if (nt == BMPM_SEP) { list = sep_prefixes; count = sep_prefix_count; }
	else { list = gen_prefix_order; count = gen_prefix_count; }
	for (i = 0; i < count; i++) {
		if (bm_cp_eq_ascii(w, wl, list[i])) return 1;
	}
	return 0;
}

static int bm_is_ws(uint32_t c)
{
	return c == 0x20 || c == 0x09 || c == 0x0A || c == 0x0B || c == 0x0C || c == 0x0D;
}

/* Prefix recursion preserves a forced language (LS_NONE means guess).
 * This deliberately differs from Commons Codec, which re-guesses split variants. */
static zend_string *bm_encode_sub(int nt, int rt, langset_t forced, const uint32_t *cp, int n, int depth, bm_budget *bud);

static zend_string *bm_encode_core(int nt, int rt, langset_t ls, langset_t forced,
                         const uint32_t *cp, int n, int depth, bm_budget *bud)
{
	const char *single;
	int slot = BM_RS_SLOT_ANY;
	const bmpm_ruleset *rules_main, *final1, *final2;
	const ruleset_index *ix_main, *ix_f1, *ix_f2;
	int i_main, i_f1, i_f2;
	int tn;                  /* trimmed length */
	const uint32_t *tcp;     /* trimmed code points */

	if (ls_singleton_lang(nt, ls, &single)) {
		slot = BM_RS_SLOT_LANG0 + ls_ctz(ls);
	}

	i_main = g_rs_lookup[nt][BMPM_RULES][slot];
	i_f1 = g_rs_lookup[nt][rt][BM_RS_SLOT_COMMON];
	i_f2 = g_rs_lookup[nt][rt][slot];
	rules_main = i_main < 0 ? NULL : &bmpm_rulesets[i_main];
	final1 = i_f1 < 0 ? NULL : &bmpm_rulesets[i_f1];
	final2 = i_f2 < 0 ? NULL : &bmpm_rulesets[i_f2];
	ix_main = i_main < 0 ? NULL : &g_rs_index[i_main];
	ix_f1 = i_f1 < 0 ? NULL : &g_rs_index[i_f1];
	ix_f2 = i_f2 < 0 ? NULL : &g_rs_index[i_f2];

	/* trim: the reference's String.trim() strips every code point <= U+0020
	 * (controls included), not just the \s whitespace used for word splits */
	{
		int a = 0, b = n;
		while (a < b && cp[a] <= 0x20) a++;
		while (b > a && cp[b - 1] <= 0x20) b--;
		tcp = cp + a;
		tn = b - a;
	}

	if (nt == BMPM_GEN && depth < BMPM_MAX_PREFIX_DEPTH) {
		if (tn >= 2 && tcp[0] == 'd' && tcp[1] == 0x27) {
			uint32_t *cbuf = safe_emalloc(tn, sizeof(uint32_t), 0);
			zend_string *renc, *cenc;
			cbuf[0] = 'd';
			memcpy(cbuf + 1, tcp + 2, (size_t) (tn - 2) * sizeof(uint32_t));
			renc = bm_encode_sub(nt, rt, forced, tcp + 2, tn - 2, depth + 1, bud);
			if (renc == NULL) {
				efree(cbuf);
				return NULL;
			}
			cenc = bm_encode_sub(nt, rt, forced, cbuf, tn - 1, depth + 1, bud);
			efree(cbuf);
			if (cenc == NULL) {
				zend_string_release(renc);
				return NULL;
			}
			return bm_pair_string(renc, cenc, bud);
		}
		{
			int pi;
			for (pi = 0; pi < gen_prefix_count; pi++) {
				const char *l = gen_prefix_order[pi];
				int ll = (int) strlen(l);
				int k;
				int remn;
				uint32_t *cbuf;
				zend_string *renc, *cenc;

				if (tn < ll + 1 || !bm_cp_eq_ascii(tcp, ll, l) || tcp[ll] != ' ') {
					continue;
				}
				remn = tn - (ll + 1);
				cbuf = safe_emalloc((size_t) (ll + remn), sizeof(uint32_t), 0);
				for (k = 0; k < ll; k++) {
					cbuf[k] = (uint32_t) (unsigned char) l[k];
				}
				memcpy(cbuf + ll, tcp + ll + 1, (size_t) remn * sizeof(uint32_t));
				renc = bm_encode_sub(nt, rt, forced, tcp + ll + 1, remn, depth + 1, bud);
				if (renc == NULL) {
					efree(cbuf);
					return NULL;
				}
				cenc = bm_encode_sub(nt, rt, forced, cbuf, ll + remn, depth + 1, bud);
				efree(cbuf);
				if (cenc == NULL) {
					zend_string_release(renc);
					return NULL;
				}
				return bm_pair_string(renc, cenc, bud);
			}
		}
	}

	/* Filter and join words as they are scanned. The joined text cannot be
	 * longer than tcp: filtering only removes text and each separator replaces
	 * at least one input whitespace code point. */
	{
		uint32_t *jn = safe_emalloc((size_t) tn + 1, sizeof(uint32_t), 0);
		int jl = 0, nw = 0, a = 0;
		pbuilder pb;
		zend_string *out = NULL;

		while (a < tn) {
			int b = a;
			while (b < tn && !bm_is_ws(tcp[b])) b++;
			if (b > a) {
				const uint32_t *wp = tcp + a;
				int wl = b - a;
				if (nt == BMPM_SEP) {
					int j, last = -1;
					for (j = 0; j < wl; j++) if (wp[j] == 0x27) last = j;
					wp += last + 1;
					wl -= last + 1;
				}
				if (nt == BMPM_GEN || !bm_is_prefix_word(nt, wp, wl)) {
					/* A Sephardic word ending in an apostrophe contributes an
					 * empty segment, which still needs its joining separator. */
					if (nw++) jn[jl++] = ' ';
					memcpy(jn + jl, wp, (size_t) wl * sizeof(uint32_t));
					jl += wl;
				}
			}
			a = b;
			while (a < tn && bm_is_ws(tcp[a])) a++;
		}

		pb_init(&pb);
		pb_seed(&pb, ls);
		if (bm_run_main(&pb, rules_main, ix_main, jn, jl, BMPM_MAX_PHONEMES, bud) == SUCCESS
				&& bm_apply_final(&pb, final1, ix_f1, BMPM_MAX_PHONEMES, bud) == SUCCESS
				&& bm_apply_final(&pb, final2, ix_f2, BMPM_MAX_PHONEMES, bud) == SUCCESS) {
			out = pb_makestring(&pb, bud);
		}
		pb_free(&pb);
		efree(jn);
		return out;
	}
}

/* Re-guess each unforced split variant: its language may differ from the whole. */
static zend_string *bm_encode_sub(int nt, int rt, langset_t forced, const uint32_t *cp, int n, int depth, bm_budget *bud)
{
	langset_t ls = forced != LS_NONE ? forced : bm_guess_languages(nt, cp, n, bud);
	if (ls == LS_NONE) {
		return NULL;
	}
	return bm_encode_core(nt, rt, ls, forced, cp, n, depth, bud);
}

/* Expand dotted capital I to i + combining dot before language guessing and
 * rule contexts, matching Java string lowercase. Guess before trimming or
 * mapping hyphens, matching Lang.guessLanguages. */
static zend_string *bm_encode_string(int nt, int rt, langset_t forced, const char *input, size_t len, bm_budget *bud)
{
	int n, i, extra = 0, end;
	uint32_t *cp = ph_u8_decode(input, len, &n);
	langset_t ls;
	zend_string *out;

	bud->output_limit = len * BMPM_MAX_OUTPUT_RATIO;
	for (i = 0; i < n; i++) if (cp[i] == 0x0130) extra++;
	end = n + extra;
	/* ph_u8_decode reserves len + 1 slots. Each two-byte U+0130 needs two
	 * slots after expansion; writing backwards preserves unread code points. */
	for (i = n - 1; i >= 0; i--) {
		uint32_t c = cp[i];
		if (c == 0x0130) cp[--end] = 0x0307;
		cp[--end] = bm_lc_cp(c);
	}
	n += extra;
	ls = forced != LS_NONE ? forced : bm_guess_languages(nt, cp, n, bud);
	if (ls == LS_NONE) {
		efree(cp);
		return NULL;
	}
	for (i = 0; i < n; i++) if (cp[i] == '-') cp[i] = ' ';
	out = bm_encode_core(nt, rt, ls, forced, cp, n, 0, bud);
	efree(cp);
	return out;
}

static int bm_validate_name_type(zend_long name_type, uint32_t arg_num)
{
	if (name_type != BMPM_GEN && name_type != BMPM_ASH && name_type != BMPM_SEP) {
		zend_argument_value_error(arg_num, "must be one of BMPM_GENERIC, BMPM_ASHKENAZI, or BMPM_SEPHARDIC");
		return FAILURE;
	}
	return SUCCESS;
}

static int bm_validate_accuracy(zend_long accuracy, uint32_t arg_num)
{
	if (accuracy != PH_BMPM_APPROX && accuracy != PH_BMPM_EXACT) {
		zend_argument_value_error(arg_num, "must be either BMPM_APPROX or BMPM_EXACT");
		return FAILURE;
	}
	return SUCCESS;
}

/* Map the validated public $accuracy value to the internal rule_type used to
 * key the generated rulesets. Callers must have passed bm_validate_accuracy. */
static zend_always_inline int bm_accuracy_rule_type(zend_long accuracy)
{
	return accuracy == PH_BMPM_EXACT ? BMPM_RT_EXACT : BMPM_RT_APPROX;
}

static int bm_validate_input_len(zend_string *input, uint32_t arg_num)
{
	if (ZSTR_LEN(input) > BMPM_MAX_INPUT) {
		zend_argument_value_error(arg_num, "must not exceed %d bytes", BMPM_MAX_INPUT);
		return FAILURE;
	}
	return SUCCESS;
}

static int bm_forced_language(int nt, zend_string *language, uint32_t arg_num, langset_t *forced)
{
	*forced = LS_NONE;
	if (language != NULL && ZSTR_LEN(language) > 0) {
		int idx;
		/* "any" selects a ruleset, not a language: forcing bit 0 drops tagged
		 * alternatives. Empty input requests auto-detection. */
		if (ZSTR_LEN(language) == 3
				&& memcmp(ZSTR_VAL(language), "any", 3) == 0) {
			zend_argument_value_error(arg_num,
				"\"any\" is not a forced language; pass an empty string for auto-detect");
			return FAILURE;
		}
		idx = bm_lang_index(nt, ZSTR_VAL(language), ZSTR_LEN(language));
		if (idx < 0) {
			/* Bound the error preview and replace non-printables to handle raw PHP strings. */
			char preview[33];
			size_t plen = ZSTR_LEN(language) < sizeof(preview) - 1 ? ZSTR_LEN(language) : sizeof(preview) - 1;
			size_t i;
			for (i = 0; i < plen; i++) {
				unsigned char ch = (unsigned char) ZSTR_VAL(language)[i];
				preview[i] = (ch >= 0x20 && ch < 0x7f) ? (char) ch : '?';
			}
			preview[plen] = '\0';
			zend_argument_value_error(arg_num, "\"%s\" is not a known language for the given name type",
			                          preview);
			return FAILURE;
		}
		*forced = (langset_t) (1u << idx);
	}
	return SUCCESS;
}

PHP_FUNCTION(bmpm)
{
	zend_string *input;
	zend_long name_type = BMPM_GEN;
	zend_long accuracy = PH_BMPM_APPROX;
	zend_string *language = NULL;
	zend_string *result;
	langset_t forced;

	ZEND_PARSE_PARAMETERS_START(1, 4)
		Z_PARAM_STR(input)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(name_type)
		Z_PARAM_LONG(accuracy)
		Z_PARAM_STR(language)
	ZEND_PARSE_PARAMETERS_END();

	if (bm_validate_name_type(name_type, 2) == FAILURE
			|| bm_validate_accuracy(accuracy, 3) == FAILURE
			|| bm_validate_input_len(input, 1) == FAILURE
			|| bm_forced_language((int) name_type, language, 4, &forced) == FAILURE) {
		RETURN_THROWS();
	}

	{
		bm_budget bud = {0};
		result = bm_encode_string((int) name_type, bm_accuracy_rule_type(accuracy), forced,
		                       ZSTR_VAL(input), ZSTR_LEN(input), &bud);
	}

	if (result == NULL) {
		RETURN_THROWS();
	}
	RETURN_STR(result);
}

/* Generated phoneme text contains none of '|()-', so splitting also safely
 * ungroups prefix results such as (A)-(B). */
static zend_always_inline int bmpm_tok_sep(char c)
{
	return c == '|' || c == '(' || c == ')' || c == '-';
}

static uint32_t bmpm_token_count(const char *s, size_t len)
{
	size_t i = 0;
	uint32_t count = 0;

	while (i < len) {
		size_t j = i;
		while (j < len && !bmpm_tok_sep(s[j])) {
			j++;
		}
		if (j > i && count < UINT32_MAX) {
			count++;
		}
		i = j + 1;
	}
	return count;
}

/* Empty sets never match: two unencodable inputs are not homophones.
 * Index the smaller result to avoid repeated scans for every token. */
static zend_bool bmpm_tokens_intersect(const char *a, size_t al, const char *b, size_t bl)
{
	const char *indexed = a, *probed = b;
	size_t indexed_len = al, probed_len = bl;
	size_t i = 0;
	uint32_t count;
	HashTable tokens;
	zend_bool matched = 0;

	if (al == 0 || bl == 0) {
		return 0;
	}
	if (indexed_len > probed_len) {
		indexed = b;
		indexed_len = bl;
		probed = a;
		probed_len = al;
	}

	count = bmpm_token_count(indexed, indexed_len);
	if (count == 0) {
		return 0;
	}
	if (count == 1) {
		size_t start = 0, end;
		/* A single token needs no hash table, including grouped output such
		 * as ()-(t). Compare whole tokens, not substrings or prefix syntax. */
		while (start < indexed_len && bmpm_tok_sep(indexed[start])) {
			start++;
		}
		end = start;
		while (end < indexed_len && !bmpm_tok_sep(indexed[end])) {
			end++;
		}
		while (i < probed_len) {
			size_t j = i;
			while (j < probed_len && !bmpm_tok_sep(probed[j])) {
				j++;
			}
			if (j - i == end - start && memcmp(indexed + start, probed + i, j - i) == 0) {
				return 1;
			}
			i = j + 1;
		}
		return 0;
	}

	zend_hash_init(&tokens, count, NULL, NULL, 0);
	while (i < indexed_len) {
		size_t j = i;
		while (j < indexed_len && !bmpm_tok_sep(indexed[j])) {
			j++;
		}
		if (j > i) {
			zend_hash_str_add_empty_element(&tokens, indexed + i, j - i);
		}
		i = j + 1;
	}

	i = 0;
	while (i < probed_len) {
		size_t j = i;
		while (j < probed_len && !bmpm_tok_sep(probed[j])) {
			j++;
		}
		if (j > i && zend_hash_str_exists(&tokens, probed + i, j - i)) {
			matched = 1;
			break;
		}
		i = j + 1;
	}

	zend_hash_destroy(&tokens);
	return matched;
}

PHP_FUNCTION(bmpm_match)
{
	zend_string *a, *b;
	zend_long name_type = BMPM_GEN;
	zend_long accuracy = PH_BMPM_APPROX;
	zend_string *language = NULL;
	zend_string *ra, *rb;
	langset_t forced;
	zend_bool matched;

	ZEND_PARSE_PARAMETERS_START(2, 5)
		Z_PARAM_STR(a)
		Z_PARAM_STR(b)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(name_type)
		Z_PARAM_LONG(accuracy)
		Z_PARAM_STR(language)
	ZEND_PARSE_PARAMETERS_END();

	if (bm_validate_name_type(name_type, 3) == FAILURE
			|| bm_validate_accuracy(accuracy, 4) == FAILURE
			|| bm_validate_input_len(a, 1) == FAILURE
			|| bm_validate_input_len(b, 2) == FAILURE
			|| bm_forced_language((int) name_type, language, 5, &forced) == FAILURE) {
		RETURN_THROWS();
	}

	/* Each operand gets a full, independent encode budget. */
	bm_budget buda = {0}, budb = {0};

	ra = bm_encode_string((int) name_type, bm_accuracy_rule_type(accuracy), forced, ZSTR_VAL(a), ZSTR_LEN(a), &buda);
	if (ra == NULL) {
		RETURN_THROWS();
	}
	if (ZSTR_LEN(ra) == 0) {
		zend_string_release(ra);
		RETURN_FALSE;
	}
	if (zend_string_equals(a, b)) {
		/* Prefix grouping can be nonempty while containing no phonetic tokens. */
		matched = bmpm_token_count(ZSTR_VAL(ra), ZSTR_LEN(ra)) != 0;
		zend_string_release(ra);
		RETURN_BOOL(matched);
	}
	rb = bm_encode_string((int) name_type, bm_accuracy_rule_type(accuracy), forced, ZSTR_VAL(b), ZSTR_LEN(b), &budb);
	if (rb == NULL) {
		zend_string_release(ra);
		RETURN_THROWS();
	}

	matched = bmpm_tokens_intersect(ZSTR_VAL(ra), ZSTR_LEN(ra), ZSTR_VAL(rb), ZSTR_LEN(rb));

	zend_string_release(ra);
	zend_string_release(rb);

	RETURN_BOOL(matched);
}

/* Compile-time bound for every bm_minit_alloc() request: context code points
 * and atoms, phoneme alternatives, and language-rule code points and atoms. */
#define BM_FITS_CHUNK(n) (ZEND_MM_ALIGNED_SIZE(n) <= BM_CHUNK_SIZE)
typedef char bm_minit_requests_fit[
	(BM_FITS_CHUNK((BMPM_CAP_CONTEXT_CPS + 1) * sizeof(uint32_t))
	&& BM_FITS_CHUNK(BMPM_CAP_CONTEXT_CPS * sizeof(atom_t))
	&& BM_FITS_CHUNK((BMPM_CAP_PHONEME_ALTS + 1) * sizeof(alt_t))
	&& BM_FITS_CHUNK(BMPM_CAP_GUESS_CPS * sizeof(uint32_t))
	&& BM_FITS_CHUNK(BMPM_CAP_GUESS_CPS * sizeof(atom_t))) ? 1 : -1];

static void bm_build_ruleset_index(const bmpm_ruleset *rs, ruleset_index *ix)
{
	size_t i;
	size_t total = 0, pos = 0;
	uint32_t *firsts;
	int nf = 0, k, op = 0;

	ix->decoded = NULL; ix->arena = NULL; ix->order = NULL;
	ix->bk_cp = NULL; ix->bk_off = NULL; ix->bk_cnt = NULL;
	ix->nbk = 0; ix->count = rs->count;
	ix->aorder = NULL; ix->anext = NULL;
	memset(ix->abk_off, 0, sizeof(ix->abk_off));
	memset(ix->abk_cnt, 0, sizeof(ix->abk_cnt));
	for (k = 0; k < 128; k++) ix->ascii_bk[k] = -1;

	if (rs->rules == NULL || rs->count == 0) return;

	ix->decoded = pecalloc(rs->count, sizeof(rule_decoded), 1);
	for (i = 0; i < rs->count; i++) {
		uint32_t b[BMPM_CAP_PATTERN_CPS];
		ix->decoded[i].plen = bm_decode_buf_or_fail(rs->rules[i].pattern, b, BMPM_CAP_PATTERN_CPS, "rule pattern");
		total += (size_t) ix->decoded[i].plen;
	}
	ix->arena = pemalloc((total ? total : 1) * sizeof(uint32_t), 1);
	for (i = 0; i < rs->count; i++) {
		int pl = ix->decoded[i].plen;
		alt_t tmp_alts[BMPM_CAP_PHONEME_ALTS + 1];
		int na;
		bm_decode_buf_or_fail(rs->rules[i].pattern, ix->arena + pos, pl, "rule pattern");
		ix->decoded[i].pat = ix->arena + pos;
		pos += (size_t) pl;
		bm_build_ctx(rs->rules[i].lcontext, 0, &ix->decoded[i].lctx);
		bm_build_ctx(rs->rules[i].rcontext, 1, &ix->decoded[i].rctx);
		/* pre-parse the phoneme column (alt texts point into the static rule
		 * data), so pb_apply never re-parses it at match time */
		na = bm_parse_phoneme_expr(rs->rules[i].phoneme, rs->name_type, tmp_alts, BMPM_CAP_PHONEME_ALTS + 1);
		ix->decoded[i].alts = bm_minit_alloc((na ? (size_t) na : 1) * sizeof(alt_t));
		if (na) memcpy(ix->decoded[i].alts, tmp_alts, (size_t) na * sizeof(alt_t));
		for (k = 0; k < na; k++) {
			alt_t *alt = &ix->decoded[i].alts[k];
			memset(alt->head, 0, ALT_HEAD);
			if (alt->tn < ALT_HEAD) memcpy(alt->head, alt->t, (size_t) alt->tn);
		}
		ix->decoded[i].nalts = na;
	}

	/* Exclude empty patterns before dereferencing their zero-length arena slices. */
	firsts = pemalloc(rs->count * sizeof(uint32_t), 1);
	for (i = 0; i < rs->count; i++) {
		uint32_t c;
		int seen = 0, j;
		if (ix->decoded[i].plen <= 0) continue;
		c = ix->decoded[i].pat[0];
		for (j = 0; j < nf; j++) if (firsts[j] == c) { seen = 1; break; }
		if (!seen) firsts[nf++] = c;
	}
	for (k = 1; k < nf; k++) {
		uint32_t key = firsts[k];
		int j = k - 1;
		while (j >= 0 && firsts[j] > key) { firsts[j + 1] = firsts[j]; j--; }
		firsts[j + 1] = key;
	}

	ix->nbk = nf;
	ix->order = pemalloc(rs->count * sizeof(bk_rule), 1);
	ix->bk_cp = pemalloc((nf ? (size_t) nf : 1) * sizeof(uint32_t), 1);
	ix->bk_off = pemalloc((nf ? (size_t) nf : 1) * sizeof(int), 1);
	ix->bk_cnt = pemalloc((nf ? (size_t) nf : 1) * sizeof(int), 1);
	for (k = 0; k < nf; k++) {
		uint32_t c = firsts[k];
		int cnt = 0;
		ix->bk_cp[k] = c;
		ix->bk_off[k] = op;
		for (i = 0; i < rs->count; i++) {    /* original order within bucket */
			/* Empty patterns get no bucket, so an entry always advances. */
			if (ix->decoded[i].plen > 0 && ix->decoded[i].pat[0] == c) {
				bk_rule *e = &ix->order[op++];
				e->r = (int) i;
				e->plen = ix->decoded[i].plen;
				e->c1 = e->plen > 1 ? ix->decoded[i].pat[1] : 0;
				cnt++;
			}
		}
		ix->bk_cnt[k] = cnt;
		if (c < 128) ix->ascii_bk[c] = k;
	}

	if (rs->rule_type != BMPM_RULES && rs->count > 0) {
		int all_ascii = 1;
		for (i = 0; i < rs->count && all_ascii; i++) {
			const rule_decoded *rd = &ix->decoded[i];
			int j;
			if (rd->plen > 255 || rd->nalts > 255) { all_ascii = 0; break; }
			for (j = 0; j < rd->plen; j++) if (rd->pat[j] >= 128) { all_ascii = 0; break; }
			if (rd->lctx.kind != CTX_REGEX) {
				if (rd->lctx.sn > 255) { all_ascii = 0; break; }
				for (j = 0; j < rd->lctx.sn; j++) if (rd->lctx.s[j] >= 128) { all_ascii = 0; break; }
			}
			if (rd->rctx.kind != CTX_REGEX) {
				if (rd->rctx.sn > 255) { all_ascii = 0; break; }
				for (j = 0; j < rd->rctx.sn; j++) if (rd->rctx.s[j] >= 128) { all_ascii = 0; break; }
			}
		}
		for (k = 0; k < nf && all_ascii; k++) {
			if (ix->bk_cp[k] >= 128 || ix->bk_cnt[k] > 255) {
				all_ascii = 0;
			}
		}
		if (all_ascii) {
			int total_b = 0;
			arule_t *ao = pecalloc(rs->count, sizeof(arule_t), 1);
			ix->anext = pecalloc((size_t) nf, sizeof(byteset_t), 1);
			for (k = 0; k < 128; k++) {
				int bk = ix->ascii_bk[k];
				int off, cnt, j;
				if (bk < 0) continue;
				off = ix->bk_off[bk];
				cnt = ix->bk_cnt[bk];
				ix->abk_off[k] = total_b;
				ix->abk_cnt[k] = cnt;
				for (j = 0; j < cnt; j++) {
					int r = ix->order[off + j].r;
					const rule_decoded *rd = &ix->decoded[r];
					arule_t *ar = &ao[total_b + j];
					int q;
					ar->plen = (uint8_t) rd->plen;
					ar->c1 = rd->plen > 1 ? (uint8_t) rd->pat[1] : 0;
					ar->nalts = (uint8_t) rd->nalts;
					ar->alts = rd->alts;
					if (rd->plen > 0) {
						uint8_t *pb = bm_minit_alloc((size_t) rd->plen);
						for (q = 0; q < rd->plen; q++) pb[q] = (uint8_t) rd->pat[q];
						ar->pat = pb;
					}
					for (q = 0; q < 2; q++) {
						const ctx_t *sc = (q == 0) ? &rd->rctx : &rd->lctx;
						actx_t *dc = (q == 0) ? &ar->rctx : &ar->lctx;
						dc->kind = (uint8_t) sc->kind;
						dc->sn = (uint8_t) sc->sn;
						dc->should = (uint8_t) sc->should;
						if (sc->kind == CTX_REGEX) {
							dc->u.full = sc;
						} else if (sc->kind == CTX_CLASS_ONLY || sc->kind == CTX_CLASS_FIRST || sc->kind == CTX_CLASS_LAST) {
							uint64_t lo = 0, hi = 0;
							int z;
							for (z = 0; z < sc->sn; z++) {
								if (sc->s[z] < 64) lo |= 1ull << sc->s[z];
								else hi |= 1ull << (sc->s[z] - 64);
							}
							dc->u.cls.lo = lo;
							dc->u.cls.hi = hi;
						} else if (sc->sn > 0) {
							uint8_t *sb = bm_minit_alloc((size_t) sc->sn);
							int z;
							for (z = 0; z < sc->sn; z++) sb[z] = (uint8_t) sc->s[z];
							dc->u.s = sb;
						}
					}
				}
				/* Consecutive rules sharing plen > 1 and c1 can be skipped together. */
				for (j = cnt - 1; j >= 0; j--) {
					arule_t *ar = &ao[total_b + j];
					if (ar->plen > 1 && j + 1 < cnt
							&& ao[total_b + j + 1].plen > 1
							&& ao[total_b + j + 1].c1 == ar->c1) {
						ar->skip_c1 = ao[total_b + j + 1].skip_c1;
					} else {
						ar->skip_c1 = (uint8_t) (j + 1);
					}
				}
				for (j = 0; j < cnt; j++) bm_arule_add_next(&ix->anext[bk], &ao[total_b + j]);
				total_b += cnt;
			}
			ix->aorder = ao;
		}
	}
	pefree(firsts, 1);
}

static void bm_build_lang_index(const bmpm_lang_set *S, int nt, langset_index *li)
{
	size_t r;
	uint32_t uses[BM_GUESS_BUCKETS] = {0};   /* literal atoms per bm_cp_bit over the whole set */
	uint32_t fill[BM_GUESS_BUCKETS];
	uint32_t b;
	lang_parsed *parsed = pecalloc(S->count ? S->count : 1, sizeof(lang_parsed), 1);
	li->count = S->count;
	for (r = 0; r < S->count; r++) {
		lang_parsed *lp = &parsed[r];
		uint32_t buf[BMPM_CAP_GUESS_CPS];
		atom_t tmp[BMPM_CAP_GUESS_CPS];
		int dn = bm_decode_buf_or_fail(S->rules[r].pattern, buf, BMPM_CAP_GUESS_CPS, "language pattern");
		int as, ae, na;
		lp->R = bm_minit_alloc((dn ? (size_t) dn : 1) * sizeof(uint32_t));
		if (dn) memcpy(lp->R, buf, (size_t) dn * sizeof(uint32_t));
		na = bm_parse_regex(lp->R, dn, tmp, BMPM_CAP_GUESS_CPS, &as, &ae);
		lp->as = as; lp->ae = ae; lp->na = na;
		lp->atoms = bm_minit_alloc((na ? (size_t) na : 1) * sizeof(atom_t));
		if (na) memcpy(lp->atoms, tmp, (size_t) na * sizeof(atom_t));
		lp->keep = bm_parse_lang_list(nt, S->rules[r].languages);
		if (!S->rules[r].accept) lp->keep = ~lp->keep;

		/* Literal atoms must all appear in the input for any match, so
		 * bm_guess_languages can skip the rule when one is absent. */
		{
			int q;
			for (q = 0; q < na; q++) {
				if (!tmp[q].is_class) {
					unsigned bit = bm_cp_bit(tmp[q].lit);
					lp->req[bit >> 6] |= (uint64_t) 1 << (bit & 63);
					uses[bit]++;
				}
			}
		}
	}

	/* Anchor on the literal that the fewest patterns use: it tends to be rare
	 * in names too, and it keeps the buckets of common letters short. */
	for (r = 0; r < S->count; r++) {
		lang_parsed *lp = &parsed[r];
		int q;
		lp->anchor = -1;
		for (q = 0; q < lp->na; q++) {
			if (!lp->atoms[q].is_class && (lp->anchor < 0
					|| uses[bm_cp_bit(lp->atoms[q].lit)] < uses[bm_cp_bit(lp->atoms[lp->anchor].lit)])) {
				lp->anchor = q;
			}
		}
		if (lp->anchor < 0) {
			zend_error_noreturn(E_CORE_ERROR,
				"phonetic: generated BMPM language pattern has no literal");
		}
		li->off[bm_cp_bit(lp->atoms[lp->anchor].lit) + 1]++;
	}
	for (b = 0; b < BM_GUESS_BUCKETS; b++) {
		fill[b] = li->off[b];
		li->off[b + 1] += li->off[b];
	}
	li->rules = pemalloc((S->count ? S->count : 1) * sizeof(lang_parsed), 1);
	for (r = 0; r < S->count; r++) {
		const lang_parsed *lp = &parsed[r];
		li->rules[fill[bm_cp_bit(lp->atoms[lp->anchor].lit)]++] = *lp;
	}
	pefree(parsed, 1);
}

void bmpm_minit(void)
{
	size_t i;
	g_rs_index = pecalloc(bmpm_rulesets_count, sizeof(ruleset_index), 1);
	for (i = 0; i < bmpm_rulesets_count; i++) {
		bm_build_ruleset_index(&bmpm_rulesets[i], &g_rs_index[i]);
	}
	{
		int nt, rt, k;
		for (nt = BMPM_GEN; nt < BMPM_NAME_TYPES; nt++) {
			const bmpm_language_list *l = bm_nt_langs(nt);
			for (rt = BMPM_RULES; rt < BMPM_RULE_TYPES; rt++) {
				g_rs_lookup[nt][rt][BM_RS_SLOT_ANY] = bm_find_ruleset_idx(nt, rt, "any");
				g_rs_lookup[nt][rt][BM_RS_SLOT_COMMON] = bm_find_ruleset_idx(nt, rt, "common");
				for (k = 0; k < BMPM_CAP_LANGUAGES; k++) {
					g_rs_lookup[nt][rt][BM_RS_SLOT_LANG0 + k] = (l != NULL && (size_t) k < l->count)
						? bm_find_ruleset_idx(nt, rt, l->languages[k]) : -1;
				}
			}
		}
	}
	g_lang_index = pecalloc(bmpm_lang_sets_count, sizeof(langset_index), 1);
	for (i = 0; i < bmpm_lang_sets_count; i++) {
		bm_build_lang_index(&bmpm_lang_sets[i], bmpm_lang_sets[i].name_type, &g_lang_index[i]);
	}
}

void bmpm_mshutdown(void)
{
	size_t i;
	if (g_rs_index) {
		for (i = 0; i < bmpm_rulesets_count; i++) {
			ruleset_index *ix = &g_rs_index[i];
			if (ix->decoded) pefree(ix->decoded, 1);
			if (ix->arena) pefree(ix->arena, 1);
			if (ix->order) pefree(ix->order, 1);
			if (ix->bk_cp) pefree(ix->bk_cp, 1);
			if (ix->bk_off) pefree(ix->bk_off, 1);
			if (ix->bk_cnt) pefree(ix->bk_cnt, 1);
			if (ix->aorder) pefree(ix->aorder, 1);
			if (ix->anext) pefree(ix->anext, 1);
		}
		pefree(g_rs_index, 1);
		g_rs_index = NULL;
	}
	if (g_lang_index) {
		for (i = 0; i < bmpm_lang_sets_count; i++) {
			langset_index *li = &g_lang_index[i];
			if (li->rules) pefree(li->rules, 1);
		}
		pefree(g_lang_index, 1);
		g_lang_index = NULL;
	}
	while (g_minit_chunks) {
		bm_chunk *next = g_minit_chunks->next;
		pefree(g_minit_chunks, 1);
		g_minit_chunks = next;
	}
}
