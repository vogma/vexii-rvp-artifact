/* dkernel Q31 FIR -- variant interface.
 *
 * Valid convolution, CMSIS arm_fir_q31 integer semantics:
 *   y[j] = (int32)( (sum_{k=0..t-1} (int64)x[j+t-1-k] * (int64)c[k]) >> 31 )
 * for j in [0, n-t]; no history management, no rounding, no saturation
 * (unreachable under the generator's gain bound).
 */
#ifndef DKERNEL_FIR_H
#define DKERNEL_FIR_H

#include <stdint.h>

void fir_q31(int32_t *restrict y, const int32_t *restrict x,
             const int32_t *restrict c, int n, int t);

#endif /* DKERNEL_FIR_H */
