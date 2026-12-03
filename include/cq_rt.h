/* Runtime internals shared by the parts of libcq_backend.a: the
 * tri-valued bit, the qubit pool, the emitter and the handle table.
 * Process-global state, as the ABI has no context parameter; single-threaded.
 *
 * Every gate goes through the emitter, which folds classical operands per
 * NORTH_STAR's table and calls the nine __quantum__qis__* functions directly.
 *
 * Coinciding operands (the emitter never emits a gate with a repeated qubit):
 *   - CCX with both controls the same bit, or the same qubit: a & a = a, so it
 *     folds to CX(a, t).
 *   - A control that is the target (same bit, or same qubit index) in CX, CCX
 *     or Ry-ctl: hard error (abort), even when classical. t ^= t is not a
 *     reversible gate and the ABI never asks for it (§0, Aliasing).
 * "Same bit" means the same cq_bit pointer; two distinct classical bits are
 * independent and never coincide. */
#ifndef CQ_RT_H
#define CQ_RT_H
#include <stdint.h>
#include "cq_widths.h"

/* ---- The bit: exactly one of ZERO, ONE, Q(q). A constant's kind is its value. */
enum { CQ_BIT_ZERO = 0, CQ_BIT_ONE = 1, CQ_BIT_Q = 2 };
typedef struct { uint8_t kind; uint32_t q; } cq_bit;   /* q valid iff kind == CQ_BIT_Q */

static inline cq_bit cq_bit_const(int v)   { return (cq_bit){ (uint8_t)(v ? CQ_BIT_ONE : CQ_BIT_ZERO), 0 }; }
static inline int    cq_bit_is_q(cq_bit b) { return b.kind == CQ_BIT_Q; }

/* ---- The pool: LIFO free list over indices 0, 1, 2, ... Every free index is |0>. */
void     cq_soon(const cq_bit *b);      /* a hint: b (NULL: none) is in a gate soon (src/emit.c) */
/* Which backend the circuits are built for. CQ_RANK_DEPTH (the default): least depth, dense indices
 * 0, 1, 2, ... CQ_RANK_QEC: fewest T-consuming operations (docs/DEPTH.md), every Toffoli a temporary
 * AND, bit-sliced indices (src/emit.c). The build option CQ_RANK sets it; cq_rank_set changes it while
 * no qubit is taken (the depth tool measures both). */
enum { CQ_RANK_DEPTH, CQ_RANK_QEC, CQ_RANKS };
extern int cq_rank;
void     cq_rank_set(int rank);
uint32_t cq_pool_take(void);
void     cq_pool_give(uint32_t q);      /* caller guarantees q is back in |0> */
uint32_t cq_pool_live(void);            /* indices currently taken */
uint32_t cq_pool_minted(void);          /* distinct indices ever handed out */
void     cq_pool_each_free(void (*f)(uint32_t q));   /* f on every index that is handed out and free */

/* ---- The emitter. Controls are read only; targets may get a qubit. */
void cq_x     (cq_bit *t);
void cq_cx    (const cq_bit *c, cq_bit *t);
void cq_ccx   (const cq_bit *a, const cq_bit *b, cq_bit *t);
/* cq_ccx for a caller that undoes it later with cq_and_undo (a tape): where a CCX is emitted and t is a
 * classical ZERO, t takes a fresh qubit by and__body instead and 1 is returned; else as cq_ccx, 0.
 * cq_and_undo: and__adj, t back to the pool and a classical ZERO again (it holds a AND b: the caller
 * reversed everything after the cq_and). */
int  cq_and     (const cq_bit *a, const cq_bit *b, cq_bit *t);
void cq_and_undo(const cq_bit *a, const cq_bit *b, cq_bit *t);
void cq_ry    (double theta, cq_bit *t);
void cq_ry_ctl(double theta, const cq_bit *c, cq_bit *t);
void cq_rz    (double theta, cq_bit *t);
void cq_get_qubit(cq_bit *b);           /* classical -> Q: pool index, x if ONE; no-op on Q */
/* What a gate with qubit controls does to its target t, without the gate, for a caller that counts its gates
 * in bulk (cq_gates_bulk, src/qram.c): t takes a qubit if it has none, and the gate stamp. Returns 1 if t
 * was a classical ONE: the emitter's x on the new qubit is the caller's to count. Dense pool only. */
