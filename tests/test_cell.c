/* The cell handle, BACKEND_ABI §1.10 "Cell handle" (cqrt_cell_<W>): the call costs nothing, a
 * read-only use reads the cells with no copy, an in-place gate or a measurement acts on the cells as
 * the swap form does, the bus at an address rail reaches the same qubits, and every "Never" use
 * aborts with a message naming the cell handle. Replay backend; always asserts. */
#undef NDEBUG
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "cqrt.h"
#include "cq_template.h"
#include "cq_bus.h"
#include "cq_replay.h"

static uint32_t M;
static _Alignas(16) uint8_t mem[256];
#define AT(i) ((uint64_t)(uintptr_t)&mem[i])

/* A w-bit rail whose bits are all qubits holding v, set through replay: no gate. */
static uint32_t qrail(uint64_t v, uint32_t w) {
    int32_t h = cq_rail_alloc(w, NULL);
    cq_bit *b = cq_rail_bits(h);
    for (uint32_t i = 0; i < w; i++) { cq_get_qubit(&b[i]); cq_replay_set_bit(b[i].q, (int)(v >> i & 1)); }
    return (uint32_t)h;
}
/* The low 64 bits a rail holds, read from replay, not measured. */
static uint64_t peek(uint32_t h) {
    const cq_bit *b = cq_rail_bits((int32_t)h);
    uint64_t v = 0;
    for (uint32_t i = 0; i < cq_rail_width((int32_t)h) && i < 64; i++)
        v |= (uint64_t)(cq_bit_is_q(b[i]) ? cq_replay_get_bit(b[i].q) : b[i].kind) << i;
    return v;
}
static int classical(uint32_t h) {
    const cq_bit *b = cq_rail_bits((int32_t)h);
    for (uint32_t i = 0; i < cq_rail_width((int32_t)h); i++) if (cq_bit_is_q(b[i])) return 0;
    return 1;
}
static int is_quantum(uint64_t a) { cq_bit b[8]; return cq_cell_read(a, b); }
/* What the cells at a hold, through a load copy. */
static uint64_t cell_i8(uint64_t a) { uint32_t l = cqrt_qram_load_i8_hl(M, a); uint64_t v = peek(l); cqrt_qram_load_i8_hl_unc(l, M, a); cqrt_free(l); return v; }
/* Makes the i8 cell at a QUANTUM, holding v. */
static void qcell(uint64_t a, uint64_t v) { uint32_t p = qrail(v, 8); cqrt_qram_swap_i8_hl(M, a, p); cqrt_free(p); }

typedef struct { uint64_t k[CQ_G_KINDS]; uint32_t depth, qubits; } cost;
static cost now(void) {
    cost c = { { 0 }, cq_replay_depth(), cq_replay_qubits() };
    for (int k = 0; k < CQ_G_KINDS; k++) c.k[k] = cq_replay_gates_of((cq_gate_kind)k);
    return c;
}

/* ---- Every width: the call itself, a read and an in-place gate on HOST cells. */
static const struct { const char *n; uint32_t bits; uint32_t (*cell)(uint32_t, uint64_t); } T[] = {
#define C_(n, bits, ...) { #n, bits, cqrt_cell_##n },
    CQ_WIDTHS(C_) CQ_FP_WIDTHS(C_)
};

