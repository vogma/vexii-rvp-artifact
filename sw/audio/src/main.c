/* Audio benchmark — entry point.
 *
 * One second of baked 48 kHz music through EQ -> 2:3 resampler -> limiter in
 * 200 five-millisecond blocks (README.md). Each stage is a
 * measured region per block, accumulated across blocks and reported once;
 * CRC bookkeeping, optional PCM packet output and the frame-count tally all
 * stay outside the timed intervals. Acceptance: incremental per-stage CRCs
 * against the host goldens (data/audio_golden.c, generated from the SAME
 * stage sources), the input .rodata CRC, and the output frame count.
 */
#include "audio.h"
#include "audio_coeffs.h"
#include "audio_crc32.h"
#include "audio_golden.h"
#include "audio_input.h"
#include "audio_stream.h"
#include "bench.h"

static audio_eq_state_t eq_state;
static audio_resampler_state_t rs_state;
static audio_limiter_state_t lim_state;

static int16_t eq_buf[AUDIO_BLOCK_INPUT_FRAMES] __attribute__((aligned(8)));
static int16_t rs_buf[AUDIO_BLOCK_OUTPUT_FRAMES] __attribute__((aligned(8)));
static int16_t out_buf[AUDIO_BLOCK_OUTPUT_FRAMES] __attribute__((aligned(8)));

int main(void)
{
    bench_t b, tot_eq, tot_rs, tot_lim, tot_all;
    audio_crc32_t crc_in, crc_eq, crc_rs, crc_out;
    unsigned out_frames = 0;
#if AUDIO_EMIT_WAV
    audio_stream_t stream;
#endif

    bench_banner();

    audio_limiter_init(&lim_state);     /* eq/rs states are zeroed by .bss */
    bench_reset(&tot_eq);
    bench_reset(&tot_rs);
    bench_reset(&tot_lim);
    bench_reset(&tot_all);
    audio_crc32_init(&crc_in);
    audio_crc32_init(&crc_eq);
    audio_crc32_init(&crc_rs);
    audio_crc32_init(&crc_out);
#if AUDIO_EMIT_WAV
    audio_stream_begin(&stream, AUDIO_OUTPUT_RATE_HZ);
#endif

    for (unsigned blk = 0; blk < AUDIO_BLOCKS; blk++) {
        const int16_t *in = audio_input_pcm + blk * AUDIO_BLOCK_INPUT_FRAMES;

        bench_start(&b);
        audio_eq_process(&eq_state, audio_eq_coeff, in, eq_buf,
                         AUDIO_BLOCK_INPUT_FRAMES);
        bench_stop(&b);
        bench_accumulate(&tot_eq, &b);
        bench_accumulate(&tot_all, &b);

        bench_start(&b);
        unsigned n = audio_resample_process(&rs_state, audio_resamp_coeff,
                                            eq_buf, AUDIO_BLOCK_INPUT_FRAMES,
                                            rs_buf, AUDIO_BLOCK_OUTPUT_FRAMES);
        bench_stop(&b);
        bench_accumulate(&tot_rs, &b);
        bench_accumulate(&tot_all, &b);
        out_frames += n;

        bench_start(&b);
        audio_limiter_process(&lim_state, &audio_limiter_coeff, rs_buf,
                              out_buf, AUDIO_BLOCK_OUTPUT_FRAMES);
        bench_stop(&b);
        bench_accumulate(&tot_lim, &b);
        bench_accumulate(&tot_all, &b);

        audio_crc32_update(&crc_in, in,
                           AUDIO_BLOCK_INPUT_FRAMES * sizeof(int16_t));
        audio_crc32_update(&crc_eq, eq_buf,
                           AUDIO_BLOCK_INPUT_FRAMES * sizeof(int16_t));
        audio_crc32_update(&crc_rs, rs_buf,
                           AUDIO_BLOCK_OUTPUT_FRAMES * sizeof(int16_t));
        audio_crc32_update(&crc_out, out_buf,
                           AUDIO_BLOCK_OUTPUT_FRAMES * sizeof(int16_t));
#if AUDIO_EMIT_WAV
        audio_stream_block(&stream, out_buf, AUDIO_BLOCK_OUTPUT_FRAMES);
#endif
    }

    bench_report("biquad", &tot_eq, AUDIO_INPUT_FRAMES);
    bench_report("resampler", &tot_rs, AUDIO_OUTPUT_FRAMES);
    bench_report("limiter", &tot_lim, AUDIO_OUTPUT_FRAMES);
    bench_report("total", &tot_all, AUDIO_INPUT_FRAMES);

    bench_check_crc32("input", audio_crc32_final(&crc_in), audio_input_crc32);
    bench_check_u32("out_frames", out_frames, audio_golden_out_frames);
    bench_check_crc32("eq", audio_crc32_final(&crc_eq), audio_golden_eq_crc);
    bench_check_crc32("resampler", audio_crc32_final(&crc_rs),
                      audio_golden_resamp_crc);
    bench_check_crc32("limiter", audio_crc32_final(&crc_out),
                      audio_golden_out_crc);
#if AUDIO_EMIT_WAV
    bench_check_crc32("wav_stream", audio_stream_end(&stream),
                      audio_golden_out_crc);
#endif

    return bench_finish();
}
