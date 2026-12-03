/* The qubit pool and the emitter: NORTH_STAR's folding table, nothing else. */
#include <stdio.h>
#include <stdlib.h>
#include "cq_gates.h"
#include "cq_rt.h"

static void die(const char *msg) {
    fprintf(stderr, "cq_runtime: %s\n", msg);
    abort();
}

/* ---- Pool */
static uint32_t *stack, n_free, cap, minted;   /* stack and is_free both hold cap entries */
static uint8_t  *is_free;                      /* catches a double give, which would alias two bits */

/* Per-qubit state (is_free, last, the gate backend's) is random access once the pool has been used a
 * while, and a cache miss each; a qubit that is in a gate soon is prefetched. Hints only. */
enum { AHEAD = 16 };   /* takes, or tape gates (src/kernels/adder.c), ahead */
static uint64_t *last;
static uint32_t  cap_last;
__attribute__((weak)) void cq_gates_soon(uint32_t q) { (void)q; }
__attribute__((weak)) int cq_gates_bulk(void) { return 0; }
__attribute__((weak)) void cq_gates_add(uint64_t x, uint64_t cnot, uint64_t ccx) { (void)x; (void)cnot; (void)ccx; }
__attribute__((weak)) uint64_t cq_gates_layers(const uint32_t *q, size_t n, uint64_t set) { (void)q; (void)n; (void)set; return 0; }
static void soon(uint32_t q) {
    __builtin_prefetch(&is_free[q], 1);
    if (q < cap_last) __builtin_prefetch(&last[q], 1);
    cq_gates_soon(q);
}
void cq_soon(const cq_bit *b) { if (b && cq_bit_is_q(*b)) soon(b->q); }

/* ---- Bit-sliced indices, cq_rank = CQ_RANK_QEC only (libqec_qir.a puts index q at position 2q of one row,
 * and a temporary AND occupies the stretch between its qubits). Block p owns the S = CQ_SLICE_LANES indices
 * [p S, (p + 1) S), and the blocks of p and p + 1 are neighbours. A bit takes its qubit in the block of the
 * control that forces it (two controls: the block midway), else in the block of its place in its rail, which a
 * classical bit keeps in its unused q field. A block whose S indices are all minted spills into the nearest
 * block above with one left, so holes stay only below the last block a rail bit asked for (i1 values all ask
 * for block 0: fixed chunks per block spread 1591 qubits over 185607 indices). A spilled qubit still counts
 * as its home block's, the one asked for: freed, it serves that block again, and a bit it controls asks for
 * that block. A rail bit rewritten by cq_bit_const forgets its place (block 0). */
#ifndef CQ_SLICE_LANES
#define CQ_SLICE_LANES 8
#endif
#ifndef CQ_RANK
#define CQ_RANK CQ_RANK_DEPTH
#endif
enum { S = CQ_SLICE_LANES };
int cq_rank = CQ_RANK;
/* Per index: home, and nxt, the free list of its home block (index + 1, 0: empty). Per block, nb of them: the
 * list's head, the lanes minted, and up, a block above with every block in between full (union-find). */
static uint32_t *nxt, *home, *head, *lanes, *up, nb;
/* Per index, sliced: the layer of its last gate, each gate one past the latest of its qubits (the count
 * backend's depth). A bit that takes a freed qubit whose layer is past its controls' waits for whatever used
 * that qubit, so operations on disjoint rails would run one after the other (two 8 bit adds: depth 75, one:
 * 39). So a bit that controls force, or the work bit of a Toffoli, takes a freed qubit of its block that is no
 * later than its controls; with none, a new one while its block has an index left (never a spill: the extra
 * qubits fill holes the slicing leaves, none lies past its block), else the last freed. A bit no control forces
 * takes the last freed. shortcut: only the first SCAN of a block's free list are looked at.
 * A circuit waits for nothing of the circuits before it: a take from a pool with no qubit taken raises base
 * to top, the latest layer so far, and a layer below base counts as base. */
