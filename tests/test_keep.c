/* Tape regions (src/keep.c): cqrt_keep_begin/end, cqrt_keep_<W>, and a bus store in an open region, which
 * takes its slot from the tape and is undone on it by cqrt_invert. Through the public entry points, on the
 * replay backend: a qubit control is run at both of its basis values, which is what a control in
 * superposition is made of. Always asserts. */
#undef NDEBUG
#include <assert.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
#include "harness.h"
#include "cqrt.h"
#include "cq_template.h"
#include "cq_bus.h"
#include "cq_replay.h"

static uint32_t M;
static _Alignas(64) uint8_t buf[4096];   /* registered: a quantum address reaches it */
static uint32_t next = 64;               /* each case its own cells */
static uint64_t cell(void) { next += 16; assert(next + 16 <= sizeof buf); return (uint64_t)(uintptr_t)buf + next; }

/* A w-bit rail holding v; bits [lo, hi) are qubits set through the replay backend, no gate. */
static uint32_t rail(uint64_t v, uint32_t w, uint32_t lo, uint32_t hi) {
    int32_t h = cq_rail_alloc(w, &v);
    cq_bit *b = cq_rail_bits(h);
    for (uint32_t i = lo; i < hi; i++) { b[i] = cq_bit_const(0); cq_get_qubit(&b[i]); cq_replay_set_bit(b[i].q, (int)(v >> i & 1)); }
    return (uint32_t)h;
}
static uint64_t bits(const cq_bit *b, uint32_t n) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < n; i++) v |= (uint64_t)(cq_bit_is_q(b[i]) ? cq_replay_get_bit(b[i].q) : b[i].kind) << i;
    return v;
}
static uint64_t peek(uint32_t h) { return bits(cq_rail_bits((int32_t)h), cq_rail_width((int32_t)h)); }
static uint64_t mem(uint64_t a, uint32_t s) { cq_bit b[64]; cq_cells_read(a, b, s); return bits(b, 8 * s); }
static void poke(uint64_t a, uint64_t v, uint32_t s) { for (uint32_t j = 0; j < s; j++) *(uint8_t *)(uintptr_t)(a + j) = (uint8_t)(v >> 8 * j); }

/* The controls: none, classical 0 and 1, a qubit at 0 and at 1. */
enum { NONE, K0, K1, Q0, Q1, CTLS };
static uint32_t ctl(int k) { return k == NONE ? 0 : rail(k == K1 || k == Q1, 1, 0, k >= Q0); }
static int on(int k) { return k == NONE || k == K1 || k == Q1; }

/* One store of v at a in form: 0 _hl, 1 a classical address rail, 2 an address rail with two qubits. */
static void store(int form, int k, uint32_t c, uint64_t a, uint32_t v, uint32_t w) {
    uint32_t r = form ? rail(a, 64, 0, form == 2 ? 2 : 0) : 0;
    if (w == 8) {
        if (!form) { if (k) cqrt_qram_store_i8_hl_controlled(c, M, a, v); else cqrt_qram_store_i8_hl(M, a, v); }
        else if (k) cqrt_qram_store_i8_controlled(c, M, r, v); else cqrt_qram_store_i8(M, r, v);
    } else {
        if (!form) { if (k) cqrt_qram_store_i64_hl_controlled(c, M, a, v); else cqrt_qram_store_i64_hl(M, a, v); }
        else if (k) cqrt_qram_store_i64_controlled(c, M, r, v); else cqrt_qram_store_i64(M, r, v);
    }
    if (form) cqrt_free(r);   /* inside cqrt_invert: held until the region has run */
}
/* The rails of tape id, read in a later run. */
static void tape_zero(int32_t id, uint32_t n, uint32_t w) {
    cqrt_keep_begin(id);
    for (uint32_t i = 0; i < n; i++) assert(peek((uint32_t)(w == 8 ? cqrt_keep_i8() : cqrt_keep_i64())) == 0);
    cqrt_keep_end();
}

static int32_t id = 100;
#define V(w) ((w) == 8 ? 0xa5ull : 0x1122334455667788ull)
#define OLD(w) ((w) == 8 ? 0x3cull : 0x0fedcba987654321ull)

