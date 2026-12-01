/* Depth-table measurement; see depth.h. */
#include <string.h>
#include "depth.h"
#include "cq_replay.h"
#include "../src/angle_k.h"

#define REGEN "cmake --build <build> --target depth_tables"

/* ---- Reference functions, one per registry operation (test code, so not in the runtime). */
static hx_val parity_ref(const hx_val *a, uint32_t w) {
    (void)w;
    uint64_t x = 0;
    for (uint32_t k = 0; k < CQ_LIMBS; k++) x ^= a[0].l[k];
    return (hx_val){ { (uint64_t)__builtin_parityll(x) } };
}
static int bit(const hx_val *a, uint32_t i) { return (int)(a->l[i / 64] >> (i % 64) & 1); }
static hx_val bswap_ref(const hx_val *a, uint32_t w) {
    hx_val r = { { 0 } };
    for (uint32_t i = 0; i < w; i++) r.l[i / 64] |= (uint64_t)bit(a, (w / 8 - 1 - i / 8) * 8 + i % 8) << (i % 64);
    return r;
}
static hx_val bitreverse_ref(const hx_val *a, uint32_t w) {
    hx_val r = { { 0 } };
    for (uint32_t i = 0; i < w; i++) r.l[i / 64] |= (uint64_t)bit(a, w - 1 - i) << (i % 64);
    return r;
}
/* Casts: the operand width of the current run is depth_from (depth.h). */
uint32_t depth_from;
static hx_val zext_ref(const hx_val *a, uint32_t w) { (void)w; return a[0]; }   /* the harness masks to the result width */
static hx_val sext_ref(const hx_val *a, uint32_t w) {
    hx_val r = a[0];
    if (bit(a, depth_from - 1)) for (uint32_t i = depth_from; i < w; i++) r.l[i / 64] |= 1ull << (i % 64);
    return r;
}
/* x = a + b (sub: a + ~b + 1) on w + 1 bits; bit w is the carry, signed overflow is
 * sign(a) == sign(b') != sign(x). */
static hx_val arith_ref(const hx_val *a, uint32_t w, int sub, int what) {
    hx_val x, b = sub ? hx_xor(a[1], hx_ones(w)) : a[1];
    unsigned c = (unsigned)sub;
    for (uint32_t k = 0; k < CQ_LIMBS; k++) {
        unsigned __int128 t = (unsigned __int128)a[0].l[k] + b.l[k] + c;
        x.l[k] = (uint64_t)t;
        c = (unsigned)(t >> 64);
    }
    int carry = bit(&x, w), sa = bit(a, w - 1), ov = sa == bit(&b, w - 1) && bit(&x, w - 1) != sa;
    hx_val zero = { { 0 } }, smax = hx_ones(w - 1), smin = hx_xor(hx_ones(w), smax);
    switch (what) {
    case 0: return x;
    case 1: return (hx_val){ { (uint64_t)(sub ? !carry : carry) } };
    case 2: return (hx_val){ { (uint64_t)ov } };
    case 3: return sub ? (carry ? x : zero) : (carry ? hx_ones(w) : x);
    default: return ov ? (sa ? smin : smax) : x;
    }
}
#define ARITH_REF_(name, sub, what) static hx_val name##_ref(const hx_val *a, uint32_t w) { return arith_ref(a, w, sub, what); }
ARITH_REF_(add, 0, 0) ARITH_REF_(sub, 1, 0)
ARITH_REF_(uadd_overflow, 0, 1) ARITH_REF_(usub_overflow, 1, 1) ARITH_REF_(sadd_overflow, 0, 2) ARITH_REF_(ssub_overflow, 1, 2)
ARITH_REF_(uadd_sat, 0, 3) ARITH_REF_(usub_sat, 1, 3) ARITH_REF_(sadd_sat, 0, 4) ARITH_REF_(ssub_sat, 1, 4)