enum { SCAN = 8 };
static uint64_t *lay, base, top;
static uint32_t cap_lay;
static uint64_t lyr(uint32_t q) { return lay[q] > base ? lay[q] : base; }
static uint32_t block(uint32_t q) { return cq_rank == CQ_RANK_QEC ? home[q] : 0; }   /* the dense pool has none */

void cq_rank_set(int rank) {
    if (minted != n_free) die("rank change while qubits are taken");
    for (uint32_t p = 0; p < nb; p++) { head[p] = lanes[p] = 0; up[p] = p + 1; }
    for (uint32_t q = 0; q < cap; q++) is_free[q] = 1;
    for (uint32_t q = 0; q < cap_lay; q++) lay[q] = 0;
    n_free = minted = 0;
    cq_rank = rank;
}

static uint32_t take_sliced(uint32_t p, uint64_t by) {   /* by: the layer of the controls, UINT64_MAX: none */
    uint32_t q = 0, *at = p < nb ? &head[p] : &q;
    if (minted == n_free) base = top;
    for (int k = 0; *at && lyr(*at - 1) > by && k < SCAN; k++) at = &nxt[*at - 1];
    if (*at && lyr(*at - 1) > by && lanes[p] == S) at = &head[p];
    if (*at && (lyr(*at - 1) <= by || lanes[p] == S)) { q = *at - 1; *at = nxt[q]; n_free--; }
    else {
        uint32_t r = p, c = cap ? cap : 64;
        while (r < nb && lanes[r] == S) r = up[r];
        for (uint32_t b = p, t; b != r; b = t) { t = up[b]; up[b] = r; }
        if (r >= UINT32_MAX / S - 1) die("qubit pool exhausted");
        q = r * S + (r < nb ? lanes[r] : 0);
        while (c <= q) c *= 2;
        if (c / S + 1 > nb) {   /* their own size: the dense pool grows cap without them */
            uint32_t n = c / S + 1;
            nxt = realloc(nxt, c * sizeof *nxt); home = realloc(home, c * sizeof *home);
            head = realloc(head, n * sizeof *head); lanes = realloc(lanes, n * sizeof *lanes); up = realloc(up, n * sizeof *up);
            if (!nxt || !home || !head || !lanes || !up || !(lay = realloc(lay, c * sizeof *lay))) die("out of memory");
            for (; cap_lay < c; cap_lay++) lay[cap_lay] = 0;
            for (; nb < n; nb++) { head[nb] = lanes[nb] = 0; up[nb] = nb + 1; }
        }
        if (c > cap) {
            is_free = realloc(is_free, c); stack = realloc(stack, c * sizeof *stack);
            if (!is_free || !stack) die("out of memory");
            for (uint32_t i = cap; i < c; i++) is_free[i] = 1;
            cap = c;
        }
        lanes[r]++; home[q] = p;
        minted++;
    }
    is_free[q] = 0;
    return q;
}

static void mint(void) {   /* room for index minted in the dense pool */
    if (minted < cap) return;
    if (cap > UINT32_MAX / 2) die("qubit pool exhausted");
    cap = cap ? 2 * cap : 64;
    stack = realloc(stack, cap * sizeof *stack);
    is_free = realloc(is_free, cap);
    if (!stack || !is_free) die("out of memory");
}
static uint32_t take(uint32_t p, uint64_t by) {
    if (cq_rank == CQ_RANK_QEC) return take_sliced(p, by);
    if (n_free > AHEAD) soon(stack[n_free - 1 - AHEAD]);
    if (n_free) { uint32_t q = stack[--n_free]; is_free[q] = 0; return q; }
    mint();
    is_free[minted] = 0;
    return minted++;
}
const uint32_t *cq_pool_top(uint32_t n) {
    while (n_free < n) { mint(); is_free[minted] = 1; stack[n_free++] = minted++; }
    return &stack[n_free - n];
}
uint32_t cq_pool_take(void) { return take(0, UINT64_MAX); }

