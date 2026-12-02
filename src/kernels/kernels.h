/* Internal (not ABI, not installed): the integer kernel registry.
 * A kernel emits o ^= f(args) on rails (cq_rt.h): operands unchanged, ancillae back
 * to |0>. Per (operation, width) the shallowest candidate that passes its sampled
 * check ships (tie: fewer qubits, fewer gates, registration order); for the QEC backend
 * (cq_rank = CQ_RANK_QEC) the one with the fewest T-consuming operations. The choice is
 * the generated table kernel_choice.c, written with docs/DEPTH.md by tools/depth_table.
 *
 * A template or the angle ladder calls:  cq_kernel_pick(CQ_KOP_X, w)->emit(o, args, w); */
#ifndef CQ_KERNELS_H
#define CQ_KERNELS_H
#include <stdint.h>
#include "cq_widths.h"
#include "cq_rt.h"

typedef void (*cq_kernel_fn)(int32_t o, const int32_t *args, uint32_t w);
typedef struct {
    const char  *name;
    cq_kernel_fn emit;
    cq_kernel_fn unc;      /* NULL: emit again (o ^= f twice is the identity) */
    const char  *source;   /* literature source, printed in docs/DEPTH.md */
} cq_kernel;
typedef struct {
    const char      *name;       /* also seeds the samples: every candidate sees the same inputs */
    const char      *what;       /* one line for docs/DEPTH.md */
    int              nargs;      /* operands, each of width w */
    uint32_t         out_width;  /* 0: w */
    const cq_kernel *cand;
    int              ncand;
    uint32_t         width_step; /* 0: every width; else only widths that are a multiple of it */
    uint32_t         samples;    /* depth-table samples per cell, 0: 100, which is also the most (tools/depth.c). A slow
                                  * op lowers it: with every operand a qubit the cost does not depend on the values */
} cq_kernel_op;
/* width_step of a cast: it is keyed by the RESULT width w, the operand width FROM varies (the
 * depth tables take the worst case over FROM): FROM < w (zext, sext) or FROM > w (trunc). */
#define CQ_STEP_FROM_BELOW UINT32_MAX
#define CQ_STEP_FROM_ABOVE (UINT32_MAX - 1)
#define CQ_STEP_I64 (UINT32_MAX - 2)   /* only at i64 (the angle ladder: A is an f64 rail) */
extern const uint32_t cq_kernel_widths[];
extern const uint32_t cq_kernel_nwidths;
static inline int cq_kernel_has_width(const cq_kernel_op *op, uint32_t w) {
    if (op->width_step == CQ_STEP_FROM_BELOW) return w > cq_kernel_widths[0];
    if (op->width_step == CQ_STEP_FROM_ABOVE) return w < cq_kernel_widths[cq_kernel_nwidths - 1];
    if (op->width_step == CQ_STEP_I64) return w == 64;
    return !op->width_step || w % op->width_step == 0;
}

/* The adder-based ops (ABI §2.2, §2.7): X(name, binary op commutes, result width). */
#define CQ_ARITH_OPS(X) \
    X(add, 1, 0) \
    X(sub, 0, 0) \
    X(uadd_overflow, 1, 1) \
    X(sadd_overflow, 1, 1) \
    X(usub_overflow, 0, 1) \
    X(ssub_overflow, 0, 1) \
    X(uadd_sat, 1, 0) \
    X(sadd_sat, 1, 0) \
    X(usub_sat, 0, 0) \
    X(ssub_sat, 0, 0)
#define CQ_KOP_ARITH_(name, comm, ow) CQ_KOP_ARITH_##name,
/* Divide and remainder (ABI §2.2), all non-commutative: X(name). */
#define CQ_DIV_OPS(X) X(udiv) X(urem) X(sdiv) X(srem)
#define CQ_KOP_DIV_(name) CQ_KOP_DIV_##name,
/* Compare, select, min/max, abs (ABI §2.4, §2.5, §2.7). icmp: X(pred, base flag CQ_CMP_*,
 * operands swapped, result negated); eq/ne take the CQ_CMP_EQ kernels, the rest CQ_CMP_ULT/SLT.
 * min/max: X(name, base flag, 1: the result is b when [a < b]). */