/* Bitwise; shifts by r = k mod W (CR §2) as funnels of the 2W-bit hi:lo. */
static hx_val and_ref(const hx_val *a, uint32_t w) { (void)w; return hx_and(a[0], a[1]); }
static hx_val xor_ref(const hx_val *a, uint32_t w) { (void)w; return hx_xor(a[0], a[1]); }
static hx_val or_ref(const hx_val *a, uint32_t w) { (void)w; return hx_xor(hx_xor(a[0], a[1]), hx_and(a[0], a[1])); }
static hx_val funnel_ref(hx_val hi, hx_val lo, const hx_val *k, uint32_t w, int left) {
    uint32_t r = 0;
    for (uint32_t i = w; i--;) r = (2 * r + (uint32_t)bit(k, i)) % w;
    hx_val o = { { 0 } };
    for (uint32_t i = 0; i < w; i++) {
        uint32_t j = left ? w + i - r : i + r;
        if (j < w ? bit(&lo, j) : bit(&hi, j - w)) o.l[i / 64] |= 1ull << (i % 64);
    }
    return o;
}
static const hx_val zero_;
static hx_val shl_ref(const hx_val *a, uint32_t w) { return funnel_ref(a[0], zero_, &a[1], w, 1); }
static hx_val lshr_ref(const hx_val *a, uint32_t w) { return funnel_ref(zero_, a[0], &a[1], w, 0); }
static hx_val ashr_ref(const hx_val *a, uint32_t w) { return funnel_ref(bit(&a[0], w - 1) ? hx_ones(w) : zero_, a[0], &a[1], w, 0); }
static hx_val fshl_ref(const hx_val *a, uint32_t w) { return funnel_ref(a[0], a[1], &a[2], w, 1); }
static hx_val fshr_ref(const hx_val *a, uint32_t w) { return funnel_ref(a[0], a[1], &a[2], w, 0); }

/* Divide and remainder: CR §2's rows. Bit-serial long division of magnitudes; -x = ~x + 1. */
static hx_val neg_(hx_val x, uint32_t w) {
    x = hx_xor(x, hx_ones(w));
    for (uint32_t k = 0; k < CQ_LIMBS && !++x.l[k]; k++) {}
    return hx_mask(x, w);
}
static hx_val divrem_ref(const hx_val *a, uint32_t w, int sgn, int rem) {
    int na = sgn && bit(&a[0], w - 1), nb = sgn && bit(&a[1], w - 1);
    hx_val x = na ? neg_(a[0], w) : a[0], y = nb ? neg_(a[1], w) : a[1], q = { { 0 } }, r = { { 0 } };
    if (hx_eq(y, zero_)) q = hx_ones(w), r = x;                       /* b = 0: 2^W - 1 and a (magnitudes) */
    else for (uint32_t i = w; i--;) {                                  /* r < y < 2^w, so 2r + 1 < 2^(w+1) fits */
        for (uint32_t k = CQ_LIMBS; k--;) r.l[k] = r.l[k] << 1 | (k ? r.l[k - 1] >> 63 : 0);
        r.l[0] |= (uint64_t)bit(&x, i);
        int ge = 1;
        for (uint32_t k = CQ_LIMBS; k--;) if (r.l[k] != y.l[k]) { ge = r.l[k] > y.l[k]; break; }
        if (ge) { hx_val ny = neg_(y, w + 1); unsigned c = 0;
            for (uint32_t k = 0; k < CQ_LIMBS; k++) { unsigned __int128 s = (unsigned __int128)r.l[k] + ny.l[k] + c; r.l[k] = (uint64_t)s; c = (unsigned)(s >> 64); }
            r = hx_mask(r, w); q.l[i / 64] |= 1ull << (i % 64); }
    }
    return rem ? (na ? neg_(r, w) : r) : (na != nb ? neg_(q, w) : q);   /* INT_MIN / -1: 2^(W-1), unnegated */
}
static hx_val udiv_ref(const hx_val *a, uint32_t w) { return divrem_ref(a, w, 0, 0); }
static hx_val urem_ref(const hx_val *a, uint32_t w) { return divrem_ref(a, w, 0, 1); }
static hx_val sdiv_ref(const hx_val *a, uint32_t w) { return divrem_ref(a, w, 1, 0); }
static hx_val srem_ref(const hx_val *a, uint32_t w) { return divrem_ref(a, w, 1, 1); }

/* Bit counts; ctlz(0) = cttz(0) = W (CR §2). */
static hx_val ctpop_ref(const hx_val *a, uint32_t w) { uint64_t c = 0; for (uint32_t i = 0; i < w; i++) c += (uint64_t)bit(a, i); return (hx_val){ { c } }; }
static hx_val ctlz_ref(const hx_val *a, uint32_t w) { uint64_t c = 0; while (c < w && !bit(a, w - 1 - (uint32_t)c)) c++; return (hx_val){ { c } }; }
static hx_val cttz_ref(const hx_val *a, uint32_t w) { uint64_t c = 0; while (c < w && !bit(a, (uint32_t)c)) c++; return (hx_val){ { c } }; }

