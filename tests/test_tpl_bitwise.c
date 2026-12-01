/* ABI §2.3 and, or, xor, shl, lshr, ashr, fshl, fshr: every public symbol at every
 * width through the sampled harness in both modes; the shift amount also at 0, 1, W-1, W, W+1,
 * 2W and 2^W-1 (CR §2: amount mod W); the cost of the literal shapes; the link check.
 * Literals carry garbage above bit W-1 (only the low W bits may be read). Always asserts. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "harness.h"
#include "cq_template.h"
#include "cq_replay.h"
#include "kernels.h"

static const hx_val zero;

/* ---- References on limb values, from the ABI §2.3 text, not from the kernels. */
static int bit(hx_val v, uint32_t i) { return (int)(v.l[i / 64] >> (i % 64) & 1); }
static void set(hx_val *v, uint32_t i) { v->l[i / 64] |= 1ull << (i % 64); }
static hx_val or_(hx_val a, hx_val b) { for (uint32_t j = 0; j < CQ_LIMBS; j++) a.l[j] |= b.l[j]; return a; }

/* ⟦k⟧ mod w by long division over the 64-bit limbs, high first */
static uint32_t amt(hx_val k, uint32_t w) {
    unsigned __int128 r = 0;
    for (int j = CQ_LIMBS; j--;) r = ((r << 64) | k.l[j]) % w;
    return (uint32_t)r;
}
static hx_val shl_by(hx_val a, uint32_t r, uint32_t w) {
    hx_val o = zero;
    for (uint32_t i = r; i < w; i++) if (bit(a, i - r)) set(&o, i);
    return o;
}
static hx_val shr_by(hx_val a, uint32_t r, uint32_t w, int arith) {
    hx_val o = zero;
    for (uint32_t i = 0; i < w; i++) if (i + r < w ? bit(a, i + r) : arith && bit(a, w - 1)) set(&o, i);
    return o;
}
static hx_val and_ref(const hx_val *a, uint32_t w) { (void)w; return hx_and(a[0], a[1]); }
static hx_val or_ref(const hx_val *a, uint32_t w) { (void)w; return or_(a[0], a[1]); }
static hx_val xor_ref(const hx_val *a, uint32_t w) { (void)w; return hx_xor(a[0], a[1]); }
static hx_val shl_ref(const hx_val *a, uint32_t w) { return shl_by(a[0], amt(a[1], w), w); }
static hx_val lshr_ref(const hx_val *a, uint32_t w) { return shr_by(a[0], amt(a[1], w), w, 0); }
static hx_val ashr_ref(const hx_val *a, uint32_t w) { return shr_by(a[0], amt(a[1], w), w, 1); }
/* ABI §2.3: k = s mod W; k = 0 gives a (fshl) or b (fshr); else (a << k) | (b >> (W - k)),
 * for fshr (a << (W - k)) | (b >> k). */
static hx_val fshl_ref(const hx_val *a, uint32_t w) {
    uint32_t k = amt(a[2], w);
    return k ? or_(shl_by(a[0], k, w), shr_by(a[1], w - k, w, 0)) : a[0];
}
static hx_val fshr_ref(const hx_val *a, uint32_t w) {
    uint32_t k = amt(a[2], w);
    return k ? or_(shl_by(a[0], w - k, w), shr_by(a[1], k, w, 0)) : a[1];
}

/* ---- One symbol: its forward and _unc on handles h and values v (literal slots read v). */
typedef uint32_t (*fwd_fn)(const int32_t *h, const hx_val *v);
typedef void (*unc_fn)(uint32_t o, const int32_t *h, const hx_val *v);
typedef struct { const char *name; uint32_t w; int nargs, lits; hx_ref_fn ref; fwd_fn fwd; unc_fn unc; } sym;