#define CQ_ICMP_EQ_PREDS(X) X(eq, CQ_CMP_EQ, 0, 0) X(ne, CQ_CMP_EQ, 0, 1)
#define CQ_ICMP_ORD_PREDS(X) \
    X(ult, CQ_CMP_ULT, 0, 0) X(ugt, CQ_CMP_ULT, 1, 0) X(uge, CQ_CMP_ULT, 0, 1) X(ule, CQ_CMP_ULT, 1, 1) \
    X(slt, CQ_CMP_SLT, 0, 0) X(sgt, CQ_CMP_SLT, 1, 0) X(sge, CQ_CMP_SLT, 0, 1) X(sle, CQ_CMP_SLT, 1, 1)
#define CQ_ICMP_PREDS(X) CQ_ICMP_EQ_PREDS(X) CQ_ICMP_ORD_PREDS(X)
#define CQ_MINMAX_OPS(X) X(smax, CQ_CMP_SLT, 1) X(smin, CQ_CMP_SLT, 0) X(umax, CQ_CMP_ULT, 1) X(umin, CQ_CMP_ULT, 0)
#define CQ_KOP_ICMP_(p, base, swap, neg) CQ_KOP_ICMP_##p,
#define CQ_KOP_MINMAX_(name, base, max) CQ_KOP_##name,

/* One line per operation; its candidates are listed in registry.c. */
enum {
    CQ_KOP_PARITY,   /* demo of the depth tooling, not an ABI template */
    CQ_KOP_BSWAP,
    CQ_KOP_BITREVERSE,
    CQ_KOP_ZEXT,     /* casts: key = result width, see cq_kernel_op.width_step */
    CQ_KOP_SEXT,
    CQ_KOP_TRUNC,
    CQ_ARITH_OPS(CQ_KOP_ARITH_)   /* CQ_KOP_ARITH_add, ...; CQ_KOP_ADD below */
    CQ_KOP_AND,      /* bitwise and shifts; the amount is the last operand */
    CQ_KOP_OR,
    CQ_KOP_XOR,
    CQ_KOP_SHL,
    CQ_KOP_LSHR,
    CQ_KOP_ASHR,
    CQ_KOP_FSHL,
    CQ_KOP_FSHR,
    CQ_DIV_OPS(CQ_KOP_DIV_)       /* CQ_KOP_DIV_udiv, ... */
    CQ_ICMP_PREDS(CQ_KOP_ICMP_)   /* CQ_KOP_ICMP_eq, ... */
    CQ_KOP_SELECT,                /* (c, a1, a2): c is i1, the arms W */
    CQ_MINMAX_OPS(CQ_KOP_MINMAX_) /* CQ_KOP_smax, ... */
    CQ_KOP_ABS,
    CQ_KOP_CTPOP,    /* bit counting */
    CQ_KOP_CTLZ,
    CQ_KOP_CTTZ,
    CQ_KOP_MUL,      /* multiply */
    CQ_KOP_UMUL_OVERFLOW,
    CQ_KOP_SMUL_OVERFLOW,
    CQ_KOP_ANGLE_K,  /* the angle-ladder reduction, i64 only */
    CQ_KOP_ADD_INPLACE,   /* cqrt_add/sub/addc (ABI §1.15): o is d, changed in place; inplace.c */
    CQ_KOP_SUB_INPLACE,
    CQ_KOP_ADDC_INPLACE,
    CQ_KOP_COUNT
};
extern const cq_kernel_op cq_kernel_ops[CQ_KOP_COUNT];

#define CQ_KW_ONE_(name, bits) +1
enum { CQ_NWIDTHS = 0 CQ_WIDTHS(CQ_KW_ONE_) };
extern const uint32_t cq_kernel_widths[CQ_NWIDTHS];                  /* CQ_WIDTHS in order */
extern const uint8_t  cq_kernel_choice[CQ_RANKS][CQ_KOP_COUNT][CQ_NWIDTHS];   /* generated: kernel_choice.c; [cq_rank] (cq_rt.h) */

/* The shipped candidate of op at width w, for the rank in force (cq_rank). */
const cq_kernel *cq_kernel_pick(int op, uint32_t w);
/* The clear of op, for a template's _unc called directly (tpl.h): o holds f(args) (the _unc precondition,
 * ABI §2) and goes to |0>, the ANDs onto o undone by and__adj (no T state). Not o ^= f: on any other o it
 * is wrong, so for a call replayed inverted only under a record that o holds f(args) (cq_hold_take). NULL: op has none, its _unc is the kernel's unc or emit.
 * and, or and select have one: each result bit is one AND of two qubits beside CX terms. */
cq_kernel_fn cq_kernel_clear(int op);