/* Multiply: the exact 2W-bit product of the magnitudes (schoolbook on limbs); signed overflow by
 * the magnitude against 2^(W-1). */
static void mag_mul(const hx_val *a, uint32_t w, int sgn, uint64_t p[8], int *neg) {
    hx_val x[2];
    *neg = 0;
    for (int j = 0; j < 2; j++) {
        int s = sgn && bit(&a[j], w - 1);
        x[j] = s ? hx_mask(hx_xor(a[j], hx_ones(w)), w) : a[j];
        for (uint32_t k = 0; s && k < CQ_LIMBS && !++x[j].l[k]; k++) {}
        x[j] = hx_mask(x[j], w);
        *neg ^= s;
    }
    memset(p, 0, 8 * sizeof *p);
    for (uint32_t i = 0; i < CQ_LIMBS; i++) {
        unsigned __int128 c = 0;
        for (uint32_t j = 0; j < CQ_LIMBS; j++) { c += (unsigned __int128)x[0].l[i] * x[1].l[j] + p[i + j]; p[i + j] = (uint64_t)c; c >>= 64; }
        p[i + CQ_LIMBS] = (uint64_t)c;
    }
}
static int pbit(const uint64_t *p, uint32_t i) { return (int)(p[i / 64] >> (i % 64) & 1); }
static hx_val mul_ref(const hx_val *a, uint32_t w) {
    uint64_t p[8]; int neg;
    mag_mul(a, w, 0, p, &neg);
    hx_val r; memcpy(r.l, p, sizeof r.l);
    return r;
}
static hx_val umul_overflow_ref(const hx_val *a, uint32_t w) {
    uint64_t p[8]; int neg, o = 0;
    mag_mul(a, w, 0, p, &neg);
    for (uint32_t i = w; i < 2 * w; i++) o |= pbit(p, i);
    return (hx_val){ { (uint64_t)o } };
}
static hx_val smul_overflow_ref(const hx_val *a, uint32_t w) {
    uint64_t p[8]; int neg, hi = 0, lo = 0;
    mag_mul(a, w, 1, p, &neg);
    for (uint32_t i = w; i < 2 * w; i++) hi |= pbit(p, i);
    for (uint32_t i = 0; i + 1 < w; i++) lo |= pbit(p, i);
    int ge = hi || pbit(p, w - 1), gt = hi || (pbit(p, w - 1) && lo);   /* |p| >= 2^(W-1), |p| > 2^(W-1) */
    return (hx_val){ { (uint64_t)(neg ? gt : ge) } };
}

/* Compares on limbs from the top; signed by biasing the sign bit. */
static int lt_ref(const hx_val *a, uint32_t w, int sgn) {
    hx_val x = a[0], y = a[1];
    if (sgn) { x.l[(w - 1) / 64] ^= 1ull << ((w - 1) % 64); y.l[(w - 1) / 64] ^= 1ull << ((w - 1) % 64); }
    for (uint32_t k = CQ_LIMBS; k--;) if (x.l[k] != y.l[k]) return x.l[k] < y.l[k];
    return 0;
}
#define ICMP_REF_(p, base, swap, neg) static hx_val icmp_##p##_ref(const hx_val *a, uint32_t w) { \
    const hx_val v[2] = { a[swap], a[!swap] }; \
    return (hx_val){ { (uint64_t)((base == CQ_CMP_EQ ? hx_eq(v[0], v[1]) : lt_ref(v, w, base == CQ_CMP_SLT)) ^ neg) } }; }
CQ_ICMP_PREDS(ICMP_REF_)
static hx_val select_ref(const hx_val *a, uint32_t w) { (void)w; return a[0].l[0] & 1 ? a[1] : a[2]; }
#define MINMAX_REF_(name, base, max) static hx_val name##_ref(const hx_val *a, uint32_t w) { \
    return a[lt_ref(a, w, base == CQ_CMP_SLT) == max]; }
