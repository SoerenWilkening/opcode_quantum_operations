/* The in-place adders of ABI §1.15 (cqrt_add/sub/addc_<W>): d += s, sub = 1: d -= s. Declared in kernels.h;
 * the registry ranks them like every other kernel (docs/DEPTH.md: add_inplace, sub_inplace, addc_inplace).
 * A classical bit of s (addc's literal: all of them) folds in the emitter, so an all-classical call emits no gate. */
#include <stdio.h>
#include <stdlib.h>
#include "kernels.h"

static void die(const char *msg) {
    fprintf(stderr, "cq_runtime: %s\n", msg);
    abort();
}

/* The Cuccaro adder (Cuccaro, Draper, Kutin, Moulton, quant-ph/0410184) without the carry out, in its depth
 * 2W + O(1) order: the CXs of every MAJ first, the carry CCXs up, the top sum bit, then the 3-CNOT UMA (b negated
 * around its CCX) with the CCXs down before the CXs. c_i, the carry into bit i, lives on wire a_(i-1) (c_0: one
 * ancilla). Wire a_i is s's bit when that is a qubit, else a scratch bit holding its classical value. Scratch and
 * the ancilla end as they began and return to the pool. sub: the same gate list reversed.
 * shortcut: depth linear in W; a log-depth in-place adder (Draper et al., quant-ph/0406142 §4) if it matters. */
typedef struct { const cq_bit *a, *b; cq_bit *t; } gate;   /* b NULL: CX; a NULL too: X */
static void cuccaro(cq_bit *sb, cq_bit *db, uint32_t w, int sub) {
    cq_bit cin = cq_bit_const(0);
    cq_bit *a = malloc(w * sizeof *a), **ap = malloc(w * sizeof *ap);
    gate *g = malloc(9 * (size_t)w * sizeof *g);
    if (!a || !ap || !g) die("out of memory");
    size_t n = 0;
    for (uint32_t i = 0; i < w; i++) { a[i] = sb[i]; ap[i] = cq_bit_is_q(sb[i]) ? &sb[i] : &a[i]; }
#define C_(i) ((i) ? ap[(i) - 1] : &cin)
    for (uint32_t i = 0; i < w; i++) g[n++] = (gate){ ap[i], NULL, &db[i] };                 /* d_i ^= a_i */
    for (uint32_t i = 0; i + 1 < w; i++) g[n++] = (gate){ ap[i], NULL, C_(i) };              /* c_i ^= a_i */
    for (uint32_t i = 0; i + 1 < w; i++) g[n++] = (gate){ C_(i), &db[i], ap[i] };            /* a_i = c_(i+1) */
    if (w > 1) g[n++] = (gate){ ap[w - 2], NULL, &db[w - 1] };                               /* the top sum bit */
    for (uint32_t i = 0; i + 1 < w; i++) { g[n++] = (gate){ NULL, NULL, &db[i] }; g[n++] = (gate){ C_(i), NULL, &db[i] }; }
    for (uint32_t i = w - 1; i-- > 0;) g[n++] = (gate){ C_(i), &db[i], ap[i] };              /* a_i restored */
    for (uint32_t i = w - 1; i-- > 0;) {                                                     /* c_i restored, d_i the sum bit */
        g[n++] = (gate){ NULL, NULL, &db[i] }; g[n++] = (gate){ ap[i], NULL, C_(i) }; g[n++] = (gate){ ap[i], NULL, &db[i] };
    }
#undef C_
    for (size_t k = 0; k < n; k++) {
        const gate *x = &g[sub ? n - 1 - k : k];
        if (x->b) cq_ccx(x->a, x->b, x->t); else if (x->a) cq_cx(x->a, x->t); else cq_x(x->t);
    }
    for (uint32_t i = 0; i < w; i++)         /* scratch: back to its classical value, flipped to |0>, released */
        if (ap[i] == &a[i] && cq_bit_is_q(a[i])) { if (sb[i].kind == CQ_BIT_ONE) cq_x(&a[i]); cq_pool_give(a[i].q); }
    if (cq_bit_is_q(cin)) cq_pool_give(cin.q);
    free(a); free(ap); free(g);
}

/* One temporary AND per carry, each on a fresh bit held through the sweep and undone by and__adj (no T): after
 * Gidney, Halving the cost of quantum addition, arXiv:1709.06648, Fig. 4 (not checked against the figure). Ours,
 * for depth: with p_i = a_i ^ b_i on wire b_i the carry is
 *     c_(i+1) = a_i ^ t_(i+1),  t_(i+1) = p_i & u_i,  u_i = a_i ^ c_i = t_i ^ a_(i-1) ^ a_i  (u_0 = a_0),
 * so the carry bit t_i is its AND's target and takes one CX (from wire a_(i-1), which holds a_(i-1) ^ a_i
 * meanwhile) to be u_i, the next AND's control: 2 layers per bit up. Off that path wire b_i then takes u_i and
 * an X: it holds ~(b_i ^ c_i), the sum bit but for a_i, and since x & y = y & ~(x ^ y) the and__adj of t_(i+1)
 * takes u_i and that wire. So down the carry bit only has its one CX undone between the and__adj above it and
 * its own: 2 layers per bit. Last, b_i ^= a_i and the X again. W - 1 ANDs, W - 1 carry bits, no other work bit.
 * A classical bit of a folds: no AND up to and including the lowest set bit of a literal; where an AND folded
 * (cq_and) it is undone as it was done, on p_i, and b_i takes u_i after that.
 * sub: d -= s = ~(~d + s); its closing X meets the one above. */