/* ---- Kernels */
void cq_k_parity_chain(int32_t o, const int32_t *args, uint32_t w);
void cq_k_parity_tree (int32_t o, const int32_t *args, uint32_t w);
void cq_k_bswap       (int32_t o, const int32_t *args, uint32_t w);
void cq_k_bitreverse  (int32_t o, const int32_t *args, uint32_t w);
void cq_k_cast_copy   (int32_t o, const int32_t *args, uint32_t w);   /* zext, trunc */
void cq_k_sext_chain  (int32_t o, const int32_t *args, uint32_t w);
void cq_k_sext_tree   (int32_t o, const int32_t *args, uint32_t w);
#define CQ_K_ARITH_DECL_(name, comm, ow) \
    void cq_k_##name##_ripple(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_lookahead(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_ripple_and(int32_t o, const int32_t *args, uint32_t w);
CQ_ARITH_OPS(CQ_K_ARITH_DECL_)
void cq_k_and(int32_t o, const int32_t *args, uint32_t w);   /* bitwise.c */
void cq_k_or (int32_t o, const int32_t *args, uint32_t w);
void cq_k_xor(int32_t o, const int32_t *args, uint32_t w);
void cq_k_and_clear(int32_t o, const int32_t *args, uint32_t w);   /* cq_kernel_clear */
void cq_k_or_clear (int32_t o, const int32_t *args, uint32_t w);
/* CCX(a, b, o) where o holds a AND b and nothing else (the last gate of a clear): and__adj and o a classical
 * ZERO again when all three are qubits, else cq_ccx (the fold of a classical control is already exact). */
void cq_and_clear(const cq_bit *a, const cq_bit *b, cq_bit *o);
#define CQ_K_SHIFT_DECL_(cand) \
    void cq_k_shl_##cand (int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_lshr_##cand(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_ashr_##cand(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_fshl_##cand(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_fshr_##cand(int32_t o, const int32_t *args, uint32_t w);
CQ_K_SHIFT_DECL_(barrel)       /* shift.c */
CQ_K_SHIFT_DECL_(barrel_fan)
CQ_K_SHIFT_DECL_(barrel_fold)
#define CQ_K_DIV_DECL_(name) \
    void cq_k_##name##_ripple(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_lookahead(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_r4(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_r8(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_recip(int32_t o, const int32_t *args, uint32_t w);   /* k = 0: Goldschmidt */ \
    void cq_k_##name##_ripple_and(int32_t o, const int32_t *args, uint32_t w);
CQ_DIV_OPS(CQ_K_DIV_DECL_)    /* div.c */

/* ---- The in-place adders (src/kernels/inplace.c), listed in this order by the three *_INPLACE ops.
 * d += s (sub: d -= s) mod 2^w; s is restored (its qubits are targets meanwhile), a classical bit of s folds. */
enum { CQ_INPLACE_CUCCARO, CQ_INPLACE_GIDNEY };
void cq_add_inplace(int kind, cq_bit *s, cq_bit *d, uint32_t w, int sub);
int  cq_add_inplace_kind(int op, uint32_t w);   /* the candidate op (CQ_KOP_*_INPLACE) ships at width w */
#define CQ_K_INPLACE_DECL_(cand) \
    void cq_k_add_inplace_##cand(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_sub_inplace_##cand(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_addc_inplace_##cand(int32_t o, const int32_t *args, uint32_t w);   /* o += 2^w - 1 */ \
    void cq_k_subc_inplace_##cand(int32_t o, const int32_t *args, uint32_t w);
CQ_K_INPLACE_DECL_(cuccaro)
CQ_K_INPLACE_DECL_(gidney)

/* ---- The adder, for every integer circuit built on addition (mul, div, compare,
 * bit counting, the angle ladder).
 *
 * A tape is a Bennett region: gates recorded through cq_tape_x/cx/ccx are emitted at once
 * (folding classical bits) and cq_tape_undo emits them again in reverse, then returns the
 * tape's own bits to the pool. So: record the computation, XOR the result into o with plain
 * cq_cx/cq_ccx (not recorded), undo. Tapes nest freely (each owns its bits); zero-init one:
 *     cq_tape t = { 0 }; cq_sum r = cq_adder(cq_adder_kind(w), &t, a, b, 0, NULL, w, CQ_ADD_SUM);
 *     for (i...) cq_cx(&r.s[i], &o[i]);  cq_tape_undo(&t);
 * Never record a gate whose target is an operand or o: the undo would emit it again. */
