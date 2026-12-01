/* Replay gate backend: one classical bit per qubit, gate and depth counters. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cq_gates.h"
#include "cq_replay.h"

static uint8_t  *bit;    /* per qubit: 0/1 */
static uint8_t  *seen;   /* per qubit: touched by a gate */
static uint32_t *when;   /* per qubit: layer of its last gate */
/* T layers (cq_replay.h), only while ttrack: per qubit the T layer of the last T-consuming operation
 * it waits for. An and__body reads and raises its whole index stretch, so the values sit in a segment
 * tree over [0, cap): tmx[i] is the largest value below node i, ttg[i] a raise of all of node i's range
 * (values only grow between resets, so a raise needs no push-down). */
static uint32_t *tmx, *ttg;
static size_t    cap;
static uint64_t  kinds[CQ_G_KINDS], total, nseen;
static uint32_t  depth, tchain, twide, ccx_tc, maxidx, setidx;   /* maxidx, setidx: highest index a gate or cq_replay_set_bit wrote since the reset */
static uint32_t *lvl;    /* per T layer: the and__body in it */
static size_t    nlvl;
static int       ttrack;
static double    angles[CQ_REPLAY_ANGLES];
static uint64_t  nrot;

static void rot(double th) { if (nrot < CQ_REPLAY_ANGLES) angles[nrot] = th; nrot++; }

static void die(const char *msg) {
    fprintf(stderr, "cq_replay: out-of-contract call: %s\n", msg);
    abort();
}

static uint32_t t_max(size_t l, size_t r) {   /* over the qubits l .. r */
    uint32_t v = 0;
    for (size_t i = (l + cap) >> 1; i; i >>= 1) if (ttg[i] > v) v = ttg[i];
    for (size_t i = (r + cap) >> 1; i; i >>= 1) if (ttg[i] > v) v = ttg[i];
    for (l += cap, r += cap + 1; l < r; l >>= 1, r >>= 1) {
        if (l & 1) { if (tmx[l] > v) v = tmx[l]; l++; }
        if (r & 1) { r--; if (tmx[r] > v) v = tmx[r]; }
    }
    return v;
}
static void t_raise(size_t l, size_t r, uint32_t v) {
    for (size_t i = (l + cap) >> 1; i; i >>= 1) if (tmx[i] < v) tmx[i] = v;
    for (size_t i = (r + cap) >> 1; i; i >>= 1) if (tmx[i] < v) tmx[i] = v;
    for (l += cap, r += cap + 1; l < r; l >>= 1, r >>= 1) {
        if (l & 1) { if (tmx[l] < v) tmx[l] = v; if (ttg[l] < v) ttg[l] = v; l++; }   /* tmx may hold v already: an end's ancestor */
        if (r & 1) { r--; if (tmx[r] < v) tmx[r] = v; if (ttg[r] < v) ttg[r] = v; }
    }
}
/* The tree for n qubits (a power of two), keeping the values of the cap there are. */
static void t_resize(size_t n) {
    uint32_t *mx = calloc(2 * n, sizeof *mx), *tg = calloc(2 * n, sizeof *tg);
    if (!mx || !tg) die("out of memory");
    for (size_t q = 0; tmx && q < cap; q++) mx[n + q] = t_max(q, q);
    for (size_t i = n - 1; i; i--) mx[i] = mx[2 * i] > mx[2 * i + 1] ? mx[2 * i] : mx[2 * i + 1];
    free(tmx); free(ttg);
    tmx = mx; ttg = tg;
}

static void grow(uint32_t q) {
    if ((size_t)q < cap) return;
    size_t n = cap ? cap : 64;
    while (n <= q) n *= 2;
    bit = realloc(bit, n); seen = realloc(seen, n); when = realloc(when, n * sizeof *when);
    if (!bit || !seen || !when) die("out of memory");
    memset(bit + cap, 0, n - cap); memset(seen + cap, 0, n - cap);
    memset(when + cap, 0, (n - cap) * sizeof *when);
    if (ttrack) t_resize(n);
    cap = n;
}

