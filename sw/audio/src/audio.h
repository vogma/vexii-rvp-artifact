/* Audio benchmark pipeline contract.
 *
 * This header deliberately contains interfaces and storage only. The scalar,
 * SWAR and RVP stage implementations are the next unit of work; keeping their
 * signatures fixed first lets data generation, memory budgeting, reporting and
 * output capture be built and checked independently.
 */
#ifndef RVP_AUDIO_H
#define RVP_AUDIO_H

#include <stdint.h>

/* One second of mono signed-Q15 PCM. The 2:3 conversion (48 kHz -> 32 kHz)
 * makes the resampler a real rational polyphase stage while retaining the
 * hearable band and keeping its complete output at 64 KiB. Blocks are 5 ms
 * and exactly aligned to the ratio: 240 input frames -> 160 output frames. */
#define AUDIO_CHANNELS                 1u
#define AUDIO_INPUT_RATE_HZ        48000u
#define AUDIO_OUTPUT_RATE_HZ       32000u
#define AUDIO_DURATION_SECONDS         1u
#define AUDIO_INPUT_FRAMES         48000u
#define AUDIO_OUTPUT_FRAMES        32000u
#define AUDIO_BLOCK_INPUT_FRAMES     240u
#define AUDIO_BLOCK_OUTPUT_FRAMES    160u
#define AUDIO_BLOCKS                 200u

/* Initial filter shape. Coefficient values are generated with the goldens,
 * not hand-maintained here. The Q15 biquads store b0,b1,b2 plus the NEGATED
 * feedback coefficients na1 = -a1, na2 = -a2 and a per-section post shift:
 * all five MAC terms are then additions, the exact shape of a draft-P
 * mqracc.hXY chain (the rounded Q15 MAC wraps mod 2^32 and only ever adds).
 * The rational FIR has two 24-tap phases (48 coefficients total); an output
 * needs the current input sample plus TAPS_PER_PHASE-1 history samples. */
#define AUDIO_EQ_SECTIONS               4u
#define AUDIO_RESAMP_PHASES             2u
#define AUDIO_RESAMP_TAPS_PER_PHASE    24u
#define AUDIO_RESAMP_TAPS              48u
#define AUDIO_RESAMP_HISTORY           23u

/* Limiter gain curve: 32 linear-interpolation segments over the full Q15
 * envelope range (index = env >> 10, fraction = env & 1023), 33 entries. */
#define AUDIO_LIMITER_LUT_SEGMENTS     32u

#if AUDIO_INPUT_RATE_HZ * 2u != AUDIO_OUTPUT_RATE_HZ * 3u
#error "Audio block/rate contract expects a 2:3 rational resampler"
#endif
#if AUDIO_BLOCK_INPUT_FRAMES * 2u != AUDIO_BLOCK_OUTPUT_FRAMES * 3u
#error "Audio blocks must align exactly to the 2:3 resampling ratio"
#endif
#if AUDIO_BLOCKS * AUDIO_BLOCK_INPUT_FRAMES != AUDIO_INPUT_FRAMES
#error "Audio block geometry must cover exactly one input second"
#endif

typedef struct {
    int16_t b0, b1, b2, na1, na2;   /* na1/na2 pre-negated, Q(15 - post_shift) */
    int8_t post_shift;
    uint8_t reserved;
} audio_biquad_coeff_t;

typedef struct {
    int16_t alpha_attack;   /* Q15 one-pole envelope step, |x| rising  */
    int16_t alpha_release;  /* Q15 one-pole envelope step, |x| falling */
    int16_t alpha_gain;     /* Q15 one-pole smoothing of the LUT gain  */
    int16_t reserved;
    int16_t gain_lut[AUDIO_LIMITER_LUT_SEGMENTS + 1u];  /* Q15, non-increasing */
} audio_limiter_coeff_t;

typedef struct {
    int16_t x1, x2, y1, y2;
} audio_biquad_delay_t;

typedef struct {
    audio_biquad_delay_t section[AUDIO_EQ_SECTIONS];
} audio_eq_state_t;

typedef struct {
    int16_t delay[AUDIO_RESAMP_TAPS];
    unsigned head;
    unsigned phase;
} audio_resampler_state_t;

/* Initial state is all-zero for the EQ and resampler; the limiter starts at
 * envelope 0 / gain unity (audio_limiter_init) so leading audio is not faded
 * in. That initialization is part of the frozen numeric contract. */
typedef struct {
    int32_t envelope_q15;
    int32_t gain_q15;
} audio_limiter_state_t;

void audio_limiter_init(audio_limiter_state_t *state);

/* Stage implementations keep these names for every IMPL. Variant selection is
 * compile-time inside the source files, under BENCH_IMPL_{SCALAR,SWAR,
 * INTRINSICS}; callers and generated goldens therefore see one ABI. */
void audio_eq_process(audio_eq_state_t *state,
                      const audio_biquad_coeff_t coeff[AUDIO_EQ_SECTIONS],
                      const int16_t *input, int16_t *output, unsigned frames);

unsigned audio_resample_process(audio_resampler_state_t *state,
                                const int16_t coeff[AUDIO_RESAMP_PHASES]
                                                   [AUDIO_RESAMP_TAPS_PER_PHASE],
                                const int16_t *input, unsigned input_frames,
                                int16_t *output, unsigned output_capacity);

void audio_limiter_process(audio_limiter_state_t *state,
                           const audio_limiter_coeff_t *coeff,
                           const int16_t *input, int16_t *output,
                           unsigned frames);

#endif /* RVP_AUDIO_H */
