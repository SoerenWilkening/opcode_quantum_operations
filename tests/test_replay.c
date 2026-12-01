/* Replay backend self-test: hand-computed circuit, reset, growth. Always asserts. */
#undef NDEBUG
#include <assert.h>
#include "cq_gates.h"
#include "cq_replay.h"

int main(void) {
    cq_replay_reset();
    cq_replay_set_bit(2, 1);                 /* input prep: not a gate */
    assert(cq_replay_gates() == 0 && cq_replay_depth() == 0 && cq_replay_qubits() == 0);

    __quantum__qis__x__body(0);              /* L1 on q0 */
    __quantum__qis__x__body(1);              /* L1 on q1: disjoint, shares layer 1 */
    __quantum__qis__cnot__body(0, 3);        /* L2: q3 = 1 */
    __quantum__qis__ccx__body(0, 2, 3);      /* L3: q3 ^= 1&1 -> 0 */
    __quantum__qis__ry__body(0.0, 1);        /* L2 on q1, bit unchanged */
    __quantum__qis__ry__ctl(0.0, 1, 4);      /* L3 on q1,q4 */
    __quantum__qis__rz__body(0.0, 4);        /* L4 on q4 */
    assert(__quantum__qis__m__body(3) == 0); /* L4 on q3 */

    assert(cq_replay_get_bit(0) == 1 && cq_replay_get_bit(1) == 1 && cq_replay_get_bit(2) == 1);
    assert(cq_replay_get_bit(3) == 0 && cq_replay_get_bit(4) == 0);
    assert(cq_replay_gates() == 8);
    assert(cq_replay_gates_of(CQ_G_X) == 2 && cq_replay_gates_of(CQ_G_CNOT) == 1 &&
           cq_replay_gates_of(CQ_G_CCX) == 1 && cq_replay_gates_of(CQ_G_RY) == 1 &&
           cq_replay_gates_of(CQ_G_RY_CTL) == 1 && cq_replay_gates_of(CQ_G_RZ) == 1 &&
           cq_replay_gates_of(CQ_G_M) == 1);
    assert(cq_replay_depth() == 4);
    assert(cq_replay_qubits() == 5 && cq_replay_max_index() == 4);

    cq_replay_reset();
    assert(cq_replay_gates() == 0 && cq_replay_depth() == 0 && cq_replay_qubits() == 0);
    assert(cq_replay_gates_of(CQ_G_X) == 0 && cq_replay_get_bit(0) == 0 && cq_replay_get_bit(2) == 0);
    __quantum__qis__x__body(0);
    assert(cq_replay_depth() == 1);          /* per-qubit times were cleared too */

    /* Temporary AND: body writes a AND b into a 0 target, adj clears it; only ccx and and__body take T. */
    cq_replay_reset();
    cq_replay_t_track(1);
    __quantum__qis__x__body(0);
    __quantum__qis__x__body(1);
    __quantum__qis__and__body(0, 1, 2);      /* T layer 1 */
    assert(cq_replay_get_bit(2) == 1);
    __quantum__qis__ccx__body(0, 2, 3);      /* T layer 2 */
    __quantum__qis__ccx__body(4, 5, 6);      /* disjoint qubits, but a ccx is never beside a ccx: T layer 3 */
    __quantum__qis__ccx__body(0, 2, 3);      /* T layer 4 */
    __quantum__qis__and__adj(0, 1, 2);       /* no T */
    assert(cq_replay_get_bit(2) == 0 && cq_replay_get_bit(3) == 0);
    assert(cq_replay_gates_of(CQ_G_AND) == 1 && cq_replay_gates_of(CQ_G_AND_ADJ) == 1 && cq_replay_gates() == 7);
    assert(cq_replay_t_ops() == 4 && cq_replay_t_chain() == 4 && cq_replay_depth() == 5);
    /* Stretches: [10, 12] and [13, 15] are disjoint (one layer); [11, 20] overlaps the first on no shared qubit. */
    cq_replay_reset();
    __quantum__qis__and__body(10, 11, 12);
    __quantum__qis__and__body(13, 14, 15);
    assert(cq_replay_t_chain() == 1 && cq_replay_t_wide() == 2);
    __quantum__qis__and__body(16, 20, 17);   /* disjoint again: layer 1 */
    __quantum__qis__and__body(30, 18, 31);   /* [18, 31] crosses [16, 20]: layer 2 */
    assert(cq_replay_t_chain() == 2 && cq_replay_t_wide() == 3 && cq_replay_t_ops() == 4);
    cq_replay_reset();                       /* a layer is carried along a cnot, and kept when the qubit table grows */
    __quantum__qis__and__body(0, 1, 2);
    __quantum__qis__cnot__body(2, 5);
    __quantum__qis__and__body(5, 6, 7);
    assert(cq_replay_t_chain() == 2);
    __quantum__qis__cnot__body(7, 3000000);
    __quantum__qis__and__body(3000000, 3000001, 3000002);
    assert(cq_replay_t_chain() == 3 && cq_replay_t_wide() == 1);
    cq_replay_reset();                       /* no more than CQ_REPLAY_T_WIDE in a layer */
    for (uint32_t i = 0; i <= CQ_REPLAY_T_WIDE; i++) __quantum__qis__and__body(3 * i, 3 * i + 1, 3 * i + 2);
    assert(cq_replay_t_chain() == 2 && cq_replay_t_wide() == CQ_REPLAY_T_WIDE);
    cq_replay_t_track(0);

    cq_replay_reset();
    assert(cq_replay_t_ops() == 0 && cq_replay_t_chain() == 0);
    assert(cq_replay_get_bit(5000000) == 0); /* read does not need growth */
    __quantum__qis__x__body(1000000);
    __quantum__qis__cnot__body(1000000, 70000);
    assert(cq_replay_get_bit(70000) == 1 && cq_replay_get_bit(999999) == 0);
    assert(cq_replay_qubits() == 2 && cq_replay_max_index() == 1000000 && cq_replay_depth() == 2);
    return 0;
}