CQ_MINMAX_OPS(MINMAX_REF_)
static hx_val abs_ref(const hx_val *a, uint32_t w) {
    if (!bit(a, w - 1)) return a[0];
    hx_val r = hx_xor(a[0], hx_ones(w));
    for (uint32_t k = 0; k < CQ_LIMBS && !++r.l[k]; k++) {}
    return r;
}

/* The angle ladder: the host k(a), itself checked against tests/ref/k_vectors.txt (tests/test_rot.c). */
static hx_val angle_k_ref(const hx_val *a, uint32_t w) { (void)w; return hx_of_u128(cq_angle_k(a[0].l[0], 2)); }

/* The in-place adds change o: the harness wants o0 ^ ref, so ref = o0 ^ (o0 + x), o0 from hx_o0. */
static hx_val inplace_ref(hx_val x, unsigned c) {
    hx_val r;
    for (uint32_t k = 0; k < CQ_LIMBS; k++) {
        unsigned __int128 t = (unsigned __int128)hx_o0.l[k] + x.l[k] + c;
        r.l[k] = (uint64_t)t;
        c = (unsigned)(t >> 64);
    }
    return hx_xor(hx_o0, r);
}
static hx_val add_inplace_ref(const hx_val *a, uint32_t w) { (void)w; return inplace_ref(a[0], 0); }
static hx_val sub_inplace_ref(const hx_val *a, uint32_t w) { return inplace_ref(hx_xor(a[0], hx_ones(w)), 1); }
static hx_val addc_inplace_ref(const hx_val *a, uint32_t w) { (void)a; return inplace_ref(hx_ones(w), 0); }
static int inplace(int op) { return op == CQ_KOP_ADD_INPLACE || op == CQ_KOP_SUB_INPLACE || op == CQ_KOP_ADDC_INPLACE; }

static const hx_ref_fn ref_of[CQ_KOP_COUNT] = {
    [CQ_KOP_ADD_INPLACE] = add_inplace_ref, [CQ_KOP_SUB_INPLACE] = sub_inplace_ref, [CQ_KOP_ADDC_INPLACE] = addc_inplace_ref,
    [CQ_KOP_ANGLE_K] = angle_k_ref,
#define ICMP_REF_OF_(p, base, swap, neg) [CQ_KOP_ICMP_##p] = icmp_##p##_ref,
    CQ_ICMP_PREDS(ICMP_REF_OF_)
    [CQ_KOP_SELECT] = select_ref, [CQ_KOP_ABS] = abs_ref,
#define MINMAX_REF_OF_(name, base, max) [CQ_KOP_##name] = name##_ref,
    CQ_MINMAX_OPS(MINMAX_REF_OF_)
    [CQ_KOP_MUL] = mul_ref, [CQ_KOP_UMUL_OVERFLOW] = umul_overflow_ref, [CQ_KOP_SMUL_OVERFLOW] = smul_overflow_ref,
    [CQ_KOP_CTPOP] = ctpop_ref, [CQ_KOP_CTLZ] = ctlz_ref, [CQ_KOP_CTTZ] = cttz_ref,
    [CQ_KOP_AND] = and_ref, [CQ_KOP_OR] = or_ref, [CQ_KOP_XOR] = xor_ref,
    [CQ_KOP_SHL] = shl_ref, [CQ_KOP_LSHR] = lshr_ref, [CQ_KOP_ASHR] = ashr_ref,
    [CQ_KOP_FSHL] = fshl_ref, [CQ_KOP_FSHR] = fshr_ref,
    [CQ_KOP_DIV_udiv] = udiv_ref, [CQ_KOP_DIV_urem] = urem_ref, [CQ_KOP_DIV_sdiv] = sdiv_ref, [CQ_KOP_DIV_srem] = srem_ref,
#define ARITH_REF_OF_(name, comm, ow) [CQ_KOP_ARITH_##name] = name##_ref,
    CQ_ARITH_OPS(ARITH_REF_OF_)
    [CQ_KOP_PARITY] = parity_ref,
    [CQ_KOP_BSWAP] = bswap_ref,
    [CQ_KOP_BITREVERSE] = bitreverse_ref,
    [CQ_KOP_ZEXT] = zext_ref,
    [CQ_KOP_SEXT] = sext_ref,
    [CQ_KOP_TRUNC] = zext_ref,
};