/* 1. and 4.: the region forward and then inverted, or inverted first on fresh rails. */
static void once(int form, int k, uint32_t w, int inverse_first) {
    uint64_t a = cell();
    uint32_t c = ctl(k), v = rail(V(w), w, 0, k >= Q0 ? w : 0), s = w / 8;
    poke(a, OLD(w), s);
    id++;
    for (int pass = 0; pass < 2; pass++) {
        int inv = pass != inverse_first;
        if (inv) cqrt_invert_begin();
        cqrt_keep_begin(id); store(form, k, c, a, v, w); cqrt_keep_end();
        if (inv) cqrt_invert_end();
        if (!pass && !inverse_first) assert(mem(a, s) == (on(k) ? V(w) : OLD(w)));
        if (!pass && !inverse_first && form == 2 && k != K0) assert(cq_qram_leaves == 4);   /* the QRAM path */
    }
    assert(mem(a, s) == OLD(w) && peek(v) == V(w));
    tape_zero(id, 1, w);
}

/* 2. Two stores to one cell and a third under a control, forward then inverse. */
static void three(int form, int k, uint32_t w) {
    uint64_t a = cell();
    uint32_t c = ctl(k), v1 = rail(V(w), w, 0, 0), v2 = rail(~V(w), w, 0, w), v3 = rail(V(w) >> 1, w, 0, 0), s = w / 8;
    poke(a, OLD(w), s);
    id++;
    for (int inv = 0; inv < 2; inv++) {
        if (inv) cqrt_invert_begin();
        cqrt_keep_begin(id);
        store(form, 0, 0, a, v1, w); store(form, 0, 0, a, v2, w); store(form, k, c, a, v3, w);
        cqrt_keep_end();
        if (inv) cqrt_invert_end();
        if (!inv) assert(mem(a, s) == (on(k) ? peek(v3) : peek(v2)));
    }
    assert(mem(a, s) == OLD(w));
    tape_zero(id, 3, w);
}

/* 3. A load into a tape rail, a store to the same cell, the load again; then the inverse region. */
static void copy_store(int k) {
    uint64_t a = cell();
    uint32_t c = ctl(k), v = rail(0xa5, 8, 0, 0);
    poke(a, 0x3c, 1);
    id++;
    for (int inv = 0; inv < 2; inv++) {
        if (inv) cqrt_invert_begin();
        cqrt_keep_begin(id);
        uint32_t r = (uint32_t)cqrt_keep_i8();
        cqrt_qram_load_i8_hl_unc(r, M, a);
        if (k) cqrt_qram_store_i8_hl_controlled(c, M, a, v); else cqrt_qram_store_i8_hl(M, a, v);
        cqrt_qram_load_i8_hl_unc(r, M, a);
        cqrt_keep_end();
        if (inv) cqrt_invert_end();
        if (!inv) assert(peek(r) == (on(k) ? (0x3c ^ 0xa5) : 0) && mem(a, 1) == (on(k) ? 0xa5 : 0x3c));
    }
    assert(mem(a, 1) == 0x3c);
    tape_zero(id, 2, 8);
}

/* 7. A pointer cell the region reads and then overwrites (do_move: st = &newSt). R(c): r = the pointer (a
 * tape rail; the load under c, or plain), t = the byte it points to, a store through r, the pointer cell
 * repointed to B, r ^= the pointer cell. The inverse run rebuilds r by XOR, which no note follows: its
 * accesses through r take the bound the forward run saved, A, not the memory. between: the cell is
 * repointed to C under !c before the inverse run, so with c off r is outside that bound when the
 * controlled accesses run: they must be the identity. */