static void check_widths(void) {
    for (unsigned t = 0; t < sizeof T / sizeof *T; t++) {
        uint32_t w = T[t].bits, s = (w + 7) / 8, minted = cq_pool_minted(), live = cq_pool_live();
        uint64_t g = cq_gate_stamp(), a;
        for (unsigned i = 0; i < sizeof mem; i++) mem[i] = (uint8_t)(i * 29 + 7);
        /* The call: no gate, no qubit, nothing read (the address is not mapped), a handle of width W. */
        uint32_t far = T[t].cell(M, 8), h = T[t].cell(M, AT(0)), d = T[t].cell(M, AT(64));
        assert(far && h && d && cq_rail_width((int32_t)h) == w && cq_cell_addr((int32_t)h, &a) == 1 && a == AT(0));
        /* A source: r ^= the cells; an unreadable address reads 0 and gets no overlay cell. */
        uint32_t r = (uint32_t)cq_rail_alloc(w, NULL), z = (uint32_t)cq_rail_alloc(w, NULL);
        cq_copy(0, 0, h, r, w);
        cq_copy(0, 0, far, z, w);
        const cq_bit *rb = cq_rail_bits((int32_t)r);
        for (uint32_t i = 0; i < w; i++) assert(rb[i].kind == (mem[i / 8] >> (i % 8) & 1));
        assert(cq_rail_zero((int32_t)z) && !is_quantum(8));
        /* A destination: the cells ^= r in place; the high bits of the last cell stay. */
        uint8_t before[32];
        memcpy(before, &mem[64], s);
        cq_copy(0, 0, r, d, w);
        for (uint32_t i = 0; i < 8 * s; i++)
            assert((mem[64 + i / 8] >> (i % 8) & 1) == ((before[i / 8] >> (i % 8) & 1) ^ (i < w ? mem[i / 8] >> (i % 8) & 1 : 0)));
        for (uint32_t j = 0; j < s; j++) assert(!is_quantum(AT(j)) && !is_quantum(AT(64 + j)));
        assert(cq_gate_stamp() == g && cq_pool_minted() == minted && cq_pool_live() == live);
        cqrt_free(r); cqrt_free(z);
    }
    printf("cqrt_cell_<W>, %u widths: no gate, no qubit; HOST cells read and updated in place: ok\n", (unsigned)(sizeof T / sizeof *T));
}

/* ---- 1. A controlled Ry on a cell handle against the swap form, then a load copy and a measurement. */
static cost ry_form(int cell, uint64_t a, double *angle, int *m, int *quantum) {
    cq_replay_reset();
    uint32_t c = qrail(1, 1);
    if (cell) cqrt_ry_i1_controlled(c, cqrt_cell_i1(M, a), 0.7);
    else {
        uint32_t t = cqrt_alloc_i1(0);
        cqrt_qram_swap_i1_hl(M, a, t);
        cqrt_ry_i1_controlled(c, t, 0.7);
        cqrt_qram_swap_i1_hl(M, a, t);
        cqrt_free(t);
    }
    *quantum = is_quantum(a);
    uint32_t l = cqrt_qram_load_i1_hl(M, a);
    *angle = cq_replay_angle(0);
    *m = cqrt_measure_i1(l);
    cost k = now();
    cqrt_free(l); cqrt_free(c);
    return k;
}
static void check_ry(void) {
    for (int v = 0; v < 2; v++) {
        double th[2];
        int m[2], q[2];
        mem[0] = mem[1] = (uint8_t)(0xa4 | v);   /* the i1 is bit 0; the other seven bits stay */
        cost sw = ry_form(0, AT(0), &th[0], &m[0], &q[0]), ce = ry_form(1, AT(1), &th[1], &m[1], &q[1]);
        assert(!memcmp(&sw, &ce, sizeof sw) && th[0] == th[1] && m[0] == m[1] && q[0] && q[1]);
        assert(ce.k[CQ_G_RY_CTL] == 1 && ce.k[CQ_G_CNOT] == 1 && ce.k[CQ_G_M] == 1 && !ce.k[CQ_G_CCX]);   /* the Ry, the copy, m */
    }
    printf("1. ry_i1_controlled on a cell handle = the swap form, gate for gate: ok\n");
}

