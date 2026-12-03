/* The operations the library emits: NORTH_STAR's seven and the temporary AND with its measured
 * uncompute. The library archives define none of them; a gate backend (libcq_gates_replay.a, or
 * any other) does. */
#ifndef CQ_GATES_H
#define CQ_GATES_H
#include <stdint.h>

void __quantum__qis__x__body   (uint32_t q);
void __quantum__qis__cnot__body(uint32_t control, uint32_t target);
void __quantum__qis__ccx__body (uint32_t c1, uint32_t c2, uint32_t target);
/* Temporary AND (Gidney, arXiv:1709.06648), as libqec_qir.a exports it. body: target := a AND b, the
 * target must be |0> and not in use. adj: the uncompute of a target holding a AND b (a measurement and
 * a classically controlled CZ inside the gate backend; no T state); the target is |0> and free after.
 * The library emits them for a Toffoli that writes a fresh work bit which its tape later undoes
 * (src/kernels/adder.c); a backend with no cheaper form defines both as ccx. */
void __quantum__qis__and__body (uint32_t a, uint32_t b, uint32_t target);
void __quantum__qis__and__adj  (uint32_t a, uint32_t b, uint32_t target);
void __quantum__qis__ry__body  (double theta, uint32_t q);
void __quantum__qis__ry__ctl   (double theta, uint32_t control, uint32_t target);
void __quantum__qis__rz__body  (double theta, uint32_t q);
int  __quantum__qis__m__body   (uint32_t q); /* outcome, 0 or 1 */

/* Optional: operation notes, for a gate backend that draws operations (src/gates_trace.c).
 * libcq_backend.a holds weak do-nothing definitions of the three, so a backend need not define
 * them; one that does replaces them. Only the outermost operation of an ABI call is noted. */
#define CQ_GATES_NO_QUBIT UINT32_MAX
int  cq_gates_op_begin(const char *name);   /* 0: not interested, no rail and no end call follows */
void cq_gates_op_end(void);
/* Rail `handle` as it is now, told for each operand after begin and again before end:
 * qubit[i] is bit i's qubit, or CQ_GATES_NO_QUBIT for a classical bit. width 0: freed. */
void cq_gates_rail(uint32_t handle, uint32_t width, const uint32_t *qubit);

/* Optional, weak do-nothing default as above: a hint that qubit q is in a gate soon, for a backend whose
 * per-qubit state is too large for the cache (src/gates_count.c prefetches it). Never changes anything. */
void cq_gates_soon(uint32_t q);

/* Optional, weak defaults as above (bulk: 0, the others nothing): a backend that only counts returns 1 from
 * cq_gates_bulk, and the library then counts the leaf operations of a quantum-address access (src/qram.c)
 * instead of emitting them. cq_gates_add: that many gates more. cq_gates_layers: the latest layer of a last
 * gate among the n qubits q (0: none has had one); set != 0 then makes it the layer of each of them, and
 * each a qubit in use. Every other backend gets every gate. */
#include <stddef.h>
int      cq_gates_bulk(void);
void     cq_gates_add(uint64_t x, uint64_t cnot, uint64_t ccx);
uint64_t cq_gates_layers(const uint32_t *q, size_t n, uint64_t set);

#endif
