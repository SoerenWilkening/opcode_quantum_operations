/* BACKEND_ABI §2.3 and, or, xor: per bit, straight onto o, no ancilla (ABI §2.3 Impl.).
 * A literal operand is a classical rail, so the emitter folds it to the ABI's _hl circuits:
 * and is CX at the literal's 1-bits; xor CX everywhere and X at its 1-bits; or (below) X at
 * its 1-bits and CX at its 0-bits. */
#include "cq_rt.h"
#include "kernels.h"

/* Depth 1: one CCX per bit. */
void cq_k_and(int32_t o, const int32_t *args, uint32_t w) {
    cq_bit *ob = cq_rail_bits(o), *a = cq_rail_bits(args[0]), *b = cq_rail_bits(args[1]);
    for (uint32_t i = 0; i < w; i++) cq_ccx(&a[i], &b[i], &ob[i]);
}

/* Depth 3: a ^ b ^ ab = a | b. A classical 1 on either side is X(o): without the check the
 * fold would give CX, X, CX, three gates for one. */
void cq_k_or(int32_t o, const int32_t *args, uint32_t w) {
    cq_bit *ob = cq_rail_bits(o), *a = cq_rail_bits(args[0]), *b = cq_rail_bits(args[1]);
    for (uint32_t i = 0; i < w; i++) {
        if (a[i].kind == CQ_BIT_ONE || b[i].kind == CQ_BIT_ONE) { cq_x(&ob[i]); continue; }
        cq_cx(&a[i], &ob[i]);
        cq_cx(&b[i], &ob[i]);
        cq_ccx(&a[i], &b[i], &ob[i]);
    }
}

void cq_and_clear(const cq_bit *a, const cq_bit *b, cq_bit *o) {
    if (cq_bit_is_q(*a) && cq_bit_is_q(*b) && cq_bit_is_q(*o) && a->q != b->q) cq_and_undo(a, b, o);
    else cq_ccx(a, b, o);
}

/* The clears (kernels.h, cq_kernel_clear): o holds f(args). and: each bit is the AND. or: after the two CX. */
void cq_k_and_clear(int32_t o, const int32_t *args, uint32_t w) {
    cq_bit *ob = cq_rail_bits(o), *a = cq_rail_bits(args[0]), *b = cq_rail_bits(args[1]);
    for (uint32_t i = 0; i < w; i++) cq_and_clear(&a[i], &b[i], &ob[i]);
}
void cq_k_or_clear(int32_t o, const int32_t *args, uint32_t w) {
    cq_bit *ob = cq_rail_bits(o), *a = cq_rail_bits(args[0]), *b = cq_rail_bits(args[1]);
    for (uint32_t i = 0; i < w; i++) {
        if (a[i].kind == CQ_BIT_ONE || b[i].kind == CQ_BIT_ONE) { cq_x(&ob[i]); continue; }
        cq_cx(&a[i], &ob[i]);
        cq_cx(&b[i], &ob[i]);
        cq_and_clear(&a[i], &b[i], &ob[i]);
    }
}

/* Depth 2: two CX per bit. */
void cq_k_xor(int32_t o, const int32_t *args, uint32_t w) {
    cq_bit *ob = cq_rail_bits(o), *a = cq_rail_bits(args[0]), *b = cq_rail_bits(args[1]);
    for (uint32_t i = 0; i < w; i++) { cq_cx(&a[i], &ob[i]); cq_cx(&b[i], &ob[i]); }
}
