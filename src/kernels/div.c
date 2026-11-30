/* BACKEND_ABI §2.2 udiv, urem, sdiv, srem (kmgy.12): o ^= f(a, b), totalized by CR §2. Everything is
 * recorded on one tape (kernels.h), the result XORed into o, the tape undone: the quotient and the
 * remainder are by-products of each other and neither is left behind.
 *
 * Unsigned: restoring long division in radix 2^k, k quotient bits per trip from the top. After a trip
 * has taken n bits of a, R' = 2^k R + those bits has at most n bits, so it is compared with each
 * multiple j b (j < 2^k, all at once) on n bits only, with the flag [j b < 2^n] (a suffix AND of
 * ~(j b)) ANDed in: t_j = carry out of R' + ~(j b) + 1, & that flag. The t_j are a thermometer of the
 * digit. The new remainder is R' ^ (R' ^ (R' - j b)) for the digit j, and R' ^ (R' - j b) = ~(j b) ^ the
 * carries, so no sum bits are formed. b = 0 gives every t_j = 1 and R = a: CR §2's udiv 2^W - 1 and
 * urem a, with no special case.
 * Signed: magnitudes |x| = (x ^ s..s) + s, the unsigned division, then the result negated the same way
 * under sign(a) ^ sign(b) (sdiv) or sign(a) (srem). Every other CR §2 row follows from the unsigned
 * one: a / 0 is all ones, negated to +1 when a < 0; a rem 0 = |a| negated back to a; INT_MIN / -1 is
 * 2^(W-1) / 1 with equal signs, INT_MIN, remainder 0. */
#include <stdlib.h>
#include "cq_rt.h"
#include "kernels.h"

static const cq_bit one = { CQ_BIT_ONE, 0 }, zeros[CQ_RAIL_MAX_WIDTH];

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) abort();
    return p;
}

/* x & y: a classical operand folds to a pointer, no bit and no gate. */
static const cq_bit *and_(cq_tape *t, const cq_bit *x, const cq_bit *y) {
    if (!cq_bit_is_q(*x)) return x->kind ? y : x;
    if (!cq_bit_is_q(*y)) return y->kind ? x : y;
    cq_bit *r = cq_tape_bits(t, 1);
    cq_tape_ccx(t, x, y, r);
    return r;
}

/* x & ~y, folded like and_. */
static const cq_bit *andnot_(cq_tape *t, const cq_bit *x, const cq_bit *y) {
    if (!cq_bit_is_q(*y)) return y->kind ? zeros : x;
    if (!cq_bit_is_q(*x) && !x->kind) return x;
    cq_bit *r = cq_tape_bits(t, 1);
    cq_tape_cx(t, x, r);
    cq_tape_ccx(t, x, y, r);
    return r;
}

/* z[m] = AND of v[m..len-1] for m = 1..len, z[len] = 1: a Kogge-Stone suffix AND over bit pointers,
 * depth 2 log len. */
static void suffix_and(cq_tape *t, const cq_bit *v, uint32_t len, const cq_bit **z) {
    const cq_bit **y = xmalloc((len + 1) * sizeof *y);
    for (uint32_t m = 0; m < len; m++) z[m] = &v[m];
    z[len] = &one;
    for (uint32_t d = 1; d < len; d *= 2) {
        for (uint32_t par = 0; par < 2; par++)   /* blocks of d alternately: in one pass z[m] and z[m+d] would chain */
            for (uint32_t m = 1; m < len; m++) if (((m - 1) / d & 1) == par) y[m] = m + d < len ? and_(t, z[m], z[m + d]) : z[m];
        for (uint32_t m = 1; m < len; m++) z[m] = y[m];
    }
    free(y);
}

/* v copied onto the n fresh bits d[], by doubling: depth ceil(log2(n + 1)). */
static void spread(cq_tape *t, const cq_bit *v, cq_bit *const *d, uint32_t n) {
    for (uint32_t have = 0; have < n;) {
        uint32_t k = have + 1 < n - have ? have + 1 : n - have;
        for (uint32_t j = 0; j < k; j++) cq_tape_cx(t, j ? d[j - 1] : v, d[have + j]);
        have += k;
    }
}