/* A literal of width bits as its C type, with ones above bit bits-1 that must be ignored. */
#define NL_(bits, j, r) ((CQRT_UINT(bits))(hx_u128(v[j]) | ((bits) < 128 ? ~(unsigned __int128)0 << ((bits) % 128) : 0)))
/* r: integer registers taken before it; the wide literal starting at r9 takes a placeholder (cq_template.h) */
#define WL_(bits, j, r) CQ_TPL_AT_R9_(r, 0,) v[j].l[0], v[j].l[1], v[j].l[2], v[j].l[3] | ~0ull << ((bits) % 64)
#define ARG_q_(L, bits, j, r) (uint32_t)h[j]
#define ARG_l_(L, bits, j, r) L(bits, j, r)
#define MASK_q_ 0
#define MASK_l_ 1
#define ARGS3_(L, bits, r, s0, s1, s2) ARG_##s0##_(L, bits, 0, r), ARG_##s1##_(L, bits, 1, CQ_TPL_N_(r, s0)), \
    ARG_##s2##_(L, bits, 2, CQ_TPL_N_(CQ_TPL_N_(r, s0), s1))
/* symbol cq_template_<op>_<n><sfx>, operand letters s0 s1 [s2] */
#define SYM2_(op, n, bits, L, s0, s1, sfx) \
    static uint32_t f_##op##_##n##sfx(const int32_t *h, const hx_val *v) { (void)h; (void)v; \
        return cq_template_##op##_##n##sfx(ARG_##s0##_(L, bits, 0, 0), ARG_##s1##_(L, bits, 1, 0)); } \
    static void u_##op##_##n##sfx(uint32_t o, const int32_t *h, const hx_val *v) { (void)h; (void)v; \
        cq_template_##op##_##n##sfx##_unc(o, ARG_##s0##_(L, bits, 0, 0), ARG_##s1##_(L, bits, 1, 0)); }
#define SYM3_(op, n, bits, L, s0, s1, s2, sfx) \
    static uint32_t f_##op##_##n##sfx(const int32_t *h, const hx_val *v) { (void)h; (void)v; \
        return cq_template_##op##_##n##sfx(ARGS3_(L, bits, 0, s0, s1, s2)); } \
    static void u_##op##_##n##sfx(uint32_t o, const int32_t *h, const hx_val *v) { (void)h; (void)v; \
        cq_template_##op##_##n##sfx##_unc(o, ARGS3_(L, bits, 1, s0, s1, s2)); }
#define ROW2_(op, n, bits, s0, s1, sfx) { "cq_template_" #op "_" #n #sfx, bits, 2, MASK_##s0##_ | MASK_##s1##_ << 1, op##_ref, f_##op##_##n##sfx, u_##op##_##n##sfx },
#define ROW3_(op, n, bits, s0, s1, s2, sfx) { "cq_template_" #op "_" #n #sfx, bits, 3, \
    MASK_##s0##_ | MASK_##s1##_ << 1 | MASK_##s2##_ << 2, op##_ref, f_##op##_##n##sfx, u_##op##_##n##sfx },

/* The shapes, per width: X2(op, s0, s1, sfx), X3(op, s0, s1, s2, sfx). */
#define SHAPES_(X2, X3, ...) \
    X2(__VA_ARGS__, and, q, q, ) X2(__VA_ARGS__, and, q, l, _hl) \
    X2(__VA_ARGS__, or, q, q, ) X2(__VA_ARGS__, or, q, l, _hl) \
    X2(__VA_ARGS__, xor, q, q, ) X2(__VA_ARGS__, xor, q, l, _hl) \
    X2(__VA_ARGS__, shl, q, q, ) X2(__VA_ARGS__, shl, q, l, _hl) X2(__VA_ARGS__, shl, l, q, _lh) \
    X2(__VA_ARGS__, lshr, q, q, ) X2(__VA_ARGS__, lshr, q, l, _hl) X2(__VA_ARGS__, lshr, l, q, _lh) \
    X2(__VA_ARGS__, ashr, q, q, ) X2(__VA_ARGS__, ashr, q, l, _hl) X2(__VA_ARGS__, ashr, l, q, _lh) \
    CQ_TPL_TERN_SHAPES(X3, __VA_ARGS__, fshl) CQ_TPL_TERN_SHAPES(X3, __VA_ARGS__, fshr)