void cq_pool_give(uint32_t q) {
    if (q >= (cq_rank == CQ_RANK_QEC ? cap : minted) || is_free[q]) die("release of a qubit that is not taken");
    is_free[q] = 1;
    if (cq_rank == CQ_RANK_QEC) { nxt[q] = head[block(q)]; head[block(q)] = q + 1; n_free++; }
    else stack[n_free++] = q;
}
/* The classical bit a released qubit leaves: its value and, sliced, its block again. */
static cq_bit released(int v, uint32_t q) { return (cq_bit){ (uint8_t)(v ? CQ_BIT_ONE : CQ_BIT_ZERO), block(q) }; }

uint32_t cq_pool_live(void)   { return minted - n_free; }
uint32_t cq_pool_minted(void) { return minted; }
void cq_pool_each_free(void (*f)(uint32_t q)) {
    if (cq_rank != CQ_RANK_QEC) { for (uint32_t i = 0; i < n_free; i++) f(stack[i]); return; }
    for (uint32_t p = 0; p < nb; p++) for (uint32_t q = head[p]; q; q = nxt[q - 1]) f(q - 1);
}

/* ---- Gate stamps (the derivation note, cq_rt.h): gate k stamps its target qubit with k. */
static uint64_t n_gates;

static uint32_t stamp(uint32_t q) {
    if (q >= cap_last) {
        uint32_t c = cap_last ? cap_last : 64;
        while (c <= q) c *= 2;
        if (!(last = realloc(last, c * sizeof *last))) die("out of memory");
        for (uint32_t i = cap_last; i < c; i++) last[i] = 0;
        cap_last = c;
    }
    last[q] = ++n_gates;
    return q;
}
uint64_t cq_gate_stamp(void) { return n_gates; }
static uint64_t layer(uint32_t q) { return cq_rank == CQ_RANK_QEC ? lyr(q) : 0; }
static void tick(uint32_t a, uint32_t b, uint32_t t) {   /* a gate on a, b and t; fewer qubits: repeat one */
    if (cq_rank != CQ_RANK_QEC) return;
    uint64_t l = lyr(a) > lyr(b) ? lyr(a) : lyr(b);
    lay[a] = lay[b] = lay[t] = l = (l > lyr(t) ? l : lyr(t)) + 1;
    if (l > top) top = l;
}
uint64_t cq_qubit_stamp(uint32_t q) { return q < cap_last ? last[q] : 0; }

/* ---- Emitter */
static int same(const cq_bit *a, const cq_bit *b) {
    return a == b || (cq_bit_is_q(*a) && cq_bit_is_q(*b) && a->q == b->q);
}

static void force(cq_bit *b, uint32_t p, uint64_t by) {   /* sliced: p the block, by the layer of the controls */
    if (cq_bit_is_q(*b)) return;
    int one = b->kind == CQ_BIT_ONE;
    *b = (cq_bit){ CQ_BIT_Q, stamp(take(p, by)) };
    if (one) { __quantum__qis__x__body(b->q); tick(b->q, b->q, b->q); }
}
void cq_get_qubit(cq_bit *b) { force(b, b->q, UINT64_MAX); }
int cq_target(cq_bit *t) {
    int one = t->kind == CQ_BIT_ONE;
    if (cq_bit_is_q(*t)) { stamp(t->q); return 0; }
    *t = (cq_bit){ CQ_BIT_Q, stamp(take(0, UINT64_MAX)) };
    return one;
}

void cq_x(cq_bit *t) {
    if (cq_bit_is_q(*t)) { __quantum__qis__x__body(stamp(t->q)); tick(t->q, t->q, t->q); }
    else t->kind ^= 1;
}

void cq_cx(const cq_bit *c, cq_bit *t) {
    if (same(c, t)) die("CX control is the target");
    if (!cq_bit_is_q(*c)) { if (c->kind == CQ_BIT_ONE) cq_x(t); return; }
    force(t, block(c->q), layer(c->q));
    __quantum__qis__cnot__body(c->q, stamp(t->q));
    tick(c->q, c->q, t->q);
}