#define KMAX 3                     /* radix 2^k, k <= KMAX */
#define JMAX ((1u << KMAX) - 1)

/* Records a / b (w bits each, unsigned, b = 0 as above) in radix 2^k: each trip takes k more bits of a
 * (the first trip the rest, (w - 1) % k + 1) and compares R' with every multiple j b, j < 2^k, in
 * parallel; the thermometer of those flags is the quotient digit, and its one-hot form selects
 * R' - j b. q[i] is quotient bit i. With rem, returns the remainder's w contiguous bits; else NULL and
 * the last trip stops at its quotient digit. */
static const cq_bit *udivrem(int kind, uint32_t k, cq_tape *t, const cq_bit *a, const cq_bit *b, uint32_t w, int rem, const cq_bit **q) {
    /* The odd multiples o b on E = w + k bits, each in a block with k low slots, so (o b) << s is the
     * view block + k - s: pos (slots 0) and nm = ~(o b) (slots 1). An even multiple is such a view. */
    uint32_t E = w + k, J = (1u << k) - 1;
    cq_bit *pos[JMAX + 1] = { 0 }, *nm[JMAX + 1] = { 0 };
    const cq_bit **z[JMAX + 1] = { 0 };
    for (uint32_t o = 1; o <= J; o += 2) {
        pos[o] = cq_tape_bits(t, E + k) + k;
        nm[o] = cq_tape_bits(t, E + k) + k;
        const cq_bit *v = b;
        if (o > 1) {                                    /* o b = (o - 1) b + b, (o - 1) b = (o' b) << s */
            uint32_t s = (uint32_t)__builtin_ctz(o - 1);
            v = cq_adder(kind, t, pos[(o - 1) >> s] - s, pos[1], 0, NULL, E, CQ_ADD_SUM).s;
        }
        for (uint32_t i = 0; i < k; i++) cq_tape_x(t, &nm[o][(int)i - (int)k]);
        for (uint32_t i = 0; i < E; i++) {
            cq_tape_x(t, &nm[o][i]);
            if (o > 1 || i < w) {
                if (J > 1) cq_tape_cx(t, &v[i], &pos[o][i]);
                cq_tape_cx(t, &v[i], &nm[o][i]);
            }
        }
        z[o] = xmalloc((E + 1) * sizeof *z[o]);
        suffix_and(t, nm[o], E, z[o]);
    }
    const cq_bit *nmj[JMAX + 1];                        /* ~(j b): an even j gets its own copy, so no two */
    for (uint32_t j = 1; j <= J; j++) {                 /* comparisons of a trip read one bit */
        uint32_t s = (uint32_t)__builtin_ctz(j);
        if (!s) { nmj[j] = nm[j]; continue; }
        cq_bit *v = cq_tape_bits(t, E);
        for (uint32_t i = 0; i < E; i++) cq_tape_cx(t, &nm[j >> s][(int)i - (int)s], &v[i]);
        nmj[j] = v;
    }

    uint32_t g = (w - 1) % k + 1, n = g;               /* this trip's new bits of a; bits taken so far */
    cq_bit *x = cq_tape_bits(t, n);                     /* R' = 2^g R + the next g bits of a */
    for (uint32_t i = 0; i < g; i++) cq_tape_cx(t, &a[w - g + i], &x[i]);
    for (;;) {
        uint32_t jn = (1u << g) - 1, gn = n == w ? 0 : k, i0 = w - n;
        int mux = n < w || rem;
        const cq_bit *tj[JMAX + 2], *zj[JMAX + 1];
        cq_bit *cp[JMAX + 1], *c[JMAX + 1], *dst[JMAX + 1];
        cq_bit *rn = mux ? cq_tape_bits(t, gn + n) : NULL;   /* the next R': the next gn bits of a, then R */
        for (uint32_t i = 0; i < gn; i++) cq_tape_cx(t, &a[i0 - gn + i], &rn[i]);
        for (uint32_t j = 1; j <= jn; j++) {
            uint32_t s = (uint32_t)__builtin_ctz(j);
            zj[j] = z[j >> s][n - s];                   /* [j b < 2^n] */
            cp[j] = j == 1 || (!cq_bit_is_q(*zj[j]) && !zj[j]->kind) ? x : cq_tape_bits(t, n);
        }
        for (uint32_t i = 0; i < n; i++) {             /* copies of R': one per comparison beyond the first, and R */
            uint32_t m = 0;
            for (uint32_t j = 2; j <= jn; j++) if (cp[j] != x) dst[m++] = &cp[j][i];
            if (mux) dst[m++] = &rn[gn + i];
            spread(t, &x[i], dst, m);
        }
        for (uint32_t j = 1; j <= jn; j++) {           /* t_j = [R' >= j b]: carry out of R' + ~(j b) + 1, and [j b < 2^n] */
            if (!cq_bit_is_q(*zj[j]) && !zj[j]->kind) { tj[j] = zj[j]; c[j] = NULL; continue; }
            c[j] = cq_adder(kind, t, cp[j], nmj[j], 0, &one, n, CQ_ADD_COUT).c;
            tj[j] = and_(t, &c[j][n], zj[j]);
        }
        tj[jn + 1] = zeros;
        for (uint32_t j = 1; mux && j <= jn; j++) {    /* R ^= [digit = j] (R' ^ (R' - j b)), that is ~(j b) ^ the carries */
            if (!c[j]) continue;
            const cq_bit *sj = andnot_(t, tj[j], tj[j + 1]), *f = cq_tape_fanout(t, sj, n - 1);
            for (uint32_t i = 0; i < n; i++) {
                cq_tape_cx(t, &nmj[j][i], &c[j][i]);
                cq_tape_ccx(t, i ? &f[i - 1] : sj, &c[j][i], &rn[gn + i]);
            }
        }
        for (uint32_t i = 0; i < g; i++) {             /* digit bit i: XOR of t_j over the multiples j of 2^i; */
            uint32_t j = 1u << i;                       /* emitted after the selection, which is on the critical path */
            if (2 * j > jn) { q[i0 + i] = tj[j]; continue; }
            cq_bit *r = cq_tape_bits(t, 1);
            for (; j <= jn; j += 1u << i) cq_tape_cx(t, tj[j], r);
            q[i0 + i] = r;
        }
        if (!mux) break;
        x = rn;
        if (n == w) break;
        n += k; g = k;
    }
    for (uint32_t o = 1; o <= J; o += 2) free(z[o]);
    return rem ? x : NULL;
}

