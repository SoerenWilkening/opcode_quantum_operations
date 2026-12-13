/* The counting backend's bulk path (src/qram.c, src/gates_count.c) against its own gate-by-gate count, and
 * its partial reports. One program of quantum-address accesses (loads, stores, swaps; plain and controlled;
 * i1, i8, i64; one object, two objects, the memory bound; aligned and overlapping leaves; classical and
 * quantum cells and values; a tape-region store and its inverse) runs in two forked children, so both see
 * the same addresses (the address side's gates depend on them): one in bulk, one with CQ_COUNT_GATE_BY_GATE.
 * The reports must agree on every line but depth, and the bulk depth must be no smaller. Then a child that
 * emits gates for ever: CQ_COUNT_EVERY writes a partial report, SIGTERM another, and the signal ends it.
 * Always asserts. */
#undef NDEBUG
#define _DEFAULT_SOURCE   /* usleep, setenv, kill: -std=c11 hides them on glibc */
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "cqrt.h"
#include "cq_bus.h"
#include "cq_gates.h"
#include "cq_template.h"

static _Alignas(64) uint8_t A[512], B[96], C[64];
static uint32_t M;
static uint64_t seed = 7;
static uint64_t rng(void) {   /* splitmix64 */
    uint64_t z = (seed += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
/* A w-bit rail holding v, bits [lo, hi) fresh qubits (no gate). */
static uint32_t rail(uint64_t v, uint32_t w, uint32_t lo, uint32_t hi) {
    int32_t h = cq_rail_alloc(w, &v);
    cq_bit *b = cq_rail_bits(h);
    for (uint32_t i = lo; i < hi; i++) { b[i] = cq_bit_const(0); cq_get_qubit(&b[i]); }
    return (uint32_t)h;
}
static uint32_t value(uint32_t w) {   /* classical, quantum, or both */
    uint32_t h = rail(rng(), w, 0, 0), k = (uint32_t)(rng() % 3);
    if (k && w == 1) cqrt_ry_i1(h, 0.3);
    if (k && w == 8) cqrt_ry_i8(h, 0.3);
    if (k == 1 && w == 64) cqrt_ry_i64(h, 0.3);
    if (k == 2 && w == 64) cq_get_qubit(&cq_rail_bits((int32_t)h)[rng() % 64]);
    return h;
}
/* An address: 0 into A at every byte, 1 into A aligned to 8, 2 into A or B by a qubit, 3 every bit a qubit
 * and A's note, 4 no note (the memory bound), 5 one leaf alone in each of two objects (classical flags). */
static uint32_t address(int kind) {
    uint64_t a = (uint64_t)(uintptr_t)A, b = (uint64_t)(uintptr_t)B;
    uint32_t off, p, c, r;
    switch (kind) {
    case 0: case 1:
        off = rail(0, 64, kind ? 3 : 0, 9);
        r = cq_template_add_i64_hl(off, a);
        cqrt_free(off);
        return r;
    case 2: case 5:
        off = rail(0, 64, 0, kind == 2 ? 6 : 0);
        c = cqrt_alloc_i1(0);
        cqrt_ry_i1(c, 0.4);
        p = cq_template_select_i64_ll(c, a, b);
        r = cq_template_add_i64(off, p);
        cqrt_free(off); cqrt_free(p); cqrt_free(c);
        return r;
    case 3:
        r = rail(0, 64, 0, 64);
        cq_note_set((int32_t)r, &(cq_note){ 1, { { a, 0 } } });
        return r;
    default:
        return rail((uint64_t)(uintptr_t)C, 64, 0, 5);
    }
}

static void program(void) {
    for (size_t i = 0; i < sizeof A; i++) A[i] = (uint8_t)rng();
    for (size_t i = 0; i < sizeof B; i++) B[i] = (uint8_t)rng();
    cqrt_qram_object((int64_t)(uintptr_t)A, sizeof A - 8);   /* an i64 at the last offsets reads past the object, inside the buffer */
    cqrt_qram_object((int64_t)(uintptr_t)B, sizeof B - 8);
    cqrt_qram_object((int64_t)(uintptr_t)C, sizeof C);
    M = cqrt_qram_alloc_i8(0);
    uint32_t c = cqrt_alloc_i1(0);
    cqrt_ry_i1(c, 0.5);
    for (int it = 0; it < 120; it++) {
        int kind = (int)(rng() % 6), op = (int)(rng() % 4), ctl = (int)(rng() & 1), wk = (int)(rng() % 3);
        uint32_t a = address(kind), w = wk == 0 ? 1 : wk == 1 ? 8 : 64, v = value(w), h;
        if (op == 0) {
            if (w == 1) h = ctl ? cqrt_qram_load_i1_controlled(c, M, a) : cqrt_qram_load_i1(M, a);
            else if (w == 8) h = ctl ? cqrt_qram_load_i8_controlled(c, M, a) : cqrt_qram_load_i8(M, a);
            else h = ctl ? cqrt_qram_load_i64_controlled(c, M, a) : cqrt_qram_load_i64(M, a);
            if (rng() & 1) {   /* and out again */
                if (w == 1) { if (ctl) cqrt_qram_load_i1_controlled_unc(h, c, M, a); else cqrt_qram_load_i1_unc(h, M, a); }
                else if (w == 8) { if (ctl) cqrt_qram_load_i8_controlled_unc(h, c, M, a); else cqrt_qram_load_i8_unc(h, M, a); }
                else if (ctl) cqrt_qram_load_i64_controlled_unc(h, c, M, a); else cqrt_qram_load_i64_unc(h, M, a);
            }
        } else if (op == 1) {   /* into a rail that is not |0> */
            if (w == 1) { if (ctl) cqrt_qram_load_i1_controlled_unc(v, c, M, a); else cqrt_qram_load_i1_unc(v, M, a); }
            else if (w == 8) { if (ctl) cqrt_qram_load_i8_controlled_unc(v, c, M, a); else cqrt_qram_load_i8_unc(v, M, a); }
            else if (ctl) cqrt_qram_load_i64_controlled_unc(v, c, M, a); else cqrt_qram_load_i64_unc(v, M, a);
        } else if (op == 2) {
            if (w == 1) { if (ctl) cqrt_qram_store_i1_controlled(c, M, a, v); else cqrt_qram_store_i1(M, a, v); }
            else if (w == 8) { if (ctl) cqrt_qram_store_i8_controlled(c, M, a, v); else cqrt_qram_store_i8(M, a, v); }
            else if (ctl) cqrt_qram_store_i64_controlled(c, M, a, v); else cqrt_qram_store_i64(M, a, v);
        } else {
            if (w == 1) { if (ctl) cqrt_qram_swap_i1_controlled(c, M, a, v); else cqrt_qram_swap_i1(M, a, v); }
            else if (w == 8) { if (ctl) cqrt_qram_swap_i8_controlled(c, M, a, v); else cqrt_qram_swap_i8(M, a, v); }
            else if (ctl) cqrt_qram_swap_i64_controlled(c, M, a, v); else cqrt_qram_swap_i64(M, a, v);
        }
    }
    /* A store in a tape region, forward and then inverted on its slot (tests/test_keep.c, form 2). */
    for (int w = 8; w <= 64; w += 56) {
        uint32_t v = value((uint32_t)w);
        for (int inv = 0; inv < 2; inv++) {
            if (inv) cqrt_invert_begin();
            cqrt_keep_begin(100 + w);
            uint32_t r = rail((uint64_t)(uintptr_t)C + 16, 64, 0, 2);
            if (w == 8) cqrt_qram_store_i8_controlled(c, M, r, v); else cqrt_qram_store_i64(M, r, v);
            cqrt_free(r);
            cqrt_keep_end();
            if (inv) cqrt_invert_end();
        }
    }
}

enum { LINES = 13 };   /* tests/count_expected.txt */
static int read_report(const char *path, char name[][16], unsigned long long *v) {
    FILE *f = fopen(path, "r");
    int n = 0;
    if (!f) return 0;
    while (n < LINES + 1 && fscanf(f, "%15s %llu", name[n], &v[n]) == 2) n++;
    fclose(f);
    return n;
}
static pid_t child(const char *out, const char *var, int spin) {
    pid_t p = fork();
    assert(p >= 0);
    if (p) return p;
    setenv("CQ_COUNT", out, 1);
    if (var) setenv(var, "1", 1);
    if (spin) for (;;) __quantum__qis__x__body(0);
    assert(cq_gates_bulk() == (var == NULL));
    program();
    exit(0);
}

int main(void) {
    char na[LINES + 1][16], nb[LINES + 1][16];
    unsigned long long a[LINES + 1], b[LINES + 1];
    int st;
    unsetenv("CQ_COUNT_GATE_BY_GATE"); unsetenv("CQ_COUNT_EVERY");
    pid_t p = child("count_bulk.a.out", NULL, 0), q = child("count_bulk.b.out", "CQ_COUNT_GATE_BY_GATE", 0);
    assert(waitpid(p, &st, 0) == p && WIFEXITED(st) && !WEXITSTATUS(st));
    assert(waitpid(q, &st, 0) == q && WIFEXITED(st) && !WEXITSTATUS(st));
    assert(read_report("count_bulk.a.out", na, a) == LINES && read_report("count_bulk.b.out", nb, b) == LINES);
    for (int i = 0; i < LINES; i++) {
        assert(!strcmp(na[i], nb[i]));
        if (strcmp(na[i], "depth")) assert(a[i] == b[i]);
        else { assert(a[i] >= b[i]); printf("depth: bulk %llu, gate by gate %llu\n", a[i], b[i]); }
    }
    /* t_ops, not ccx: under CQ_RANK=qec every Toffoli is a temporary AND (src/emit.c) and ccx is 0 */
    printf("gates %llu, ccx %llu, t_ops %llu, equal on every line but depth\n", a[0], a[3], a[10]);
    assert(!strcmp(na[0], "gates") && a[0] > 100000 && !strcmp(na[10], "t_ops") && a[10] > 10000);

    remove("count_bulk.p.out");
    p = child("count_bulk.p.out", "CQ_COUNT_EVERY", 1);
    int n = 0;
    for (int k = 0; k < 100 && n != LINES + 1; k++) { usleep(100000); n = read_report("count_bulk.p.out", na, a); }   /* the alarm's, within 10 s */
    assert(n == LINES + 1 && !strcmp(na[0], "partial") && a[0] == 1 && !strcmp(na[1], "gates") && a[1] > 0);
    assert(!kill(p, SIGTERM) && waitpid(p, &st, 0) == p && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);
    assert(read_report("count_bulk.p.out", nb, b) == LINES + 1 && !strcmp(nb[0], "partial") && b[1] >= a[1] && b[2] == b[1]);
    printf("partial reports: by alarm and on SIGTERM\n");
    return 0;
}
