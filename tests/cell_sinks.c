/* The cell handle under a gate sink (count, trace): argv[1] "cell" runs gates on cell handles, anything
 * else the same program in the swap and load-copy forms it replaces. The cell form must cost the swap
 * form minus the load copies: CMakeLists.txt compares the two outputs. No sink API is used. */
#include <string.h>
#include "cqrt.h"
#include "cq_template.h"

int main(int argc, char **argv) {
    static uint8_t mem[4] = { 1, 23, 0, 7 };
    int cell = argc > 1 && !strcmp(argv[1], "cell");
    uint32_t M = cqrt_qram_alloc_i8(0), c = cqrt_alloc_i1(0), d = cqrt_alloc_i8(100);
    uint64_t a = (uint64_t)(uintptr_t)mem;
    cqrt_ry_i1(c, 0.3);
    cqrt_ry_i8(d, 0.4);
    if (cell) {
        uint32_t h1 = cqrt_cell_i1(M, a), h8 = cqrt_cell_i8(M, a + 1), g = cqrt_cell_i8(M, a + 3);
        cqrt_ry_i1_controlled(c, h1, 0.7);        /* in place on a HOST cell: QUANTUM from here */
        cqrt_copy_i8(d, h8);
        cqrt_add_i8(h8, d);                       /* a source */
        cqrt_free(cq_template_select_i8_ll(h1, 5, 9));   /* a control */
        cqrt_addc_i8(g, 3);                       /* classical in place: no gate */
        (void)cqrt_measure_i8(h8);
    } else {
        uint32_t t1 = cqrt_alloc_i1(0), t8 = cqrt_alloc_i8(0), g = cqrt_alloc_i8(0);
        cqrt_qram_swap_i1_hl(M, a, t1); cqrt_ry_i1_controlled(c, t1, 0.7); cqrt_qram_swap_i1_hl(M, a, t1);
        cqrt_qram_swap_i8_hl(M, a + 1, t8); cqrt_copy_i8(d, t8);
        cqrt_add_i8(t8, d);                       /* the swapped-out rail holds the cell: no copy either */
        cqrt_qram_swap_i8_hl(M, a + 1, t8);
        cqrt_qram_swap_i1_hl(M, a, t1); cqrt_free(cq_template_select_i8_ll(t1, 5, 9)); cqrt_qram_swap_i1_hl(M, a, t1);
        cqrt_qram_swap_i8_hl(M, a + 3, g); cqrt_addc_i8(g, 3); cqrt_qram_swap_i8_hl(M, a + 3, g);
        cqrt_qram_swap_i8_hl(M, a + 1, t8); (void)cqrt_measure_i8(t8); cqrt_qram_swap_i8_hl(M, a + 1, t8);
    }
    return mem[3] == 10 ? 0 : 1;
}