/* ---- Reciprocal division (kmgy.34): Goldschmidt's iteration on the Dadda multiplier (cq_mul).
 * Normalise: s = clz(b) as the one-hot h_s (a suffix AND of ~b), B = b << s, A = a << s (shl_hot), so
 * d = B / 2^W is in [1/2, 1) and q = floor(A / B). Seed x0 = 2 - u (u = 2d - 1, B's low W-1 bits, so
 * x0 = 3 - 2d up to 2^-(W-1+g): the one's complement ~u with g ones appended) or 15/16 of it (one adder),
 * E = d x0 - 1 exactly as computed: |E| < 1/8 (p = 3 bits) or <= 1/16 + 2^-(W+g-2) (p = 4); p = 4 only
 * where it saves a squaring. Then 1/d = x0 (1 - E)(1 + E^2)(1 + E^4)... and k factors give exactly
 * (1 - E^(2^k)) / d, k least with p 2^k >= W + 1. E^(2^i) by repeated squaring (one product level each)
 * and the numerator chain M_0 = A x0 / 2^W, M_(i+1) = M_i f_i (f_0 = 1 - E, f_i = 1 + E^(2^i)) run side
 * by side, M_k ~ Q = a / b after k + 1 product levels; q~ = floor(M_k), P = q~ b, one adder level decides.
 * Fixed point: E and S_i ~ E^(2^i) with F = W + g fraction bits (eps = 2^-F), M with g, g = RG = 6, every
 * floor exact (cq_mul forms the columns below its window). E_c = E - [0, eps) (the product's fraction
 * bits, two's complement); f_0 = 1 + ~E_c = 1 - E_c - eps, relative error in (-(8/7) eps, 0]; S_1 =
 * floor(E_c^2), S_(i+1) = floor(S_i^2): |S_i - E^(2^i)| < 2 eps (1.25 eps, then e (2 E^(2^i) + e) + eps).
 * Bound: |M_k - Q| < Q |E|^(2^k) + Q (8/7 + 2 (k-1)) eps (factor errors; Q < 2^W, so 2^-g units) + (k+1)
 * (9/8)(33/32)^(k-1) 2^-g (the k + 1 floors scaled by the later factors). Q |E|^(2^k) < 2^W 2^-(p 2^k)
 * (1 + 2^-(W+g-6))^(2^k) < 0.52, and for k <= 7 (W <= 383) the 2^-g terms are < 24 / 64 < 0.38: |M_k - Q|
 * < 1, so q~ = floor(M_k) is q - 1, q or q + 1, and q~ < 2^W (M_k - Q < 0.2). Then P = q~ b < 2^(W+1),
 * r0 = a - P is in [-b, 2b): on W + 2 bits, r0 < 0 means q - 1 (r = r0 + b), r0 - b >= 0 means q + 1
 * (r = r0 - b), at most one correction, exact. b = 0: B's top bit is 0 (z = ~B[W-1]); P = 0, r0 = a >= 0,
 * the + 1 flag is masked by ~z, urem gives a and udiv the all-ones by a z term. r0 - b and r0 + b come
 * from carry-save sums of a, ~P and ~b or b, so they take one adder level after P, beside r0's. */