static _Alignas(64) uint8_t oA[64], oB[64], oC[64], oP[8];
static void repoint_region(uint32_t c, int plain, uint32_t v, uint32_t vb, uint32_t *tr) {
    uint64_t P = (uint64_t)(uintptr_t)oP;
    uint32_t r = tr[0] = (uint32_t)cqrt_keep_i64();
    if (plain) cqrt_qram_load_i64_hl_unc(r, M, P); else cqrt_qram_load_i64_hl_controlled_unc(r, c, M, P);
    uint32_t t = tr[1] = (uint32_t)cqrt_keep_i8();
    cqrt_qram_load_i8_controlled_unc(t, c, M, r);
    cqrt_qram_store_i8_controlled(c, M, r, v);
    cqrt_qram_store_i64_hl_controlled(c, M, P, vb);
    if (plain) cqrt_qram_load_i64_hl_unc(r, M, P); else cqrt_qram_load_i64_hl_controlled_unc(r, c, M, P);
}
static void repoint(int cv, int plain, int between) {
    uint64_t P = (uint64_t)(uintptr_t)oP, A = (uint64_t)(uintptr_t)oA + 21, B = (uint64_t)(uintptr_t)oB + 42, C = (uint64_t)(uintptr_t)oC + 7;   /* low bits differ: the memory bound spans the objects */
    for (int i = 0; i < 64; i++) { oA[i] = (uint8_t)(i + 1); oB[i] = (uint8_t)(0x80 + i); oC[i] = (uint8_t)(0x40 + i); }
    uint32_t c = rail((uint64_t)cv, 1, 0, 1), nc = rail((uint64_t)!cv, 1, 0, 1), v = rail(0xa5, 8, 0, 0);
    uint32_t vb = rail(B, 64, 0, 0), vc = rail(C, 64, 0, 0), tr[2];
    cqrt_qram_store_i64_hl(M, P, rail(A, 64, 0, 0));   /* outside a region: a fresh slot */
    id++;
    cqrt_keep_begin(id); repoint_region(c, plain, v, vb, tr); cqrt_keep_end();
    assert(mem(P, 8) == (cv ? B : A) && mem(A, 1) == (cv ? 0xa5 : 22) && peek(tr[1]) == (cv ? 22 : 0));
    if (between) cqrt_qram_store_i64_hl_controlled(nc, M, P, vc);
    cq_qram_leaves = 0;
    cqrt_invert_begin(); cqrt_keep_begin(id); repoint_region(c, plain, v, vb, tr); cqrt_keep_end(); cqrt_invert_end();
    assert(cq_qram_leaves && cq_qram_leaves <= sizeof oA);   /* the forward run's bound, not the memory */
    assert(mem(P, 8) == (cv || !between ? A : C) && mem(A, 1) == 22 && mem(B, 1) == 0x80 + 42 && mem(C, 1) == 0x47);
    assert(peek(tr[0]) == 0 && peek(tr[1]) == 0);
    /* A later forward run: r is the same rail, |0> again but no longer classical bits; the pointer loaded into
     * it must still be noted, so the accesses through it take the objects' bound, not the memory. */
    cq_qram_leaves = 0;
    cqrt_keep_begin(id); repoint_region(c, plain, v, vb, tr); cqrt_keep_end();
    assert(cq_qram_leaves && cq_qram_leaves <= 3 * sizeof oA);
    cqrt_invert_begin(); cqrt_keep_begin(id); repoint_region(c, plain, v, vb, tr); cqrt_keep_end(); cqrt_invert_end();
    assert(mem(P, 8) == (cv || !between ? A : C) && mem(A, 1) == 22 && peek(tr[0]) == 0 && peek(tr[1]) == 0);
    cqrt_keep_begin(id);   /* r, t, then the two slots */
    assert(cqrt_keep_i64() == (int32_t)tr[0] && cqrt_keep_i8() == (int32_t)tr[1] && peek((uint32_t)cqrt_keep_i8()) == 0 && peek((uint32_t)cqrt_keep_i64()) == 0);
    cqrt_keep_end();
}

/* 8. An in-place update at a quantum address in an object that also holds a pointer cell (Position: board[]
 * and st): R swaps the byte out, changes it and swaps it back. The inverted run swaps in rails no rule has
 * noted; the cells it reaches, the pointer cell among them, keep their notes, so a load of the pointer is
 * still bounded to its object. */