static int better(const hx_stats *a, const hx_stats *b) {   /* strict: ties keep the earlier one */
    if (cq_rank == CQ_RANK_QEC && a->t_ops != b->t_ops) return a->t_ops < b->t_ops;
    if (cq_rank == CQ_RANK_QEC && a->t_chain != b->t_chain) return a->t_chain < b->t_chain;
    if (a->depth != b->depth) return a->depth < b->depth;
    if (a->qubits != b->qubits) return a->qubits < b->qubits;
    return a->gates < b->gates;
}

int depth_measure(const cq_kernel_op *op, hx_ref_fn ref, depth_cell cell[][CQ_NWIDTHS], uint8_t *choice) {
    if (op->ncand < 1 || op->ncand > DEPTH_MAX_CAND) {
        fprintf(stderr, "depth: %s: %d candidates (1..%d)\n", op->name, op->ncand, DEPTH_MAX_CAND);
        return -1;
    }
    int rc = 0;
    for (int wi = 0; wi < CQ_NWIDTHS; wi++) {
        int best = -1;
        choice[wi] = 0;
        if (!cq_kernel_has_width(op, cq_kernel_widths[wi])) continue;   /* the op does not exist here */
        for (int c = 0; c < op->ncand; c++) {
            const cq_kernel *k = &op->cand[c];
            hx_op h = { op->name, op->nargs, op->out_width, k->emit, k->unc ? k->unc : k->emit, ref };
            depth_cell *d = &cell[c][wi];
            if (op->width_step >= CQ_STEP_FROM_ABOVE) {   /* every operand width FROM on the other side of w: worst case of each cost */
                d->ok = 1;
                hx_max_samples = 100;   /* per operand width; a cell has up to CQ_NWIDTHS - 1 of them */
                d->st = (hx_stats){ 0 };
                for (int fi = 0; fi < CQ_NWIDTHS; fi++) {
                    if (op->width_step == CQ_STEP_FROM_BELOW ? fi >= wi : fi <= wi) continue;
                    hx_stats s = { 0 };
                    uint32_t aw[HX_MAX_ARGS] = { depth_from = cq_kernel_widths[fi] };
                    d->ok = d->ok && hx_run_w(&h, cq_kernel_widths[wi], aw, HX_NOABORT, &s) == HX_OK;
                    if (s.gates > d->st.gates) d->st.gates = s.gates;
                    if (s.depth > d->st.depth) d->st.depth = s.depth;
                    if (s.qubits > d->st.qubits) d->st.qubits = s.qubits;
                    if (s.t_ops > d->st.t_ops) d->st.t_ops = s.t_ops;
                    if (s.t_chain > d->st.t_chain) d->st.t_chain = s.t_chain;
                    if (s.t_wide > d->st.t_wide) d->st.t_wide = s.t_wide;
                }
                hx_max_samples = 0;
            } else {
                /* Cost does not depend on the values (all operands are qubits); the samples only verify the candidate: 100 cover every edge pair first. */
                hx_max_samples = op->samples && op->samples < 100 ? op->samples : 100;
                const uint32_t cond[HX_MAX_ARGS] = { 1 };   /* select's condition is i1 */
                d->ok = hx_run_w(&h, cq_kernel_widths[wi], op == &cq_kernel_ops[CQ_KOP_SELECT] ? cond : NULL,
                                 HX_NOABORT, &d->st) == HX_OK;
                hx_max_samples = 0;
            }
            if (d->ok && (best < 0 || better(&d->st, &cell[best][wi].st))) best = c;
        }
        if (best < 0) {
            fprintf(stderr, "depth: %s at i%u: no valid candidate\n", op->name, cq_kernel_widths[wi]);
            rc = -1;
            best = 0;
        }
        choice[wi] = (uint8_t)best;
    }
    return rc;
}

/* One "| width | candidates |" table: cells by fmt, the shipped one bold. */
static void table(FILE *md, const cq_kernel_op *o, depth_cell cell[][CQ_NWIDTHS], const uint8_t *choice, int qec) {
    fprintf(md, "| width |");
    for (int c = 0; c < o->ncand; c++) fprintf(md, " %s |", o->cand[c].name);
    fprintf(md, "\n|---|");
    for (int c = 0; c < o->ncand; c++) fprintf(md, "---|");
    fprintf(md, "\n");
    for (int wi = 0; wi < CQ_NWIDTHS; wi++) {
        if (!cq_kernel_has_width(o, cq_kernel_widths[wi])) continue;   /* no row: the op does not exist at this width */
        fprintf(md, "| i%u |", cq_kernel_widths[wi]);
        for (int c = 0; c < o->ncand; c++) {
            const depth_cell *d = &cell[c][wi];
            const char *b = c == choice[wi] ? "**" : "";
            if (!d->ok) fprintf(md, " FAIL |");
            else if (qec) fprintf(md, " %s%llu / %u / %u%s |", b, (unsigned long long)d->st.t_ops, d->st.t_chain, 2 * d->st.t_wide, b);
            else fprintf(md, " %s%u / %llu / %u%s |", b, d->st.depth, (unsigned long long)d->st.gates, d->st.qubits, b);
        }
        fprintf(md, "\n");
    }
}