#define RG 6

/* The n bits p as contiguous bits: p[0] itself when they already are, else a CX copy. */
static const cq_bit *flat(cq_tape *t, const cq_bit **p, uint32_t n) {
    uint32_t i = 1;
    while (i < n && (uintptr_t)p[i] == (uintptr_t)p[0] + i * sizeof **p) i++;
    if (i >= n) return p[0];
    cq_bit *r = cq_tape_bits(t, n);
    for (i = 0; i < n; i++) cq_tape_cx(t, p[i], &r[i]);
    return r;
}

/* len fresh bits: v[i] ^ inv for i < n, inv above (the X first, so it folds on the classical 0). */
static cq_bit *copy_(cq_tape *t, const cq_bit *v, uint32_t n, uint32_t len, int inv) {
    cq_bit *r = cq_tape_bits(t, len);
    for (uint32_t i = 0; i < len; i++) {
        if (inv) cq_tape_x(t, &r[i]);
        if (i < n) cq_tape_cx(t, &v[i], &r[i]);
    }
    return r;
}

/* Bits lo .. lo+n-1 of x y (sgn: two's complement) as contiguous bits; p: n pointers of scratch. */
static const cq_bit *mulw(cq_tape *t, const cq_bit *x, uint32_t nx, const cq_bit *y, uint32_t ny, int sgn, uint32_t lo, uint32_t n, const cq_bit **p) {
    cq_mul(CQ_MUL_TREE, t, x, nx, y, ny, sgn, lo, n, p);
    return flat(t, p, n);
}

/* s + c = x + y + z on n bits, c[0] = 1 a spare +1: y ^ z and y z first, so x (late) waits on two gates. */
static void csa(cq_tape *t, const cq_bit *x, const cq_bit *y, const cq_bit *z, uint32_t n, cq_bit **s, cq_bit **c) {
    cq_bit *S = *s = cq_tape_bits(t, n), *C = *c = cq_tape_bits(t, n);
    cq_tape_x(t, &C[0]);
    for (uint32_t i = 0; i < n; i++) {
        cq_tape_cx(t, &y[i], &S[i]); cq_tape_cx(t, &z[i], &S[i]);
        if (i + 1 < n) cq_tape_ccx(t, &y[i], &z[i], &C[i + 1]);
    }
    for (uint32_t i = 0; i < n; i++) {             /* maj = y z ^ x (y ^ z) */
        if (i + 1 < n) cq_tape_ccx(t, &x[i], &S[i], &C[i + 1]);
        cq_tape_cx(t, &x[i], &S[i]);
    }
}

/* x << s on n fresh bits for the one-hot h_j = [s == j], j < nh: every term x_i h_j of a column below n
 * is one CCX on fan-out copies (each copy used once), and as at most one term of a column is 1, a CX tree
 * XORs it onto the result bit: depth about 2 log2 n, against a log2 n stage barrel of selects. */
