/* dkernel -- Q31 FIR kernel with 64-bit accumulation, the register-pair
 * trial. One measured region per pass over the baked vectors,
 * bench_accumulate'd and reported once as `q31fir`; acceptance is the
 * zlib CRC-32 of the output buffer against the host golden. Every pass
 * computes the same output (Verilator cycles are deterministic; PASSES
 * only sets a board-friendly duration), so the CRC is checked once.
 */
#include "bench.h"
#include "fir.h"
#include "vectors.h"

static int32_t y[FIR_OUT_LEN];

int main(void)
{
    bench_t b, tot;

    bench_banner();
    bench_reset(&tot);

    for (unsigned p = 0; p < FIR_PASSES; p++) {
        bench_start(&b);
        fir_q31(y, fir_x, fir_c, FIR_N, FIR_T);
        bench_stop(&b);
        bench_accumulate(&tot, &b);
    }

    /* iters = outputs produced inside the measured regions */
    bench_report("q31fir", &tot, FIR_PASSES * FIR_OUT_LEN);
    bench_check_crc("q31fir", y, sizeof(y), FIR_OUT_CRC32);

    return bench_finish();
}
