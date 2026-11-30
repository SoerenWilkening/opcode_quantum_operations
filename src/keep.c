/* Tape regions, cqrt_keep_begin/end and cqrt_keep_<W>: tape `id` is a list of rails that lives for the
 * shot. A region walks it with a cursor from 0: the tape's first run appends a fresh |0> rail per take,
 * every later run gets the rail of that position back, in whatever state it is. A bus store called in an
 * open region takes its slot the same way (src/bus.c), so a cqrt_invert region can undo it on the same
 * slot. Bookkeeping of the host execution: never a gate, and never recorded by cq_invert. */
#include <stdio.h>
#include <stdlib.h>
#include "cqrt.h"
#include "cq_rt.h"

typedef struct { int32_t id, *r; uint32_t n, cap; int ran; } tape;   /* ran: its first region has ended */
typedef struct { uint32_t t, cur; } region;                          /* t: index into tapes */
static tape    *tapes;
static region  *open;
static uint32_t ntapes, captapes, nopen, capopen;

static void die(const char *msg, int64_t v) {
    fprintf(stderr, "cq_runtime: tape region: %s (%lld)\n", msg, (long long)v);
    abort();
}
static void *grow(void *p, uint32_t *cap, uint32_t n, size_t sz) {
    if (n < *cap) return p;
    *cap = *cap ? 2 * *cap : 16;
    if (!(p = realloc(p, *cap * sz))) die("out of memory", *cap);
    return p;
}

void cqrt_keep_begin(int32_t id) {
    uint32_t t = 0;
    while (t < ntapes && tapes[t].id != id) t++;
    if (t == ntapes) {
        tapes = grow(tapes, &captapes, ntapes, sizeof *tapes);
        tapes[ntapes++] = (tape){ .id = id };
    }
    open = grow(open, &capopen, nopen, sizeof *open);
    open[nopen++] = (region){ t, 0 };
}

void cqrt_keep_end(void) {
    if (!nopen) die("cqrt_keep_end with no region open", 0);
    region g = open[--nopen];
    tape *t = &tapes[g.t];
    if (t->ran && g.cur != t->n) die("a later run ends with the cursor not at the tape's length, tape", t->id);
    t->ran = 1;
}

int cq_keep_open(void) { return nopen > 0; }

int32_t cq_keep_take(uint32_t w) {
    if (!nopen) die("cqrt_keep_<W> with no region open, width", w);
    region *g = &open[nopen - 1];
    tape *t = &tapes[g->t];
    if (g->cur == t->n) {
        if (t->ran) die("a later run takes more rails than the tape's first run, tape", t->id);
        t->r = grow(t->r, &t->cap, t->n, sizeof *t->r);
        t->r[t->n++] = cq_rail_alloc(w, NULL);
        cq_rail_keep(t->r[g->cur]);
    } else if (cq_rail_width(t->r[g->cur]) != w)
        die("a run takes a rail of another width than the tape's first run took at that position, tape", t->id);
    return t->r[g->cur++];
}

#define KEEP_(n, bits, ...) int32_t cqrt_keep_##n(void) { return cq_keep_take(bits); }
CQ_WIDTHS(KEEP_)
CQ_FP_WIDTHS(KEEP_)