static int ends(const char *s, const char *tail) {
    size_t n = strlen(s), m = strlen(tail);
    return n >= m && !strcmp(s + n - m, tail);
}

int depth_generate(FILE *cf, FILE *md, uint8_t choices[CQ_RANKS][CQ_KOP_COUNT][CQ_NWIDTHS]) {
    static depth_cell cell[CQ_RANKS][DEPTH_MAX_CAND][CQ_NWIDTHS];
    static uint8_t choice[CQ_RANKS][CQ_KOP_COUNT][CQ_NWIDTHS];
    int rc = 0, rank0 = cq_rank;
    fprintf(md, "# Depth tables\n\n"
                "Generated by `tools/depth_table` from `src/kernels/registry.c`; do not edit. "
                "Regenerate this file and `src/kernels/kernel_choice.c` with `" REGEN "`; "
                "the `depth` test fails while either is stale.\n\n"
                "**How to add a candidate:** write `void k(int32_t o, const int32_t *args, uint32_t w)` "
                "(o ^= f(args)) in `src/kernels/`, declare it in `kernels.h`, add "
                "`{ \"name\", k, NULL, \"source\" }` to its operation's list in `registry.c`, regenerate. "
                "A new operation also needs one enum line in `kernels.h`, one entry in `cq_kernel_ops`, "
                "and its reference function in `tools/depth.c`.\n\n"
                "Rule (NORTH_STAR, Depth first): per (operation, width) the least depth ships; ties go to "
                "fewer qubits, then fewer gates, then registration order. Cells are "
                "depth / gates / qubits of the operation alone, all operands forced to qubits, from the "
                "replay backend through the sampled harness (`hx_run`); **bold** is shipped; FAIL failed its "
                "sampled check and is never shipped.\n\n"
                "**QEC ranking** (build option `-DCQ_RANK=qec`; the default is `depth`). On the surface-code "
                "executor `libqec_qir.a` cost follows the T-consuming operations (`ccx` and `and__body`, 4 T states "
                "each; `and__adj` takes none), not the gate layers; figures of the QEC side, not measured here. "
                "So a second table per operation that has such operations: T-consuming operations / T layers / "
                "factories, and the fewest T-consuming operations ship; ties go to fewer T layers, then the depth "
                "rule above. Only `add` and the in-place adds of ABI §1.15 (`add_inplace`, `sub_inplace`, `addc_inplace`) "
                "are measured this way (the other operations are too expensive to measure "
                "twice): every other operation's QEC choice is derived, not measured: its candidate named after "
                "add's QEC choice at that width where it has one (`ripple_and`, `restoring_ripple_and`), else its "
                "depth choice; the kernels that call the shipped adder (mul, bit counting, the angle ladder) take "
                "add's QEC choice through it. Measured with the build that ranking gives: "
                "every Toffoli a temporary AND (on its fresh target, or on a work bit and one CX), and bit-sliced "
                "qubit indices (`src/emit.c`). T layers: each T-consuming operation as early as its qubits allow, "
                "a `ccx` never beside another `ccx`, an `and__body` beside another only when their index stretches "
                "are disjoint, at most %d in a layer. Factories is the assumption behind the T-layer count: twice "
                "the widest layer of `and__body` (the library accepts at most %d). A model derived from the QEC "
                "side's rules, not a tick count.\n", CQ_REPLAY_T_WIDE, 2 * CQ_REPLAY_T_WIDE);
    const cq_kernel_op *add = &cq_kernel_ops[CQ_KOP_ADD];
    cq_rank_set(CQ_RANK_QEC);   /* add under the QEC rank; its kernels name their adder, so no table is read */
    cq_replay_t_track(1);
    if (depth_measure(add, ref_of[CQ_KOP_ADD], cell[CQ_RANK_QEC], choice[CQ_RANK_QEC][CQ_KOP_ADD])) rc = -1;
    cq_replay_t_track(0);
    cq_rank_set(CQ_RANK_DEPTH);
    for (int op = 0; op < CQ_KOP_COUNT; op++) {
        const cq_kernel_op *o = &cq_kernel_ops[op];
        if (!ref_of[op]) { fprintf(stderr, "depth: %s has no reference in tools/depth.c\n", o->name); rc = -1; }
        else if (memset(cell[CQ_RANK_DEPTH], 0, sizeof cell[CQ_RANK_DEPTH]), depth_measure(o, ref_of[op], cell[CQ_RANK_DEPTH], choice[CQ_RANK_DEPTH][op])) rc = -1;
        if (!rc && inplace(op)) {   /* measured under the QEC rank too, as add was above (its table is printed by now) */
            cq_rank_set(CQ_RANK_QEC);
            cq_replay_t_track(1);
            memset(cell[CQ_RANK_QEC], 0, sizeof cell[CQ_RANK_QEC]);
            if (depth_measure(o, ref_of[op], cell[CQ_RANK_QEC], choice[CQ_RANK_QEC][op])) rc = -1;
            cq_replay_t_track(0);
            cq_rank_set(CQ_RANK_DEPTH);
        }
        if (rc) continue;
        for (int wi = 0; o != add && !inplace(op) && wi < CQ_NWIDTHS; wi++) {   /* derived: the candidate named after add's QEC choice */
            const char *name = add->cand[choice[CQ_RANK_QEC][CQ_KOP_ADD][wi]].name;
            int c = 0;   /* its name, or a name that ends in it (restoring_ripple_and) */
            while (c < o->ncand && !(ends(o->cand[c].name, name) && cell[CQ_RANK_DEPTH][c][wi].ok)) c++;
            choice[CQ_RANK_QEC][op][wi] = c < o->ncand ? (uint8_t)c : choice[CQ_RANK_DEPTH][op][wi];
        }
        fprintf(md, "\n## %s\n\n%s\n\n", o->name, o->what);
        table(md, o, cell[CQ_RANK_DEPTH], choice[CQ_RANK_DEPTH][op], 0);
        if (o == add || inplace(op)) {
            fprintf(md, "\nQEC ranking: T-consuming operations / T layers / factories.\n\n");
            table(md, o, cell[CQ_RANK_QEC], choice[CQ_RANK_QEC][op], 1);
        }
        fprintf(md, "\nSources:\n\n");
        for (int c = 0; c < o->ncand; c++) fprintf(md, "- %s: %s\n", o->cand[c].name, o->cand[c].source);
    }
    cq_rank_set(rank0);
    if (choices) memcpy(choices, choice, sizeof choice);
    fprintf(cf, "/* GENERATED by tools/depth_table from src/kernels/registry.c; do not edit.\n"
                " * Measurements: docs/DEPTH.md. Regenerate: " REGEN " */\n"
                "#include \"kernels.h\"\n\n"
                "const uint8_t cq_kernel_choice[CQ_RANKS][CQ_KOP_COUNT][CQ_NWIDTHS] = {\n");
    for (int r = 0; r < CQ_RANKS && !rc; r++) {
        fprintf(cf, "{ /* %s */\n", r == CQ_RANK_QEC ? "CQ_RANK_QEC: fewest T-consuming operations" : "CQ_RANK_DEPTH: least depth");
        for (int op = 0; op < CQ_KOP_COUNT; op++) {
            const cq_kernel_op *o = &cq_kernel_ops[op];
            fprintf(cf, "    { /* %s */\n", o->name);
            for (int wi = 0; wi < CQ_NWIDTHS; wi++) {
                if (!cq_kernel_has_width(o, cq_kernel_widths[wi])) fprintf(cf, "        0, /* i%u: not defined */\n", cq_kernel_widths[wi]);
                else fprintf(cf, "        %u, /* i%u %s */\n", choice[r][op][wi], cq_kernel_widths[wi], o->cand[choice[r][op][wi]].name);
            }
            fprintf(cf, "    },\n");
        }
        fprintf(cf, "},\n");
    }
    fprintf(cf, "};\n");
    return rc;
}