/* ---- 2. A cell handle as a template's control and as the source of an in-place add. */
static void check_readonly(void) {
    for (int cell = 0; cell < 2; cell++) {
        static cost k[2];
        memset(mem, 0, sizeof mem);
        qcell(AT(0), 1);    /* select's condition: bit 0 */
        qcell(AT(1), 23);   /* the addend */
        uint32_t d = qrail(100, 8);
        cq_replay_reset();
        cq_replay_set_bit(cq_rail_bits((int32_t)d)[0].q, 0);   /* reset cleared the prepared values: put them back */
        uint64_t dv = 100;
        for (uint32_t i = 0; i < 8; i++) cq_replay_set_bit(cq_rail_bits((int32_t)d)[i].q, (int)(dv >> i & 1));
        cq_bit cb[8];
        cq_cell_read(AT(0), cb); cq_replay_set_bit(cb[0].q, 1);
        cq_cell_read(AT(1), cb); for (int i = 0; i < 8; i++) cq_replay_set_bit(cb[i].q, 23 >> i & 1);
        uint32_t c = cell ? cqrt_cell_i1(M, AT(0)) : cqrt_qram_load_i1_hl(M, AT(0));
        uint32_t s = cell ? cqrt_cell_i8(M, AT(1)) : cqrt_qram_load_i8_hl(M, AT(1));
        uint32_t o = cq_template_select_i8_ll(c, 5, 9);
        assert(peek(o) == 5);
        cqrt_add_i8(s, d);
        assert(peek(d) == 123);
        cq_template_select_i8_ll_unc(o, c, 5, 9);
        assert(peek(o) == 0);
        k[cell] = now();
        assert(cell_i8(AT(1)) == 23 && is_quantum(AT(0)) && is_quantum(AT(1)));   /* the cells are as they were */
        cqrt_free(o); cqrt_free(d);
        if (!cell) { cqrt_qram_load_i1_hl_unc(c, M, AT(0)); cqrt_qram_load_i8_hl_unc(s, M, AT(1)); cqrt_free(c); cqrt_free(s); }
        if (cell) {   /* the load copies cost 1 + 8 CX and 9 qubits; nothing else differs */
            cost x = k[0];
            x.k[CQ_G_CNOT] -= 9;
            x.qubits -= 9;
            assert(!memcmp(x.k, k[1].k, sizeof x.k) && x.qubits == k[1].qubits && k[1].depth <= k[0].depth);
        }
    }
    printf("2. select_i8_ll's control and add_i8's source as cell handles = the load copies, minus the copy gates: ok\n");
}

/* ---- 3. The bus at an address rail reaches the qubits a gate on a cell handle left. */
static void check_bus(void) {
    /* Cells no earlier check made QUANTUM: the overlay outlives a memset. */
    memset(mem, 0, sizeof mem);
    mem[33] = 0x41;
    cqrt_qram_object((int64_t)AT(32), 2);
    uint32_t s = qrail(0x3c, 8), h = cqrt_cell_i8(M, AT(33));
    cqrt_copy_i8(s, h);                       /* the cell ^= 0x3c, QUANTUM now */
    assert(is_quantum(AT(33)));
    uint32_t r = cqrt_alloc_i64(AT(32));       /* the address: bit 0 a qubit holding 1 */
    cq_bit *rb = cq_rail_bits((int32_t)r);
    cq_get_qubit(&rb[0]);
    cq_replay_set_bit(rb[0].q, 1);
    uint32_t l = cqrt_qram_load_i8(M, r);
    assert(peek(l) == (0x41 ^ 0x3c));
    cqrt_qram_load_i8_unc(l, M, r);
    /* And back: what a swap at the address rail put there is what the cell handle reads. */
    uint32_t v = qrail(0x77, 8), o = cqrt_alloc_i8(0);
    cqrt_qram_swap_i8(M, r, v);
    cqrt_copy_i8(h, o);
    assert(peek(o) == 0x77 && peek(v) == (0x41 ^ 0x3c));
    printf("3. a quantum-address load sees the gate on the cell handle, and the handle the bus's swap: ok\n");
}

/* ---- 4. A HOST cell through a cell handle: classical, no qubit, no gate. */
static const uint8_t rodata = 0x2a;
static void check_host(void) {
    static uint8_t g = 0x2a;
    uint64_t a = (uint64_t)(uintptr_t)&g, ro = (uint64_t)(uintptr_t)&rodata;
    uint32_t minted = cq_pool_minted(), live = cq_pool_live();
    uint64_t stamp = cq_gate_stamp();
    uint32_t h = cqrt_cell_i8(M, a), hr = cqrt_cell_i8(M, ro);
    uint32_t o = cq_template_add_i8_hl(hr, 1), d = cqrt_alloc_i8(0);
    cqrt_copy_i8(hr, d);
    assert(classical(o) && peek(o) == 0x2b && classical(d) && peek(d) == 0x2a);
    assert(!is_quantum(ro));                 /* read only: the cell stays HOST, nothing is written */
    assert(cqrt_measure_i8(h) == 0x2a && !is_quantum(a) && g == 0x2a);
    cqrt_addc_i8(h, 3);                      /* classical-valued in place: the host byte, still HOST */
    cqrt_xorc_i8(h, 0x80);
    assert(g == 0xad && !is_quantum(a));
    g = 0xfe;
    cqrt_not_i1(cqrt_cell_i1(M, a));         /* bit 0; the high bits stay */
    assert(g == 0xff && !is_quantum(a));
    cqrt_invert_begin();                     /* resolved when the call runs: here, inverted, -5 */
    g = 0x10;
    cqrt_addc_i8(h, 5);
    assert(g == 0x10);
    cqrt_invert_end();
    assert(g == 0x0b);
    assert(cq_gate_stamp() == stamp && cq_pool_minted() == minted && cq_pool_live() == live);
    /* A measurement of a QUANTUM cell through the handle leaves it HOST, holding the outcome. */
    qcell(a, 0x35);
    assert(is_quantum(a) && cqrt_measure_i8(h) == 0x35 && !is_quantum(a) && g == 0x35);
    printf("4. HOST cells through a cell handle stay classical: no qubit, no gate: ok\n");
}