#include <stddef.h>
#include "cq_rt.h"
typedef struct { const cq_bit *a, *b; cq_bit *t; } cq_tape_gate;   /* b NULL: CX; a NULL too: X */
typedef struct {
    cq_tape_gate *g; size_t n, cap;
    cq_bit **blk; uint32_t *blkn; size_t nblk, capblk, capblkn;
} cq_tape;
cq_bit *cq_tape_bits(cq_tape *t, uint32_t n);      /* n fresh ZERO bits; a qubit only once a gate forces one */
void    cq_tape_x  (cq_tape *t, cq_bit *q);
void    cq_tape_cx (cq_tape *t, const cq_bit *c, cq_bit *q);
void    cq_tape_ccx(cq_tape *t, const cq_bit *a, const cq_bit *b, cq_bit *q);
void    cq_tape_undo(cq_tape *t);                  /* reverse, release the bits; t is empty again */
cq_bit *cq_tape_fanout(cq_tape *t, const cq_bit *v, uint32_t n);   /* n copies of v, depth ceil(log2(n+1)) */

/* The adder candidates, in the order every adder-based op lists them in registry.c. */
enum { CQ_ADDER_RIPPLE, CQ_ADDER_LOOKAHEAD, CQ_ADDER_RIPPLE_AND };   /* _AND: one temporary AND per carry */
#define CQ_KOP_ADD CQ_KOP_ARITH_add
typedef struct { cq_bit *s; cq_bit *c; } cq_sum;
enum { CQ_ADD_SUM = 1, CQ_ADD_COUT = 2 };
/* Records onto t the n-bit sum x = a + (nb ? ~b : b) + cin. want: CQ_ADD_SUM, CQ_ADD_COUT or both.
 *   s[i], i < n: bit i of x (CQ_ADD_SUM; else NULL)
 *   c[i]: the carry into bit i, for i < n; c[0] = cin. With CQ_ADD_COUT also c[n], the carry
 *         out (a compare's flag: with nb = 1 and cin = 1, c[n] = [a >=u b]), and c[n] ^ c[n-1]
 *         is signed overflow. Without it the top carry is not computed (shallower).
 * a, b: n bits each, read only (controls only), classical or quantum, may alias each other.
 * cin: one bit or NULL for 0. Classical bits fold: an all-classical call takes no qubit and
 * emits no gate; a classical operand (a literal) makes it cheaper. Both outputs are tape bits,
 * valid until cq_tape_undo. */
cq_sum cq_adder(int kind, cq_tape *t, const cq_bit *a, const cq_bit *b, int nb, const cq_bit *cin, uint32_t n, int want);
int    cq_adder_kind(uint32_t n);                  /* the adder add ships at width n (generated table) */

/* ---- Bit counting (src/kernels/count.c), for the ctpop/ctlz/cttz templates and any circuit
 * that needs a count (a normalisation step: leading zeros).
 * x: n >= 1 bit pointers, classical or quantum, read only; x[n-1] is the top bit. Any view is free:
 * reversed (trailing zeros = cq_clz of the reversed pointers), strided, constants mixed in.
 * Records onto t and sets r[0 .. m-1] to the count's bits, low first, m = cq_count_width(n) (the bit
 * length of n, so n fits). The r bits are read only (some may be x bits or constants), valid until
 * cq_tape_undo. All-classical x takes no qubit and emits no gate.
 *   cq_popcount: the number of set bits. kind CQ_POPCOUNT_LINEAR (one adder per bit) or _CSA
 *                (carry-save tree, one final adder).
 *   cq_clz:      the number of zero bits above the highest set one, n when all are zero.
 *                kind CQ_CLZ_THERMO (prefix AND, XOR trees) or _TREE (priority-encoder tree).
 * The kinds are in the order the registry lists ctpop's and ctlz's candidates. */
enum { CQ_POPCOUNT_LINEAR, CQ_POPCOUNT_CSA };
enum { CQ_CLZ_THERMO, CQ_CLZ_TREE };
uint32_t cq_count_width(uint32_t n);
void cq_popcount(int kind, cq_tape *t, const cq_bit *const *x, uint32_t n, const cq_bit **r);
void cq_clz(int kind, cq_tape *t, const cq_bit *const *x, uint32_t n, const cq_bit **r);
void cq_k_ctpop_linear(int32_t o, const int32_t *args, uint32_t w);
void cq_k_ctpop_csa   (int32_t o, const int32_t *args, uint32_t w);
void cq_k_ctlz_thermo (int32_t o, const int32_t *args, uint32_t w);
void cq_k_ctlz_tree   (int32_t o, const int32_t *args, uint32_t w);
void cq_k_cttz_thermo (int32_t o, const int32_t *args, uint32_t w);
void cq_k_cttz_tree   (int32_t o, const int32_t *args, uint32_t w);