int  cq_target(cq_bit *t);
/* The n indices the next n takes would give, minting what the pool lacks; none is taken (the ancillas of
 * gates counted in bulk: the pool is as large as if they had been taken and given back). Dense pool only;
 * valid until the next take or give. */
const uint32_t *cq_pool_top(uint32_t n);

/* A qubit bit: m, index back to the pool, the bit becomes the outcome.
 * A classical bit: its value, no gate. */
int  cq_measure_bit(cq_bit *b);
/* A qubit bit: m, x on outcome 1, index back to the pool. Either way the bit ends ZERO. */
void cq_reset_bit(cq_bit *b);

/* ---- Rails and handles. A handle is the ABI's i32: 1, 2, 3, ... in order of
 * allocation, never reused (0 is reserved). Widths 1..CQ_RAIL_MAX_WIDTH. */
/* The widest width of CQ_WIDTHS: the size of a union with one char[bits] member per width. */
#define CQ_W_MEMBER_(name, bits) char name[bits];
union cq_widths_max_ { CQ_WIDTHS(CQ_W_MEMBER_) };
#undef CQ_W_MEMBER_
#define CQ_RAIL_MAX_WIDTH ((uint32_t)sizeof(union cq_widths_max_))
#define CQ_LIMBS ((CQ_RAIL_MAX_WIDTH + 63) / 64)   /* 64-bit limbs of the widest value */
/* A classical rail holding v mod 2^width. v is little-endian 64-bit limbs (bit i is
 * bit i % 64 of v[i / 64]); only the ceil(width/64) limbs that hold bits 0..width-1
 * are read, bits at and above width are ignored. v == NULL: 0. No qubit, no gate. */
int32_t  cq_rail_alloc(uint32_t width, const uint64_t *v);
cq_bit  *cq_rail_bits(int32_t h);       /* aborts on a bad or freed handle; stable until free */
uint32_t cq_rail_width(int32_t h);
void     cq_rail_free(int32_t h);       /* cq_reset_bit on every bit, then drop the handle */

/* ---- Cell handles (ABI §1.10 "Cell handle"): a handle with no bits of its own that names the low
 * width bits of the cells at addr. cq_cells binds it for one call and releases it after: cq_rail_bits
 * and cq_rail_note abort on one that is not bound, which is every position the ABI gives none.
 * shortcut: every cqrt_cell call takes a new slot, as every load does; return one handle per
 * (width, addr), which the ABI allows, if a long loop's slots ever matter. */
int32_t  cq_cell_alloc(uint32_t width, uint64_t addr);
int      cq_cell_addr(int32_t h, uint64_t *addr);    /* 0: not a cell handle; 1: one, not bound; 2: bound */
void     cq_cell_bind(int32_t h, int on);            /* on: bits, all 0; off: bits and note dropped, no gate */
/* Around one call, in = 1 before and 0 after, for the cell handles among h[j], j a bit of ro | rw
 * (src/bus.c). rw: the cells are swapped into the handle before and back after, with no gate, so the
 * overlay and the notes are those of the in-place form. ro: the handle's bits are the cells' own, as a
 * _hl load reads them; no cell changes. Aborts where two of them overlap and one is rw. */
void     cq_cells(const uint32_t *h, uint32_t ro, uint32_t rw, int in);

/* ---- Derivation notes (ABI §1.10 "Objects", src/note.c): a classical note beside a 64-bit rail naming
 * the objects its value derives from; never a gate. An entry names an object by its start when noted
 * (resolve it with cq_object_at at use: registrations merge); end = 1: the value is at or past that
 * object's end, so an access ignores the entry. n = -1: no note (unknown value, no rule, stale, not
 * 64 bits wide); n = 0: null, an empty note: the rail holds a pointer into no object (classical 0, or every source was; adds
 * nothing to a union) and an access at it reaches no cell. */
#define CQ_NOTE_MAX 4
typedef struct { uint64_t a; uint32_t end; } cq_note_ent;
typedef struct { int n; cq_note_ent e[CQ_NOTE_MAX]; } cq_note;
/* A QUANTUM cell carries a note too (the cell rule, cq_bus.h): a store or swap leaves the rail's with the
 * cells it can reach, and a load or a swap into a |0> rail takes the cells'. That note is the content
 * ("Data"), which every rail of any width has; only a 64-bit rail has an address note beside it, and a
 * content that reached a cell without one (a narrow copy) never becomes an address note by a plain load.
 * The valid note of rail h: an all-classical rail by the value rule; otherwise the stored note while the
 * rail's bits equal its snapshot and no gate has targeted one of its qubits since it was set. */