/* ---- 5. Never: each in a forked child that must abort naming the cell handle. */
static uint32_t H8, H1, H64;
static void n_swap_h(void)   { cqrt_qram_swap_i8_hl(M, AT(56), H8); }
static void n_store_v(void)  { cqrt_qram_store_i8_hl(M, AT(56), H8); }
static void n_load_addr(void){ cqrt_qram_load_i8(M, H64); }
static void n_load_c(void)   { cqrt_qram_load_i8_hl_controlled(H1, M, AT(56)); }
static void n_load_unc(void) { cqrt_qram_load_i8_hl_unc(H8, M, AT(56)); }
static void n_pointer(void)  { cqrt_qram_pointer(H64); }
static void n_tape(void)     { cqrt_tape_write_i8(cqrt_tape_alloc(), H8); }
static void n_effect(void)   { cqrt_tape_effect_controlled(H1, cqrt_tape_alloc(), "abs", 0); }
static void n_result(void)   { cq_template_add_i8_unc(H8, cqrt_alloc_i8(1), cqrt_alloc_i8(2)); }
static void n_free(void)     { cqrt_free(H8); }
static void n_same(void)     { cqrt_add_i8(H8, H8); }
static void n_overlap(void)  { cqrt_copy_i8(cqrt_cell_i16(M, AT(48) - 1), H8); }   /* i16 at -1 covers its first cell */
static void n_xor(void)      { cqrt_xor_i1(H1, cqrt_cell_i1(M, AT(48))); }
static void n_region(void)   { cqrt_invert_begin(); cqrt_qram_swap_i8_hl(M, AT(56), H8); cqrt_invert_end(); }
static void n_bus(void)      { cqrt_cell_i8(M + 1, AT(48)); }

static void never(const char *what, void (*f)(void), const char *msg) {
    int p[2], st;
    char err[512] = "";
    fflush(NULL);
    assert(!pipe(p));
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) { dup2(p[1], 2); close(p[0]); f(); _exit(0); }
    close(p[1]);
    for (ssize_t n, at = 0; at < (ssize_t)sizeof err - 1 && (n = read(p[0], err + at, sizeof err - 1 - (size_t)at)) > 0; at += n) {}
    close(p[0]);
    assert(waitpid(pid, &st, 0) == pid);
    if (!(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT && strstr(err, msg))) { fprintf(stderr, "never: %s: status %d, stderr: %s\n", what, st, err); abort(); }
}
static void check_never(void) {
    H8 = cqrt_cell_i8(M, AT(48)); H1 = cqrt_cell_i1(M, AT(48)); H64 = cqrt_cell_i64(M, AT(64));
#define N_(f) never(#f, f, "cell handle")
    N_(n_swap_h); N_(n_store_v); N_(n_load_addr); N_(n_load_c); N_(n_load_unc); N_(n_pointer);
    N_(n_tape); N_(n_effect); N_(n_result); N_(n_free); N_(n_same); N_(n_overlap); N_(n_xor); N_(n_region);
    never("n_bus", n_bus, "not the bus handle");
    /* Overlapping operands that are both read-only are fine. */
    mem[48] = 21;
    uint32_t o = cq_template_add_i8(H8, H8);
    assert(peek(o) == 42);
    printf("5. Never: a bus access, a tape or effect entry, a template's result, free, overlapping operands: all abort: ok\n");
}

int main(void) {
    M = cqrt_qram_alloc_i8(0);
    check_widths();
    check_ry();
    check_readonly();
    check_bus();
    check_host();
    check_never();
    return 0;
}