/* ---- Compare and select (src/kernels/cmp.c), for the icmp/select/min/max/abs templates and
 * any circuit that needs a flag or a merge (the tape INPUT rows, the quantum-address bus).
 * a, b, a1, a2: n >= 1 bits each, read only, classical or quantum (a literal folds), may alias.
 * f, o: the target. rec = 0: its gates are emitted plainly (o of a kernel, kept after cq_tape_undo);
 * rec = 1: they are recorded on t too (f from cq_tape_bits, cleared again by cq_tape_undo).
 * cq_select only, rec = 2: as 0 for an o that holds c ? a1 : a2 (cq_kernel_clear): the AND onto each bit is
 * undone by cq_and_clear. With two quantum arms that needs d = a1 ^ a2: the CCX2 kinds then emit the forward
 * gates again (the depth they are shipped for), under CQ_RANK_QEC they take d like DIFF.
 * Scratch is recorded on t either way: undo t after use. All-classical: no qubit, no gate.
 *   cq_cmp:    f ^= [a pred b], pred CQ_CMP_EQ (a == b), CQ_CMP_ULT (a <u b), CQ_CMP_SLT (a <s b).
 *              The other predicates: swap a and b, or cq_x(f) (ne, uge, ule, sge, sle).
 *              kind: for EQ CQ_CMP_CHAIN or _TREE (AND of the XNORs); for ULT, SLT CQ_CMP_RIPPLE,
 *              _LOOKAHEAD, _RIPPLE_AND (the carry out of a + ~b + 1) or _TREE (log-depth comparator).
 *              Any kind: SLT with b the literal 0 or a the literal -1 is one CX from the other's sign bit.
 *   cq_select: o[i] ^= c ? a1[i] : a2[i] on n bits; c one bit. kind CQ_SEL_*.
 * cq_cmp_kind / cq_select_kind: the candidate icmp_eq/ult/slt and select ship at width n. */
enum { CQ_CMP_EQ, CQ_CMP_ULT, CQ_CMP_SLT };
enum { CQ_CMP_CHAIN = 0, CQ_CMP_RIPPLE = 0, CQ_CMP_LOOKAHEAD = 1, CQ_CMP_TREE = 2, CQ_CMP_RIPPLE_AND = 3 };
enum { CQ_SEL_CCX2, CQ_SEL_CCX2_FANOUT, CQ_SEL_DIFF, CQ_SEL_DIFF_FANOUT };   /* registry order */
void cq_cmp(int kind, cq_tape *t, int pred, const cq_bit *a, const cq_bit *b, uint32_t n, cq_bit *f, int rec);
void cq_select(int kind, cq_tape *t, const cq_bit *c, const cq_bit *a1, const cq_bit *a2, cq_bit *o, uint32_t n, int rec);
int  cq_cmp_kind(int pred, uint32_t n);
int  cq_select_kind(uint32_t n);
#define CQ_K_ICMP_EQ_DECL_(p, base, swap, neg) \
    void cq_k_icmp_##p##_chain(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_icmp_##p##_tree(int32_t o, const int32_t *args, uint32_t w);
#define CQ_K_ICMP_ORD_DECL_(p, base, swap, neg) \
    void cq_k_icmp_##p##_ripple(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_icmp_##p##_lookahead(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_icmp_##p##_tree(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_icmp_##p##_ripple_and(int32_t o, const int32_t *args, uint32_t w);
CQ_ICMP_EQ_PREDS(CQ_K_ICMP_EQ_DECL_)
CQ_ICMP_ORD_PREDS(CQ_K_ICMP_ORD_DECL_)
void cq_k_select_ccx2(int32_t o, const int32_t *args, uint32_t w);
void cq_k_select_ccx2_fanout(int32_t o, const int32_t *args, uint32_t w);
void cq_k_select_diff(int32_t o, const int32_t *args, uint32_t w);
void cq_k_select_diff_fanout(int32_t o, const int32_t *args, uint32_t w);
void cq_k_select_clear(int32_t o, const int32_t *args, uint32_t w);   /* cq_kernel_clear: by the kind shipped at w */
/* min/max: the flag by each compare kind, then the select DIFF or DIFF_FANOUT. */
#define CQ_K_MINMAX_DECL_(name, base, max) \
    void cq_k_##name##_ripple(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_ripple_fanout(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_lookahead(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_lookahead_fanout(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_tree(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_tree_fanout(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_ripple_and(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_ripple_and_fanout(int32_t o, const int32_t *args, uint32_t w);