/* argument order adapters: SHAPES_ passes (n, bits, L, op, s...) */
#define DEF2_(n, bits, L, op, s0, s1, sfx) SYM2_(op, n, bits, L, s0, s1, sfx)
#define DEF3_(n, bits, L, op, s0, s1, s2, sfx) SYM3_(op, n, bits, L, s0, s1, s2, sfx)
#define TAB2_(n, bits, L, op, s0, s1, sfx) ROW2_(op, n, bits, s0, s1, sfx)
#define TAB3_(n, bits, L, op, s0, s1, s2, sfx) ROW3_(op, n, bits, s0, s1, s2, sfx)
#define DEF_NARROW_(n, bits) SHAPES_(DEF2_, DEF3_, n, bits, NL_)
#define DEF_WIDE_(n, bits) SHAPES_(DEF2_, DEF3_, n, bits, WL_)
#define TAB_(n, bits) SHAPES_(TAB2_, TAB3_, n, bits, NL_)
CQ_WIDTHS_NARROW(DEF_NARROW_)
CQ_WIDTHS_WIDE(DEF_WIDE_)
static const sym syms[] = { CQ_WIDTHS(TAB_) };
#define NSYMS (sizeof syms / sizeof *syms)

/* ---- Harness glue. cur: the symbol under test. fixed: the amount (last operand) is K, not
 * sampled: the harness op then has one operand less and the amount rail is made here. */
static const sym *cur;
static int fixed;
static hx_val K;

static int32_t expand(const int32_t *a, int32_t *h, hx_val *v) {
    int n = cur->nargs - fixed;
    for (int j = 0; j < n; j++) { h[j] = a[j]; v[j] = hx_sample[j]; }
    if (!fixed) return 0;
    v[n] = K;
    h[n] = hx_to_rail(K, cur->w);
    int quantum = cq_bit_is_q(cq_rail_bits(a[0])[0]);
    cq_bit *kb = cq_rail_bits(h[n]);
    for (uint32_t i = 0; quantum && i < cur->w; i++) cq_get_qubit(&kb[i]);
    return h[n];
}

static int is_shift(const sym *s) { return strstr(s->name, "sh") != NULL; }   /* shl lshr ashr fshl fshr */

/* Forward into a fresh r, r into o, _unc r: r must measure 0. */
static void fwd_op(int32_t o, const int32_t *a, uint32_t w) {
    int32_t h[3]; hx_val v[3];
    int32_t tmp = expand(a, h, v);
    int32_t r = (int32_t)cur->fwd(h, v);
    assert(cq_rail_width(r) == w);
    cq_bit *rb = cq_rail_bits(r), *ob = cq_rail_bits(o);
    for (uint32_t i = 0; i < w; i++) cq_cx(&rb[i], &ob[i]);
    cur->unc((uint32_t)r, h, v);
    assert(hx_eq(hx_from_rail(r), zero));
    cq_rail_free(r);
    if (tmp) cq_rail_free(tmp);   /* not measured: m returns a 1 qubit to the pool as it is */
    if (is_shift(cur)) hx_pool_clean();   /* only shifts take ancillae */
}
static void unc_op(int32_t o, const int32_t *a, uint32_t w) {
    /* The harness's o holds o0 ^ f. The _unc of and, or clears by and__adj and needs o = f (the ABI's
     * precondition; a literal folds the AND away, so _hl is still the XOR map): the forward op again. */
    if (!cur->lits && (cur->ref == and_ref || cur->ref == or_ref)) { fwd_op(o, a, w); return; }
    int32_t h[3]; hx_val v[3];
    int32_t tmp = expand(a, h, v);
    cur->unc((uint32_t)o, h, v);
    if (tmp) cq_rail_free(tmp);
}
static hx_val ref_op(const hx_val *a, uint32_t w) {
    hx_val v[3];
    memcpy(v, a, (size_t)(cur->nargs - fixed) * sizeof *v);
    if (fixed) v[cur->nargs - 1] = K;
    return cur->ref(v, w);
}
static void check(const sym *s) {
    cur = s;
    const hx_op op = { s->name, s->nargs - fixed, 0, fwd_op, unc_op, ref_op };
    assert(hx_run(&op, s->w, 0, NULL) == HX_OK);
}

