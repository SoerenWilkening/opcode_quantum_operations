/* cqrt_invert_begin/end, BACKEND_ABI §1.13 and CR rule 17.
 *
 * One flat list of recorded calls and a stack of region starts. A call recorded inside a region
 * is run when the outermost region ends: `end` reverses the innermost region's slice of the list
 * and flips each call's inverse flag, so a nested region inside an inverted one comes out
 * forward again (two reversals, two flips). What is not recorded takes effect at its call:
 * allocations (the result rail of a recorded template or load too), push/pop, tape bookkeeping.
 * A measurement, a bus store and an effect entry performed at its call are flush points: every
 * call recorded so far, in every open region, runs forward first. A free is held until the list
 * runs (run_all). */
#include <stdio.h>
#include <stdlib.h>
#include "cqrt.h"
#include "cq_rt.h"

typedef struct { cq_call k; int inv; } rec;
static rec      *recs;
static uint32_t  nrecs, caprecs, *starts, depth, capstarts;
static int32_t  *frees;
static uint32_t  nfrees, capfrees;

static void *grow(void *p, uint32_t *cap, uint32_t n, size_t sz) {
    if (n < *cap) return p;
    *cap = *cap ? 2 * *cap : 64;
    if (!(p = realloc(p, *cap * sz))) { fprintf(stderr, "cq_runtime: invert: out of memory\n"); abort(); }
    return p;
}

int cq_inv_open(void) { return depth > 0; }

/* ---- Holds (cq_rt.h): the bits of h[0..nh) when h[0] was seen to hold f(h[1..]), and the gate stamp. The
 * record is true while those rails have these bits and no gate has targeted one of their qubits since (the
 * emitter's stamps, as for a derivation note), whatever else ran; so a literal's rail matches by value.
 * shortcut: a flat list searched from the end (regions nest, so the match is the last one); index it by o
 * if a region ever undoes thousands of results in the order it made them. */
typedef struct { uint32_t o, n; int op; uint64_t stamp; cq_bit *b; } hold;
static hold    *holds;
static uint32_t nholds, capholds;

void cq_hold_set(int op, const uint32_t *h, int nh) {
    hold x = { h[0], 0, op, cq_gate_stamp() + 1, NULL };
    for (int j = 0; j < nh; j++) x.n += cq_rail_width((int32_t)h[j]);
    if (!(x.b = malloc(x.n * sizeof *x.b))) { fprintf(stderr, "cq_runtime: invert: out of memory\n"); abort(); }
    for (int j = 0, k = 0; j < nh; j++)
        for (uint32_t i = 0, w = cq_rail_width((int32_t)h[j]); i < w; i++) x.b[k++] = cq_rail_bits((int32_t)h[j])[i];
    holds = grow(holds, &capholds, nholds, sizeof *holds);
    holds[nholds++] = x;
}

int cq_hold_take(int op, const uint32_t *h, int nh) {
    for (uint32_t i = nholds; i-- > 0; ) {
        if (holds[i].o != h[0]) continue;
        hold x = holds[i];
        holds[i] = holds[--nholds];
        uint32_t k = 0;
        int ok = x.op == op;
        for (int j = 0; ok && j < nh; j++) {
            const cq_bit *b = cq_rail_bits((int32_t)h[j]);
            for (uint32_t q = 0, w = cq_rail_width((int32_t)h[j]); ok && q < w; q++, k++)
                ok = k < x.n && b[q].kind == x.b[k].kind && (!cq_bit_is_q(b[q]) || (b[q].q == x.b[k].q && cq_qubit_stamp(b[q].q) < x.stamp));
        }
        free(x.b);
        return ok && k == x.n;
    }
    return 0;
}

static void run(const cq_call *k, int inv) {
    cq_cells(k->h, k->ro, k->rw, 1);   /* a cell handle means its cells as they are when the call runs */
    if (k->name) cq_op_begin(k->name, 0, k->h, 6);
    k->run(k, inv);
    if (k->name) cq_op_end();
    cq_cells(k->h, k->ro, k->rw, 0);
}

void cq_call_do(const cq_call *k) {
    if (!depth) { run(k, 0); return; }
    recs = grow(recs, &caprecs, nrecs, sizeof *recs);
    recs[nrecs++] = (rec){ *k, 0 };
}

/* Runs the whole list in order and empties it; depth 0 meanwhile, so the calls execute. A held free is
 * performed right after the last listed call that names its rail, so the next rail reuses the qubits (a
 * rail freed in a region is back at |0> there in either direction); one no listed call names waits for
 * the end of the list. */
typedef struct { int32_t h; uint32_t at; } held;
static int by_at(const void *a, const void *b) { uint32_t x = ((const held *)a)->at, y = ((const held *)b)->at; return (x > y) - (x < y); }

static void run_all(void) {
    uint32_t d = depth, f = 0;
    held *hs = nfrees ? malloc(nfrees * sizeof *hs) : NULL;
    if (nfrees && !hs) { fprintf(stderr, "cq_runtime: invert: out of memory\n"); abort(); }
    for (uint32_t j = 0; j < nfrees; j++) {
        hs[j] = (held){ frees[j], nrecs };
        for (uint32_t i = nrecs; i-- > 0 && hs[j].at == nrecs; )
            for (int q = 0; q < 6; q++) if (recs[i].k.h[q] == (uint32_t)frees[j]) { hs[j].at = i; break; }
    }
    if (nfrees) qsort(hs, nfrees, sizeof *hs, by_at);
    depth = 0;
    for (uint32_t i = 0; i < nrecs; i++) {
        run(&recs[i].k, recs[i].inv);
        while (f < nfrees && hs[f].at == i) cq_rail_free(hs[f++].h);
    }
    while (f < nfrees) cq_rail_free(hs[f++].h);
    free(hs);
    while (nholds) free(holds[--nholds].b);
    nfrees = 0;
    nrecs = 0;
    depth = d;
    for (uint32_t i = 0; i < d; i++) starts[i] = 0;
}

void cq_inv_flush(void) { if (depth) run_all(); }

void cq_inv_free(int32_t h) {
    if (!depth) { cq_rail_free(h); return; }
    frees = grow(frees, &capfrees, nfrees, sizeof *frees);
    frees[nfrees++] = h;
}

void cqrt_invert_begin(void) {
    starts = grow(starts, &capstarts, depth, sizeof *starts);
    starts[depth++] = nrecs;
}

void cqrt_invert_end(void) {
    if (!depth) { fprintf(stderr, "cq_runtime: cqrt_invert_end without an open region\n"); abort(); }
    uint32_t s = starts[--depth];
    for (uint32_t i = s, j = nrecs; i < j--; i++) { rec t = recs[i]; recs[i] = recs[j]; recs[j] = t; }
    for (uint32_t i = s; i < nrecs; i++) recs[i].inv ^= 1;
    if (depth) return;
    run_all();
}