static const cq_bit *shl_hot(cq_tape *t, const cq_bit *x, uint32_t nx, const cq_bit *const *h, uint32_t nh, uint32_t n) {
    cq_bit *r = cq_tape_bits(t, n), **fx = xmalloc(nx * sizeof *fx), **fh = xmalloc(nh * sizeof *fh), **l = xmalloc(nh * sizeof *l);
    uint32_t *ux = calloc(nx, sizeof *ux), *uh = calloc(nh, sizeof *uh);
    if (!ux || !uh) abort();
    for (uint32_t i = 0; i < nx; i++) fx[i] = cq_tape_fanout(t, &x[i], (nh < n - i ? nh : n - i) - 1);
    for (uint32_t j = 0; j < nh; j++) fh[j] = cq_tape_fanout(t, h[j], (nx < n - j ? nx : n - j) - 1);   /* nh <= n */
    for (uint32_t c = 0; c < n; c++) {
        uint32_t m = 0;
        for (uint32_t j = 0; j <= c && j < nh; j++) {
            uint32_t i = c - j;
            if (i >= nx) continue;
            l[m] = cq_tape_bits(t, 1);
            cq_tape_ccx(t, ux[i] ? &fx[i][ux[i] - 1] : &x[i], uh[j] ? &fh[j][uh[j] - 1] : h[j], l[m++]);
            ux[i]++; uh[j]++;
        }
        for (uint32_t d = 1; d < m; d *= 2)
            for (uint32_t e = 0; e + d < m; e += 2 * d) cq_tape_cx(t, l[e + d], l[e]);
        if (m) cq_tape_cx(t, l[0], &r[c]);
    }
    free(fx); free(fh); free(l); free(ux); free(uh);
    return r;
}