/* ---- Cost of the literal shapes, forced-quantum value, literal from v: the gates of one forward. */
static void cost_lit(const sym *s, hx_val lit, int lit_slot, uint32_t max_depth) {
    cq_replay_reset();
    uint32_t base = cq_pool_live();
    const hx_val val = hx_mask((hx_val){ { 0x0123456789abcdefull, 0xfedcba9876543210ull, 0x5a5a5a5a5a5a5a5aull, 0xa5a5ull } }, s->w);
    int32_t h[3] = { 0 }; hx_val v[3] = { val, val, val };
    v[lit_slot] = lit;
    for (int j = 0; j < s->nargs; j++) {
        if (s->lits >> j & 1) continue;
        h[j] = hx_to_rail(zero, s->w);
        cq_bit *b = cq_rail_bits(h[j]);
        for (uint32_t i = 0; i < s->w; i++) { cq_get_qubit(&b[i]); cq_replay_set_bit(b[i].q, bit(val, i)); }
    }
    uint32_t r = s->fwd(h, v);
    if (cq_rank == CQ_RANK_DEPTH && (cq_replay_depth() > max_depth || cq_replay_gates_of(CQ_G_CCX))) {   /* bounds of the default ranking */
        fprintf(stderr, "%s: depth %u > %u or %llu CCX\n", s->name, cq_replay_depth(), max_depth,
                (unsigned long long)cq_replay_gates_of(CQ_G_CCX));
        abort();
    }
    s->unc(r, h, v);
    assert(hx_eq(hx_from_rail((int32_t)r), zero));
    cq_rail_free((int32_t)r);
    for (int j = 0; j < s->nargs; j++) if (h[j]) cq_rail_free(h[j]);
    assert(cq_pool_live() == base);
}

/* A nonzero literal value shifted by a forced-quantum amount: the barrel's control copies must reach the
 * muxes that read a classical 1 too (a shared control would serialise them: depth ~150-280 at i64). */
static void cost_lit_value(const sym *s, uint32_t max_depth) {
    cq_replay_reset();
    int32_t h[2] = { 0 };
    hx_val v[2] = { hx_ones(s->w), { { 37 } } };
    h[1] = hx_to_rail(zero, s->w);
    cq_bit *b = cq_rail_bits(h[1]);
    for (uint32_t i = 0; i < s->w; i++) { cq_get_qubit(&b[i]); cq_replay_set_bit(b[i].q, bit(v[1], i)); }
    uint32_t r = s->fwd(h, v);
    if (cq_rank == CQ_RANK_DEPTH && cq_replay_depth() > max_depth) {
        fprintf(stderr, "%s: literal value, quantum amount: depth %u > %u\n", s->name, cq_replay_depth(), max_depth);
        abort();
    }
    s->unc(r, h, v);
    cq_rail_free((int32_t)r);
    cq_rail_free(h[1]);
}

/* The two k mod W reductions agree. One harness op runs both candidates onto o, so o ^=
 * f_old ^ f_new must leave o as it was. */
static const cq_kernel *cand_old, *cand_new;
static void both_op(int32_t o, const int32_t *a, uint32_t w) {
    cand_old->emit(o, a, w);
    cand_new->emit(o, a, w); hx_pool_clean();
}
static hx_val zero_ref(const hx_val *a, uint32_t w) { (void)a; (void)w; return zero; }
static const cq_kernel *cand(int op, const char *name) {
    for (int c = 0; c < cq_kernel_ops[op].ncand; c++)
        if (!strcmp(cq_kernel_ops[op].cand[c].name, name)) return &cq_kernel_ops[op].cand[c];
    abort();
}
static void check_reductions(void) {
    for (int op = CQ_KOP_SHL; op <= CQ_KOP_FSHR; op++) {
        cand_old = cand(op, "barrel_fanout");
        cand_new = cand(op, "barrel_fanout_fold");
        const hx_op h = { cq_kernel_ops[op].name, cq_kernel_ops[op].nargs, 0, both_op, both_op, zero_ref };
        for (uint32_t i = 0; i < cq_kernel_nwidths; i++) {
            uint32_t w = cq_kernel_widths[i];
            if (!(w & (w - 1))) continue;
            hx_max_samples = w <= 32 ? 16 : 4;
            assert(hx_run(&h, w, 0, NULL) == HX_OK);
        }
    }
    printf("barrel_fanout and barrel_fanout_fold agree at every width that is no power of two\n");
}