cq_note  cq_note_get(int32_t h);
cq_note  cq_note_content(int32_t h);                  /* ABI §1.10 "Data": what h can hold. n = 0 data, n > 0 bytes of a pointer into those objects, n < 0 unknown */
void     cq_content_set(int32_t h, const cq_note *c); /* after cq_note_set, if any */
cq_note  cq_content_all(const uint32_t *h, int n);    /* data if every one of the rails is, else unknown */
void     cq_note_set(int32_t h, const cq_note *t);   /* stores t with the snapshot and the gate stamp */
cq_note  cq_note_value(uint64_t v);                   /* the value rule */
cq_note  cq_note_union(cq_note a, cq_note b);
cq_note  cq_note_tpl(int op, const uint32_t *args);   /* template op (64 bits, forward) on args: the result's note */
int      cq_data(int32_t h);                          /* cq_note_content(h) is data */
int      cq_rail_zero(int32_t h);                     /* every bit classical 0 */
int      cq_note_zero(int32_t h);                     /* |0> for the note rules: cq_rail_zero, or a tape rail a later forward run took and nothing has written since */
void     cq_note_zero_set(int32_t h);
void     cq_rail_keep(int32_t h);                     /* h is a tape rail from now on: never freed (src/keep.c) */
int      cq_rail_kept(int32_t h);
int      cq_keep_open(void);                          /* a tape region is open (src/keep.c) */
uint64_t cq_keep_access(void);                        /* the open region's next address-rail access (src/keep.c), 0: no region */
int32_t  cq_keep_take(uint32_t w);                    /* cqrt_keep_<W>: the open tape's rail at the cursor, w bits */
void   **cq_rail_note(int32_t h);                     /* the note's storage in the rail slot (src/rails.c) */
uint64_t cq_gate_stamp(void);                         /* gates emitted so far (src/emit.c) */
uint64_t cq_qubit_stamp(uint32_t q);                  /* the stamp of the last gate that targeted q; 0: none */

/* ---- cq_invert (ABI §1.13, src/invert.c). Every reversible entry point packs its call into a
 * cq_call and hands it to cq_call_do: run now, or, inside an open region, recorded and run at the
 * outermost end, reversed, run(k, 1) for the inverse (only rotations differ: angle negated).
 * The call, not the gate, is recorded: a classical bit emits no gate. Handles are kept as
 * numbers (never reused), literals by value. */
typedef struct cq_call cq_call;
struct cq_call {
    void (*run)(const cq_call *k, int inv);
    const char *name;   /* noted as an operation when it runs (cq_op_begin); NULL: run notes itself */
    uint32_t h[6];      /* handles, as run reads them */
    uint32_t n[4];      /* small integers: width, op, flags */
    double   theta;
    uint64_t v[4];      /* a literal's limbs, or a classical address */
    uint8_t  ro, rw;    /* bit j: h[j] may be a cell handle, read only (ro) or the in-place target (rw) */
};
void cq_call_do(const cq_call *k);
int  cq_inv_open(void);               /* a region is open */
void cq_inv_flush(void);              /* a flush point: the recorded calls run forward, now */
void cq_inv_free(int32_t h);          /* cq_rail_free, after the outermost end inside a region */
/* A record that rail h[0] holds f(h[1..nh)) for template op: set right after o ^= f ran on a |0> h[0].
 * cq_hold_take: 1 if that is still so for these operands (by their bits, not their handles). The record is
 * dropped either way, and every record when a region's list has run. */
void cq_hold_set(int op, const uint32_t *h, int nh);
int  cq_hold_take(int op, const uint32_t *h, int nh);
void cq_copy(uint32_t c, int ctl, uint32_t s, uint32_t d, uint32_t w);   /* cqrt_copy_<W>[_controlled] */

/* ---- Operation notes for the gate backend (cq_gates.h, src/rails.c). The gates between begin and
 * end are operation `name` (with "_unc" appended if unc) on the rails h[0..nh); 0 entries are
 * skipped. Nested pairs are not noted. */
void cq_op_begin(const char *name, int unc, const uint32_t *h, int nh);
void cq_op_end(void);

#endif