static _Alignas(32) uint8_t oO[32];
static void update_region(uint32_t ar) {
    uint32_t h = cqrt_alloc_i8(0);
    cqrt_qram_swap_i8(M, ar, h);            /* h: the old byte, the cell 0 */
    uint32_t g = cq_template_add_i8_hl(h, 3);
    cq_template_sub_i8_hl_unc(h, g, 3);     /* h back to |0> */
    cqrt_free(h);
    cqrt_qram_data(g);                      /* as the lowering marks the byte it swaps in */
    cqrt_qram_swap_i8(M, ar, g);
    cqrt_free(g);
}
static void object_note(int at) {
    uint64_t O = (uint64_t)(uintptr_t)oO, A = (uint64_t)(uintptr_t)oA;
    for (int i = 8; i < 32; i++) oO[i] = (uint8_t)i;
    cqrt_qram_store_i64_hl(M, O, rail(A, 64, 0, 0));   /* the pointer cell, classical: its note is its value's */
    uint32_t ar = rail(O + (uint64_t)at, 64, 0, 5);   /* five address qubits: any of the object's 32 cells */
    id++;
    cqrt_keep_begin(id); update_region(ar); cqrt_keep_end();
    assert(mem(O + (uint64_t)at, 1) == (uint64_t)at + 3 && mem(O, 8) == A);
    cqrt_invert_begin(); cqrt_keep_begin(id); update_region(ar); cqrt_keep_end(); cqrt_invert_end();
    assert(mem(O + (uint64_t)at, 1) == (uint64_t)at && mem(O, 8) == A);
    uint32_t p = cqrt_qram_load_i64_hl(M, O);
    cq_note nt = cq_note_get((int32_t)p);
    assert(nt.n > 0 && nt.e[0].a == A);   /* not unknown: an access through p stays in oA */
    cqrt_keep_begin(id); cqrt_keep_end();   /* no slot: the region takes no tape rail */
}

/* Every width: a fresh |0> rail of that width, the same one on the next run. */
#define K_(n, bits, ...) { #n, bits, cqrt_keep_##n },
static const struct { const char *name; uint32_t bits; int32_t (*keep)(void); } K[] = { CQ_WIDTHS(K_) CQ_FP_WIDTHS(K_) };
#define NK (sizeof K / sizeof *K)
static void widths(void) {
    int32_t h[NK];
    for (int run = 0; run < 2; run++) {
        cqrt_keep_begin(3);
        for (size_t i = 0; i < NK; i++) {
            int32_t r = K[i].keep();
            if (!run) { h[i] = r; assert(cq_rail_width(r) == K[i].bits && cq_rail_zero(r)); }
            assert(r == h[i] && (!i || r != h[i - 1]));
        }
        cqrt_keep_end();
    }
    printf("cqrt_keep_<W>, %u widths: ok\n", (unsigned)NK);
}

/* Bookkeeping: no gate, the same rails on a later run, nesting, allocation at the call inside cqrt_invert. */
static void regions(void) {
    uint64_t g = cq_replay_gates();
    cqrt_keep_begin(7);
    int32_t x = cqrt_keep_i8(), y = cqrt_keep_i32();
    cqrt_keep_begin(8);
    int32_t z = cqrt_keep_f64();
    cqrt_keep_end();
    int32_t u = cqrt_keep_i1();   /* the outer region is the open one again */
    cqrt_keep_end();
    assert(cq_rail_width(x) == 8 && cq_rail_width(y) == 32 && cq_rail_width(z) == 64 && cq_rail_width(u) == 1);
    assert(peek((uint32_t)x) == 0 && cq_rail_zero(y));
    cqrt_xorc_i8((uint32_t)x, 0x5a);   /* "in whatever state it is" */
    cqrt_invert_begin();
    cqrt_keep_begin(7);
    assert(cqrt_keep_i8() == x && cqrt_keep_i32() == y && cqrt_keep_i1() == u);
    cqrt_keep_begin(9);
    int32_t n = cqrt_keep_i16();   /* a first run inside cqrt_invert: allocated now */
    assert(cq_rail_width(n) == 16);
    cqrt_keep_end();
    cqrt_keep_end();
    cqrt_invert_end();
    assert(peek((uint32_t)x) == 0x5a);
    cqrt_keep_begin(8); assert(cqrt_keep_f64() == z); cqrt_keep_end();
    cqrt_xorc_i8((uint32_t)x, 0x5a);
    assert(cq_replay_gates() == g);
    printf("regions: no gate, the same rails on a later run, nesting, a first run inside cqrt_invert: ok\n");
}

/* 6. No region open: a store inside cqrt_invert is a flush point with a fresh slot. */
static void unchanged(void) {
    uint64_t a = cell();
    poke(a, 9, 1);
    uint32_t v = rail(9, 8, 0, 0);
    cqrt_invert_begin();
    cqrt_xorc_i8(v, 0x30);
    cqrt_qram_store_i8_hl(M, a, v);
    assert(*(uint8_t *)(uintptr_t)a == (9 ^ 0x30));   /* the recorded xorc ran first, then the store, at the call */
    cqrt_invert_end();
    assert(mem(a, 1) == (9 ^ 0x30) && peek(v) == (9 ^ 0x30));
    printf("a store inside cqrt_invert with no tape region open: a flush point, as before: ok\n");
}