/* Records a / b (rem: a mod b), w bits each, unsigned, CR §2 for b = 0; returns the w result bits. */
static const cq_bit *recip(cq_tape *t, const cq_bit *a, const cq_bit *b, uint32_t w, int rem) {
    /* The seed: x0 = 3 - 2d (|E| <= 1/8, p = 3 bits) or 15/16 of it (|E| <= 1/16 + tiny, p = 4, one adder
     * more), whichever needs fewer squarings: k least with p 2^k >= W + 1. */
    uint32_t k3 = 1, k = 1, na = 2 * w - 1, F = w + RG, nm = w + 1 + RG, n2 = w + 2;
    while ((3u << k3) < w + 1) k3++;
    while ((4u << k) < w + 1) k++;
    uint32_t pb = k < k3 ? 4 : 3;
    if (pb == 3) k = k3;
    const cq_bit **p = xmalloc((3 * w + 2 * RG + 4) * sizeof *p), **z = xmalloc((w + 1) * sizeof *z), **h = xmalloc(w * sizeof *h);
    suffix_and(t, copy_(t, b, w, w, 1), w, z);                          /* z[m]: b_m .. b_(w-1) all 0 */
    for (uint32_t j = 0; j < w; j++) h[j] = and_(t, z[w - j], &b[w - 1 - j]);   /* [clz(b) == j] */
    const cq_bit *B = shl_hot(t, b, w, h, w, w), *A = shl_hot(t, a, w, h, w, na);
    /* nu = g ones, ~U (U = B's low w - 1 bits), a one: 2 - u - 2^-(W-1+g). x0 = nu or nu - (nu >> 4), the
     * shifted copy apart: an adder reading one bit at two positions would chain them. */
    cq_bit *nu = cq_tape_bits(t, RG + w);
    for (uint32_t i = 0; i < RG + w; i++) {
        cq_tape_x(t, &nu[i]);
        if (i >= RG && i + 1 < RG + w) cq_tape_cx(t, &B[i - RG], &nu[i]);
    }
    const cq_bit *x0 = pb == 3 ? nu : cq_adder(cq_adder_kind(RG + w), t, nu, copy_(t, nu + 4, RG + w - 4, RG + w, 0), 1, &one,
                                               RG + w, CQ_ADD_SUM).s;
    /* E = d x0 - 1, two's complement on F - 2 bits (|E| < 1/8): the fraction bits of the product B x0. */
    const cq_bit *E = mulw(t, B, w, x0, RG + w, 0, w - 1, F - 2, p), *S = E;
    const cq_bit *M = mulw(t, A, na, x0, RG + w, 0, na, nm, p);               /* M_0 = A x0 / 2^W */
    cq_bit *f = cq_tape_bits(t, F + 1);                                       /* f_0 = 1 + ~E = 1 - E - eps */
    for (uint32_t i = 0; i < F + 1; i++) {
        if (i < F) cq_tape_x(t, &f[i]);
        cq_tape_cx(t, &E[i < F - 2 ? i : F - 3], &f[i]);
    }
    for (uint32_t i = 1;; i++) {
        M = mulw(t, M, nm, f, F + 1, 0, F, nm, p);
        if (i == k) break;
        uint32_t ni = F + 1 - (pb << i), nx = i > 1 ? F + 1 - (pb << (i - 1)) : F - 2;   /* S_i < 2^-(p 2^i - 1) */
        S = mulw(t, S, nx, S, nx, i == 1, F, ni, p);
        f = copy_(t, S, ni, F + 1, 0);
        cq_tape_x(t, &f[F]);                            /* f_i = 1 + S_i */
    }
    const cq_bit *q = M + RG;                           /* q~ = floor(M_k), w bits */
    /* r0 = a - P, rm = a - P - b, rp = a - P + b on n2 bits; the flags r0 < 0 and rm >= 0 (b != 0). */
    uint32_t np = w + 1 < 2 * w ? w + 1 : 2 * w;
    const cq_bit *P = mulw(t, q, w, b, w, 0, 0, np, p);
    cq_bit *a2 = copy_(t, a, w, n2, 0), *bz = copy_(t, b, w, n2, rem ? 0 : 1), *nP = copy_(t, P, np, n2, 1), *s, *c;
    const cq_bit *r0 = cq_adder(cq_adder_kind(n2), t, a2, nP, 0, &one, n2, CQ_ADD_SUM).s, *rp = NULL;
    if (rem) {                                          /* bz is b: rp = s + c */
        csa(t, nP, a2, bz, n2, &s, &c);
        rp = cq_adder(cq_adder_kind(n2), t, s, c, 0, NULL, n2, CQ_ADD_SUM).s;
        bz = copy_(t, b, w, n2, 1);
    }
    csa(t, nP, a2, bz, n2, &s, &c);                     /* bz is ~b: rm = s + c + 1 */
    const cq_bit *rm = cq_adder(cq_adder_kind(n2), t, s, c, 0, &one, n2, CQ_ADD_SUM).s;
    const cq_bit *neg = &r0[n2 - 1], *pos = andnot_(t, &B[w - 1], &rm[n2 - 1]);
    /* The result: v0 ^ [neg] (v0 ^ xm) ^ [pos] (v0 ^ xp), and for udiv ^ [b = 0] ~q~. */
    const cq_bit *v0 = rem ? r0 : q, *xm = rp, *xp = rm;
    if (!rem) {
        xm = cq_adder(cq_adder_kind(w), t, q, zeros, 1, NULL, w, CQ_ADD_SUM).s;   /* q~ - 1 */
        xp = cq_adder(cq_adder_kind(w), t, q, zeros, 0, &one, w, CQ_ADD_SUM).s;   /* q~ + 1 */
    }
    cq_bit *dm = copy_(t, v0, w, w, 0), *dp = copy_(t, v0, w, w, 0), *res = copy_(t, v0, w, w, 0);
    for (uint32_t i = 0; i < w; i++) { cq_tape_cx(t, &xm[i], &dm[i]); cq_tape_cx(t, &xp[i], &dp[i]); }
    if (!rem) {
        cq_bit *zb = copy_(t, &B[w - 1], 1, 1, 1), *nq = copy_(t, q, w, w, 1);
        const cq_bit *fz = cq_tape_fanout(t, zb, w - 1);
        for (uint32_t i = 0; i < w; i++) cq_tape_ccx(t, i ? &fz[i - 1] : zb, &nq[i], &res[i]);
    }
    const cq_bit *fn = cq_tape_fanout(t, neg, w - 1), *fp = cq_tape_fanout(t, pos, w - 1);
    for (uint32_t i = 0; i < w; i++) cq_tape_ccx(t, i ? &fn[i - 1] : neg, &dm[i], &res[i]);
    for (uint32_t i = 0; i < w; i++) cq_tape_ccx(t, i ? &fp[i - 1] : pos, &dp[i], &res[i]);
    free(p); free(z); free(h);
    return res;
}