static int ccx(const cq_bit *a, const cq_bit *b, cq_bit *t, int and) {
    if (same(a, t) || same(b, t)) die("CCX control is the target");
    if (a->kind == CQ_BIT_ZERO || b->kind == CQ_BIT_ZERO) return 0;
    if (a->kind == CQ_BIT_ONE) { cq_cx(b, t); return 0; }
    if (b->kind == CQ_BIT_ONE || same(a, b)) { cq_cx(a, t); return 0; }   /* a & a = a */
    uint32_t p = (block(a->q) + block(b->q)) / 2;                         /* between the blocks it combines */
    and = and && t->kind == CQ_BIT_ZERO;                                  /* a fresh |0>: the pool's */
    uint64_t by = layer(a->q) > layer(b->q) ? layer(a->q) : layer(b->q);
    force(t, p, by);
    if (!and && cq_rank == CQ_RANK_QEC) {
        /* libqec_qir.a never runs two ccx at once; a temporary AND on our own work bit beside the controls
         * overlaps with others whose stretches are disjoint. */
        uint32_t w = stamp(take(p, by));
        __quantum__qis__and__body(a->q, b->q, w);
        tick(a->q, b->q, w);
        __quantum__qis__cnot__body(w, stamp(t->q));
        tick(w, w, t->q);
        __quantum__qis__and__adj(a->q, b->q, w);
        tick(a->q, b->q, w);
        cq_pool_give(w);
        return 0;
    }
    (and ? __quantum__qis__and__body : __quantum__qis__ccx__body)(a->q, b->q, stamp(t->q));
    tick(a->q, b->q, t->q);
    return and;
}
void cq_ccx(const cq_bit *a, const cq_bit *b, cq_bit *t) { ccx(a, b, t, 0); }
int  cq_and(const cq_bit *a, const cq_bit *b, cq_bit *t) { return ccx(a, b, t, 1); }

void cq_and_undo(const cq_bit *a, const cq_bit *b, cq_bit *t) {
    if (!cq_bit_is_q(*a) || !cq_bit_is_q(*b) || !cq_bit_is_q(*t)) die("AND uncompute on a bit that is no qubit");
    __quantum__qis__and__adj(a->q, b->q, stamp(t->q));
    tick(a->q, b->q, t->q);
    cq_pool_give(t->q);
    *t = released(0, t->q);
}

void cq_ry(double theta, cq_bit *t) {
    cq_get_qubit(t);
    __quantum__qis__ry__body(theta, stamp(t->q));
    tick(t->q, t->q, t->q);
}

void cq_ry_ctl(double theta, const cq_bit *c, cq_bit *t) {
    if (same(c, t)) die("Ry-ctl control is the target");
    if (!cq_bit_is_q(*c)) { if (c->kind == CQ_BIT_ONE) cq_ry(theta, t); return; }
    force(t, block(c->q), layer(c->q));
    __quantum__qis__ry__ctl(theta, c->q, stamp(t->q));
    tick(c->q, c->q, t->q);
}

void cq_rz(double theta, cq_bit *t) {
    cq_get_qubit(t);
    __quantum__qis__rz__body(theta, stamp(t->q));
    tick(t->q, t->q, t->q);
}

int cq_measure_bit(cq_bit *b) {
    if (!cq_bit_is_q(*b)) return b->kind;
    int v = __quantum__qis__m__body(stamp(b->q)) != 0;
    tick(b->q, b->q, b->q);
    if (v) { __quantum__qis__x__body(b->q); tick(b->q, b->q, b->q); }  /* every free pool index is |0> */
    cq_pool_give(b->q);
    *b = released(v, b->q);
    return v;
}

void cq_reset_bit(cq_bit *b) {
    if (cq_bit_is_q(*b)) {
        tick(b->q, b->q, b->q);
        if (__quantum__qis__m__body(stamp(b->q))) { __quantum__qis__x__body(b->q); tick(b->q, b->q, b->q); }
        cq_pool_give(b->q); *b = released(0, b->q);
    }
    else *b = cq_bit_const(0);
}