/* 5. The aborts, each in a forked child. */
static void first_run(void) { cqrt_keep_begin(1); cqrt_keep_i8(); cqrt_keep_i16(); cqrt_keep_end(); }
static void bad_width(void) { first_run(); cqrt_keep_begin(1); cqrt_keep_i8(); cqrt_keep_i8(); }
static void short_run(void) { first_run(); cqrt_keep_begin(1); cqrt_keep_i8(); cqrt_keep_end(); }
static void long_run(void) { first_run(); cqrt_keep_begin(1); cqrt_keep_i8(); cqrt_keep_i16(); cqrt_keep_i8(); }
static void take_closed(void) { first_run(); cqrt_keep_i8(); }
static void end_closed(void) { first_run(); cqrt_keep_end(); }
static void free_kept(void) { cqrt_keep_begin(1); cqrt_free((uint32_t)cqrt_keep_i8()); }
static void store_width(void) {   /* a store's slot is a take like any other */
    first_run(); cqrt_keep_begin(1);
    cqrt_qram_store_i16_hl(M, (uint64_t)(uintptr_t)buf, rail(1, 16, 0, 0));
}
static void inverse_only(void) {   /* an access through an address rail has no resolution before a forward run */
    uint32_t r = rail((uint64_t)(uintptr_t)buf, 64, 0, 2);
    cqrt_invert_begin(); cqrt_keep_begin(1); cqrt_qram_load_i8_unc((uint32_t)cqrt_keep_i8(), M, r); cqrt_keep_end(); cqrt_invert_end();
}
static int aborts(void (*f)(void)) {
    fflush(NULL);
    pid_t p = fork();
    assert(p >= 0);
    if (!p) { int fd = open("/dev/null", O_WRONLY); if (fd >= 0) dup2(fd, 2); f(); _exit(0); }
    int st;
    assert(waitpid(p, &st, 0) == p);
    return WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT;
}

int main(void) {
    M = cqrt_qram_alloc_i8(0);
    cqrt_qram_object((int64_t)(uintptr_t)buf, sizeof buf);
    regions();
    widths();
    for (int form = 0; form < 3; form++)
        for (int k = 0; k < CTLS; k++)
            for (uint32_t w = 8; w <= 64; w += 56) {
                once(form, k, w, 0);
                if (!form) once(form, k, w, 1);   /* through an address rail: an abort, inverse_only below */
                three(form, k, w);
            }
    printf("a store in a tape region, _hl, address rail and quantum address, i8 and i64, every control: forward then "
           "inverse, inverse first, three stores to one cell: the cell restored, every slot |0>: ok\n");
    for (int k = 0; k < CTLS; k++) copy_store(k);
    printf("a load into a tape rail, a store, the load again, then the inverse region: every tape rail |0>: ok\n");
    for (int i = 0; i < 4; i++) cqrt_qram_object((int64_t)(uintptr_t)(i == 0 ? oA : i == 1 ? oB : i == 2 ? oC : oP), i < 3 ? 64 : 8);
    for (int cv = 0; cv < 2; cv++)
        for (int plain = 0; plain < 2; plain++)
            for (int between = 0; between < 2; between++) repoint(cv, plain, between);
    printf("a pointer cell read then overwritten in the region: the inverse run's accesses take the forward run's bound, "
           "the identity with the control off and the cell repointed under !c in between, every tape rail |0>: ok\n");
    cqrt_qram_object((int64_t)(uintptr_t)oO, sizeof oO);
    object_note(21); object_note(9);
    printf("an in-place update at a quantum address, forward then inverse: a pointer cell of the same object keeps its note: ok\n");
    unchanged();
    assert(aborts(bad_width) && aborts(short_run) && aborts(long_run) && aborts(take_closed) && aborts(end_closed));
    assert(aborts(free_kept) && aborts(store_width) && aborts(inverse_only));
    assert(!aborts(first_run));
    printf("another width, a short or long later run, a take or end with no region open, cqrt_free of a tape rail: abort: ok\n");
    return 0;
}