/* The _unc of a held and / or result: one and__adj per bit, no T-consuming operation, in either ranking. */
static void check_clear(void) {
    int32_t a = hx_to_rail(zero, 16), b = hx_to_rail(zero, 16);
    for (uint32_t i = 0; i < 16; i++) { cq_get_qubit(&cq_rail_bits(a)[i]); cq_get_qubit(&cq_rail_bits(b)[i]); }
    uint32_t r = cq_template_and_i16((uint32_t)a, (uint32_t)b), s = cq_template_or_i16((uint32_t)a, (uint32_t)b);
    uint64_t t0 = cq_replay_t_ops(), j0 = cq_replay_gates_of(CQ_G_AND_ADJ);
    cq_template_and_i16_unc(r, (uint32_t)a, (uint32_t)b);
    cq_template_or_i16_unc(s, (uint32_t)a, (uint32_t)b);
    assert(cq_replay_t_ops() == t0 && cq_replay_gates_of(CQ_G_AND_ADJ) == j0 + 32);
    cq_rail_free((int32_t)r); cq_rail_free((int32_t)s); cq_rail_free(a); cq_rail_free(b);
    printf("and, or _unc of a held result: and__adj, no T-consuming operation\n");
}

/* The link check: every generated name, forward and _unc. */
typedef void (*fn)(void);
#define ADDR2_(n, bits, L, op, s0, s1, sfx) (fn)cq_template_##op##_##n##sfx, (fn)cq_template_##op##_##n##sfx##_unc,
#define ADDR3_(n, bits, L, op, s0, s1, s2, sfx) ADDR2_(n, bits, L, op, s0, s1, sfx)
#define ADDR_(n, bits) SHAPES_(ADDR2_, ADDR3_, n, bits, NL_)
static const fn linked[] = { CQ_WIDTHS(ADDR_) };

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 1 && !strcmp(argv[1], "--count")) { printf("%zu\n", sizeof linked / sizeof *linked); return 0; }
    assert(sizeof linked / sizeof *linked == 2 * NSYMS);
    for (size_t i = 0; i < sizeof linked / sizeof *linked; i++) assert(linked[i]);
    check_clear();

    for (size_t i = 0; i < NSYMS; i++) {
        const sym *s = &syms[i];
        /* a quantum amount runs the barrel (and at most widths the mod-W reduction): fewer samples */
        int barrel = is_shift(s) && !(s->lits >> (s->nargs - 1) & 1);
        hx_max_samples = !barrel ? (s->w > 16 ? 200 : 0) : s->w <= 16 ? 40 : s->w <= 32 ? 20 : s->w <= 128 ? 8 : 4;
        fixed = 0;
        check(s);
        if (is_shift(s)) {
            /* the amount at the edges of the totalization, the value still sampled */
            hx_max_samples = barrel ? 2 : 10;
            fixed = 1;
            uint32_t w = s->w;
            const uint64_t ks[] = { 0, 1, w - 1, w, w + 1, 2 * w };
            for (size_t j = 0; j <= sizeof ks / sizeof *ks; j++) {
                K = j < sizeof ks / sizeof *ks ? hx_mask((hx_val){ { ks[j] } }, w) : hx_ones(w);
                check(s);
            }
        }
        /* literal-amount shapes (and the bitwise _hl): CX/X wiring, depth 1 (xor 2; ashr's sign fan-out
         * 2 ceil(log2 W) + 1 at most) */
        if (s->lits == 1 << (s->nargs - 1)) {
            uint32_t d = strstr(s->name, "ashr") ? 2 * 8 + 1 : strstr(s->name, "xor") ? 2 : 1;
            for (uint64_t k = 0; k < 3; k++) cost_lit(s, hx_mask((hx_val){ { k * (s->w / 2 + 1) } }, s->w), s->nargs - 1, d);
        }
        if (is_shift(s) && s->nargs == 2 && s->lits == 1 && s->w == 64) cost_lit_value(s, 60);   /* shipped: 43 */
        printf("%s[_unc]: ok\n", s->name);
    }
    check_reductions();   /* last: its wide circuits mint many qubits, and hx_pool_clean() scans them all */
    printf("%zu template symbols linked and checked\n", sizeof linked / sizeof *linked);
    return 0;
}
