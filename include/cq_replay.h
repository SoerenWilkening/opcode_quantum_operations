/* Test-facing API of the replay gate backend (libcq_gates_replay.a). */
#ifndef CQ_REPLAY_H
#define CQ_REPLAY_H
#include <stdint.h>

typedef enum { CQ_G_X, CQ_G_CNOT, CQ_G_CCX, CQ_G_RY, CQ_G_RY_CTL, CQ_G_RZ, CQ_G_M, CQ_G_AND, CQ_G_AND_ADJ, CQ_G_KINDS } cq_gate_kind;

void     cq_replay_reset(void);                       /* all bits 0, all counters 0 */
int      cq_replay_get_bit(uint32_t q);               /* untouched qubits read 0 */
void     cq_replay_set_bit(uint32_t q, int v);        /* input preparation: no gate, not "touched" */
uint64_t cq_replay_gates(void);                       /* total, all kinds incl. rotations and m */
uint64_t cq_replay_gates_of(cq_gate_kind k);
uint32_t cq_replay_depth(void);                       /* max layer; 0 if no gate */
/* T-consuming operations are ccx and and__body (and__adj is not). cq_replay_t_ops: their number.
 * cq_replay_t_chain: the T layers when each is placed as early as libqec_qir.a allows, counted only after
 * cq_replay_t_track(1), called right after a reset (0 otherwise): gates that share a
 * qubit are ordered; a ccx never runs beside another ccx; an and__body runs beside another only when their
 * index stretches [lowest, highest qubit] are disjoint, and at most CQ_REPLAY_T_WIDE of them in one layer
 * (an and__body wants about two of the library's at most 128 factories).
 * cq_replay_t_wide: the most and__body in one layer.
 * shortcut: the stretch of a cnot or and__adj is not modelled (they take no T state). */
#define CQ_REPLAY_T_WIDE 64
uint64_t cq_replay_t_ops(void);
void     cq_replay_t_track(int on);
uint32_t cq_replay_t_chain(void);
uint32_t cq_replay_t_wide(void);
uint32_t cq_replay_qubits(void);                      /* distinct qubits touched by a gate */
uint32_t cq_replay_max_index(void);                   /* highest qubit index touched (0 if none) */
/* The angle of the i-th rotation (ry, ry__ctl, rz) since the last reset; aborts unless
 * i < number of rotations and i < CQ_REPLAY_ANGLES (only the first ones are kept). */
#define CQ_REPLAY_ANGLES 4096
double   cq_replay_angle(uint64_t i);

#endif
