/* dkernel Q31 FIR -- preconditions for the hand-written variants in
 * src/fir_asm.S. fir_q31 itself is defined there;
 * this file only pins the shapes that assembly assumes, at compile time,
 * against the generated vector header.
 *
 * The tap loops step by a fixed unroll factor and stop on a pointer
 * comparison, so they need t to be a multiple of it. tile3 walks three
 * outputs at a time, and its rotating window reads one element ahead of the
 * current tap; with t % 3 == 2 the last read is exactly x[j+t+1], the last
 * element the three outputs need, so the kernel never reads past fir_x.
 */
#include "fir.h"
#include "vectors.h"

#if defined(DKERNEL_VARIANT_SPLIT2) || defined(DKERNEL_VARIANT_SPLIT4) \
    || defined(DKERNEL_VARIANT_UNROLL4)
_Static_assert(FIR_T % 4 == 0, "fir_asm.S tap loops are unrolled x4");
#elif defined(DKERNEL_VARIANT_TILE3) || defined(DKERNEL_VARIANT_MHACC_TILE3)
_Static_assert(FIR_OUT_LEN % 3 == 0, "fir_asm.S tile3 produces three outputs per group");
_Static_assert(FIR_T % 3 == 2, "fir_asm.S tile3 window would read past fir_x");
#else
#error "no DKERNEL_VARIANT_* selected -- see sw/dkernel/Makefile"
#endif

/* fir_q31 lives in src/fir_asm.S; referencing the prototype here keeps the
 * declaration in fir.h and the definition's ABI in one translation unit's
 * view, so a signature change cannot silently miss the assembly. */
void (*const dkernel_fir_q31_ref)(int32_t *restrict, const int32_t *restrict,
                                  const int32_t *restrict, int, int) = fir_q31;