CQ_MINMAX_OPS(CQ_K_MINMAX_DECL_)
/* abs: a ^ sign (sign fanned out or not), plus sign by the adder. */
void cq_k_abs_ripple(int32_t o, const int32_t *args, uint32_t w);
void cq_k_abs_ripple_fanout(int32_t o, const int32_t *args, uint32_t w);
void cq_k_abs_lookahead(int32_t o, const int32_t *args, uint32_t w);
void cq_k_abs_lookahead_fanout(int32_t o, const int32_t *args, uint32_t w);
void cq_k_abs_ripple_and(int32_t o, const int32_t *args, uint32_t w);
void cq_k_abs_ripple_and_fanout(int32_t o, const int32_t *args, uint32_t w);

/* ---- The multiplier (src/kernels/mul.c), for mul, {u,s}mul_overflow and the angle ladder
 * (K from the significand times a window of 2^N/P: x = the 53 significand bits, y = the window's
 * bits, lo/n = the bits kept).
 * Records onto t bits lo .. lo+n-1 of the product x * y and sets out[0 .. n-1] to them (read only:
 * some may be operand bits or constants; valid until cq_tape_undo). x: nx bits, y: ny bits, read
 * only, classical or quantum, may alias. sgn = 0: unsigned; sgn = 1: both two's complement, and
 * lo + n <= nx + ny. Columns below lo are formed too (their carries reach the window), none above.
 * A classical factor bit folds: a 0 drops its partial products, a 1 makes them wires, so a constant
 * operand costs about its popcount rows; all-classical takes no qubit and emits no gate.
 * kind CQ_MUL_SHIFT_ADD (a cq_adder per row of y, depth ~ ny log) or CQ_MUL_TREE (fan-out, one CCX
 * layer, Dadda tree, one cq_adder: depth ~ log(nx) + 3 log1.5(min(nx, ny)) + log(lo+n), up to
 * ~5 nx ny scratch bits with two quantum operands: 2 10^5 at 200 x 200); registry order.
 * cq_mul_kind: what mul ships at width w. */
enum { CQ_MUL_SHIFT_ADD, CQ_MUL_TREE };
void cq_mul(int kind, cq_tape *t, const cq_bit *x, uint32_t nx, const cq_bit *y, uint32_t ny, int sgn,
            uint32_t lo, uint32_t n, const cq_bit **out);
int  cq_mul_kind(uint32_t w);
#define CQ_K_MUL_DECL_(name) \
    void cq_k_##name##_shift_add(int32_t o, const int32_t *args, uint32_t w); \
    void cq_k_##name##_tree(int32_t o, const int32_t *args, uint32_t w);
CQ_K_MUL_DECL_(mul)
CQ_K_MUL_DECL_(umul_overflow)
CQ_K_MUL_DECL_(smul_overflow)

/* ---- The angle-ladder reduction (src/kernels/ladder.c; docs/ANGLE_LADDER.md §5).
 * Records onto t K = k(a) for the 64 bits a (an f64 pattern, any mix of classical and quantum bits)
 * and P = 2^s pi (s = 2: Ry, 1: the phase), bit for bit cq_angle_k (src/angle_k.c), 0 for Inf/NaN;
 * sets k[0 .. CQ_LADDER_N-1] (read only, valid until cq_tape_undo). a is read only. Classical bits fold.
 * kind: how the window of 1/pi is selected by the exponent, in registry order; cq_angle_k_kind() ships. */
enum { CQ_ANGLE_BARREL, CQ_ANGLE_TABLE };
void cq_angle_k_circuit(int kind, cq_tape *t, const cq_bit *a, int s, const cq_bit **k);
int  cq_angle_k_kind(void);
void cq_k_angle_k_barrel(int32_t o, const int32_t *args, uint32_t w);   /* o (N bits) ^= k(A), s = 2 */
void cq_k_angle_k_table(int32_t o, const int32_t *args, uint32_t w);

#endif