/* Records (x ^ s..s) + s for w bit pointers x, f the w - 1 copies of s: x negated when s. */
static const cq_bit *cneg(int kind, cq_tape *t, const cq_bit *const *x, const cq_bit *s, const cq_bit *f, uint32_t w) {
    cq_bit *v = cq_tape_bits(t, w);
    for (uint32_t k = 0; k < w; k++) { cq_tape_cx(t, x[k], &v[k]); cq_tape_cx(t, k ? &f[k - 1] : s, &v[k]); }
    return cq_adder(kind, t, v, zeros, 0, s, w, CQ_ADD_SUM).s;
}

enum { UDIV, UREM, SDIV, SREM };

static void divrem(int op, int kind, uint32_t k, int32_t o, const int32_t *args, uint32_t w) {
    cq_bit *ob = cq_rail_bits(o);
    const cq_bit *a = cq_rail_bits(args[0]), *b = cq_rail_bits(args[1]);
    int rem = op == UREM || op == SREM;
    const cq_bit **p = xmalloc(w * sizeof *p), **q = xmalloc(w * sizeof *q), *r;
    cq_tape t = { 0 };
    if (op >= SDIV) {
        const cq_bit *sa = &a[w - 1], *sb = &b[w - 1], *s = sa;
        const cq_bit *fa = cq_tape_fanout(&t, sa, w - 1), *fb = cq_tape_fanout(&t, sb, w - 1), *fs = fa;
        if (op == SDIV) {
            cq_bit *x = cq_tape_bits(&t, 1);
            cq_tape_cx(&t, sa, x); cq_tape_cx(&t, sb, x);
            s = x; fs = cq_tape_fanout(&t, x, w - 1);
        }
        for (uint32_t k = 0; k < w; k++) p[k] = &a[k];
        a = cneg(kind, &t, p, sa, fa, w);
        for (uint32_t k = 0; k < w; k++) p[k] = &b[k];
        b = cneg(kind, &t, p, sb, fb, w);
        r = k ? udivrem(kind, k, &t, a, b, w, rem, q) : recip(&t, a, b, w, rem);
        if (r) for (uint32_t k = 0; k < w; k++) q[k] = &r[k];
        r = cneg(kind, &t, q, s, fs, w);
        for (uint32_t k = 0; k < w; k++) q[k] = &r[k];
    } else if ((r = k ? udivrem(kind, k, &t, a, b, w, rem, q) : recip(&t, a, b, w, rem)))
        for (uint32_t k = 0; k < w; k++) q[k] = &r[k];
    for (uint32_t k = 0; k < w; k++) cq_cx(q[k], &ob[k]);
    cq_tape_undo(&t);
    free(p); free(q);
}

#define DIV_K_(name, OP) \
    void cq_k_##name##_ripple(int32_t o, const int32_t *a, uint32_t w) { divrem(OP, CQ_ADDER_RIPPLE, 1, o, a, w); } \
    void cq_k_##name##_lookahead(int32_t o, const int32_t *a, uint32_t w) { divrem(OP, CQ_ADDER_LOOKAHEAD, 1, o, a, w); } \
    void cq_k_##name##_r4(int32_t o, const int32_t *a, uint32_t w) { divrem(OP, CQ_ADDER_LOOKAHEAD, 2, o, a, w); } \
    void cq_k_##name##_r8(int32_t o, const int32_t *a, uint32_t w) { divrem(OP, CQ_ADDER_LOOKAHEAD, 3, o, a, w); } \
    void cq_k_##name##_recip(int32_t o, const int32_t *a, uint32_t w) { divrem(OP, CQ_ADDER_LOOKAHEAD, 0, o, a, w); }
DIV_K_(udiv, UDIV)
DIV_K_(urem, UREM)
DIV_K_(sdiv, SDIV)
DIV_K_(srem, SREM)