/* Count one gate on qubits qs[0..n): layer = 1 + max of their times. */
static void gate(cq_gate_kind k, const uint32_t *qs, int n) {
    uint32_t layer = 0, tc = 0;
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (qs[i] == qs[j]) die("repeated qubit in one gate");
    for (int i = 0; i < n; i++) { grow(qs[i]); if (when[qs[i]] > layer) layer = when[qs[i]]; }
    layer++;
    if (ttrack) {
        uint32_t lo = qs[0], hi = qs[0];
        for (int i = 1; i < n; i++) { if (qs[i] < lo) lo = qs[i]; if (qs[i] > hi) hi = qs[i]; }
        if (k == CQ_G_AND) tc = t_max(lo, hi);
        else for (int i = 0; i < n; i++) { uint32_t v = t_max(qs[i], qs[i]); if (v > tc) tc = v; }
        if (k == CQ_G_CCX) { if (ccx_tc > tc) tc = ccx_tc; ccx_tc = ++tc; }      /* never beside another ccx */
        if (k == CQ_G_AND) {                                                     /* beside ANDs on disjoint stretches only */
            do {
                if (++tc >= nlvl) {
                    size_t m = nlvl ? 2 * nlvl : 64;
                    if (!(lvl = realloc(lvl, m * sizeof *lvl))) die("out of memory");
                    memset(lvl + nlvl, 0, (m - nlvl) * sizeof *lvl);
                    nlvl = m;
                }
            } while (lvl[tc] == CQ_REPLAY_T_WIDE);
            if (++lvl[tc] > twide) twide = lvl[tc];
        }
        if (tc > tchain) tchain = tc;
        if (k == CQ_G_AND) t_raise(lo, hi, tc);
        else for (int i = 0; i < n; i++) t_raise(qs[i], qs[i], tc);
    }
    for (int i = 0; i < n; i++) {
        when[qs[i]] = layer;
        if (!seen[qs[i]]) { seen[qs[i]] = 1; nseen++; }
        if (qs[i] > maxidx) maxidx = qs[i];
    }
    if (layer > depth) depth = layer;
    kinds[k]++; total++;
}

void __quantum__qis__x__body(uint32_t q) { gate(CQ_G_X, &q, 1); bit[q] ^= 1; }
void __quantum__qis__cnot__body(uint32_t c, uint32_t t) {
    uint32_t qs[] = {c, t}; gate(CQ_G_CNOT, qs, 2); bit[t] ^= bit[c];
}
void __quantum__qis__ccx__body(uint32_t a, uint32_t b, uint32_t t) {
    uint32_t qs[] = {a, b, t}; gate(CQ_G_CCX, qs, 3); bit[t] ^= bit[a] & bit[b];
}
void __quantum__qis__and__body(uint32_t a, uint32_t b, uint32_t t) {
    uint32_t qs[] = {a, b, t}; gate(CQ_G_AND, qs, 3);
    if (bit[t]) die("and__body on a target that is not 0");
    bit[t] = bit[a] & bit[b];
}
void __quantum__qis__and__adj(uint32_t a, uint32_t b, uint32_t t) {
    uint32_t qs[] = {a, b, t}; gate(CQ_G_AND_ADJ, qs, 3);
    if (bit[t] != (bit[a] & bit[b])) die("and__adj on a target that is not a AND b");
    bit[t] = 0;
}
void __quantum__qis__ry__body(double th, uint32_t q) { rot(th); gate(CQ_G_RY, &q, 1); }
void __quantum__qis__ry__ctl(double th, uint32_t c, uint32_t t) {
    uint32_t qs[] = {c, t}; rot(th); gate(CQ_G_RY_CTL, qs, 2);
}
void __quantum__qis__rz__body(double th, uint32_t q) { rot(th); gate(CQ_G_RZ, &q, 1); }
int __quantum__qis__m__body(uint32_t q) { gate(CQ_G_M, &q, 1); return bit[q]; }

void cq_replay_reset(void) {   /* only up to the highest index written: a reset after one huge circuit stays cheap */
    size_t n = (size_t)(maxidx > setidx ? maxidx : setidx) + 1;
    if (n > cap) n = cap;
    memset(bit, 0, n); memset(seen, 0, n); memset(when, 0, n * sizeof *when);
    for (size_t l = cap, r = cap + n; tmx && l; l >>= 1, r = (r + 1) >> 1) {   /* the nodes over the first n qubits */
        memset(tmx + l, 0, (r - l) * sizeof *tmx); memset(ttg + l, 0, (r - l) * sizeof *ttg);
    }
    memset(kinds, 0, sizeof kinds); total = nseen = nrot = 0; depth = tchain = twide = ccx_tc = maxidx = setidx = 0;
    if (nlvl) memset(lvl, 0, nlvl * sizeof *lvl);
}
int cq_replay_get_bit(uint32_t q) { return (size_t)q < cap ? bit[q] : 0; }
void cq_replay_set_bit(uint32_t q, int v) { grow(q); bit[q] = v != 0; if (q > setidx) setidx = q; }
uint64_t cq_replay_gates(void) { return total; }
uint64_t cq_replay_gates_of(cq_gate_kind k) { return kinds[k]; }
uint32_t cq_replay_depth(void) { return depth; }
uint64_t cq_replay_t_ops(void) { return kinds[CQ_G_CCX] + kinds[CQ_G_AND]; }
void cq_replay_t_track(int on) {   /* off: no tree, so grow() and the reset need not keep one in step */
    ttrack = on;
    if (!on) { free(tmx); free(ttg); tmx = ttg = NULL; }
    else if (!tmx && cap) t_resize(cap);
}
uint32_t cq_replay_t_chain(void) { return tchain; }
uint32_t cq_replay_t_wide(void) { return twide; }
uint32_t cq_replay_qubits(void) { return (uint32_t)nseen; }
uint32_t cq_replay_max_index(void) { return maxidx; }
double cq_replay_angle(uint64_t i) {
    if (i >= nrot || i >= CQ_REPLAY_ANGLES) die("no logged rotation at that index");
    return angles[i];
}