static void cxx(const cq_bit *c, cq_bit *t, int x) {   /* t ^= c ^ x, at most one X */
    if (cq_bit_is_q(*c)) cq_cx(c, t); else x ^= c->kind;
    if (x) cq_x(t);
}
static void mix(cq_bit *a, cq_bit *ti, uint32_t i, int undo) {   /* t_i ^= a_(i-1) ^ a_i */
    cq_bit *lo = &a[i - 1], *hi = &a[i];
    if (!cq_bit_is_q(*lo)) { cxx(hi, ti, lo->kind); return; }
    if (!cq_bit_is_q(*hi)) { cxx(lo, ti, hi->kind); return; }
    if (!undo) cq_cx(hi, lo);
    cq_cx(lo, ti);
    if (undo) cq_cx(hi, lo);
}
static void gidney(cq_bit *a, cq_bit *b, uint32_t w, int sub) {
    cq_bit *t = malloc(((size_t)w + 1) * sizeof *t);
    uint8_t *real = malloc((size_t)w + 1);   /* t_i is a temporary AND's target (else its AND folded: cq_and) */
    if (!t || !real) die("out of memory");
    for (uint32_t i = 0; i <= w; i++) t[i] = cq_bit_const(0);
#define U_(i) ((i) ? &t[i] : &a[0])
    for (uint32_t i = 0; i < w; i++) cxx(&a[i], &b[i], sub);
    for (uint32_t i = 0; i + 1 < w; i++) {
        if (i) mix(a, &t[i], i, 0);
        real[i + 1] = (uint8_t)cq_and(&b[i], U_(i), &t[i + 1]);
        if (real[i + 1]) { cq_cx(U_(i), &b[i]); cq_x(&b[i]); }
    }
    if (w > 1) cq_cx(&t[w - 1], &b[w - 1]);   /* the top sum bit: t_(W-1) is c_(W-1) ^ a_(W-2) */
    for (uint32_t i = w - 1; i-- > 0;) {
        if (real[i + 1]) cq_and_undo(U_(i), &b[i], &t[i + 1]);
        else {   /* what the AND folded to, again; a qubit it left is |0> now */
            cq_ccx(&b[i], U_(i), &t[i + 1]);
            if (cq_bit_is_q(t[i + 1])) cq_pool_give(t[i + 1].q);
            if (i) cq_cx(U_(i), &b[i]);   /* i = 0: u_0 = a_0, which the last loop would only take out again */
        }
        if (i) mix(a, &t[i], i, 1);
    }
    for (uint32_t i = 0; i + 1 < w; i++) {
        if (i || real[1]) cxx(&a[i], &b[i], real[i + 1] != sub);
        else if (sub) cq_x(&b[0]);
    }
    if (w > 1) cxx(&a[w - 2], &b[w - 1], sub);
    else if (sub) cq_x(&b[0]);
#undef U_
    free(t); free(real);
}

void cq_add_inplace(int kind, cq_bit *s, cq_bit *d, uint32_t w, int sub) {
    (kind == CQ_INPLACE_GIDNEY ? gidney : cuccaro)(s, d, w, sub);
}
int cq_add_inplace_kind(int op, uint32_t w) { return (int)(cq_kernel_pick(op, w) - cq_kernel_ops[op].cand); }

/* The registry's view. addc: the literal 2^W - 1, the most gates either candidate takes for a literal. */
static void lit(int kind, int32_t o, uint32_t w, int sub) {
    uint64_t v[CQ_LIMBS];
    for (uint32_t k = 0; k < CQ_LIMBS; k++) v[k] = ~0ull;
    int32_t l = cq_rail_alloc(w, v);
    cq_add_inplace(kind, cq_rail_bits(l), cq_rail_bits(o), w, sub);
    cq_rail_free(l);
}
#define K_(cand, kind) \
    void cq_k_add_inplace_##cand(int32_t o, const int32_t *a, uint32_t w) { cq_add_inplace(kind, cq_rail_bits(a[0]), cq_rail_bits(o), w, 0); } \
    void cq_k_sub_inplace_##cand(int32_t o, const int32_t *a, uint32_t w) { cq_add_inplace(kind, cq_rail_bits(a[0]), cq_rail_bits(o), w, 1); } \
    void cq_k_addc_inplace_##cand(int32_t o, const int32_t *a, uint32_t w) { (void)a; lit(kind, o, w, 0); } \
    void cq_k_subc_inplace_##cand(int32_t o, const int32_t *a, uint32_t w) { (void)a; lit(kind, o, w, 1); }
K_(cuccaro, CQ_INPLACE_CUCCARO)
K_(gidney, CQ_INPLACE_GIDNEY)
