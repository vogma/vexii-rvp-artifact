/* KWS pipeline interfaces. Every dimension/quantization constant comes from
 * the generated data/kws_model.h, pinned against the MLPerf Tiny keyword-
 * spotting reference (provenance in that header). */
#ifndef KWS_H
#define KWS_H

#include <stdint.h>
#include "../data/kws_model.h"

/* Stage entry points — one implementation per build variant where it pays
 * (scalar always exists and is the on-target reference; SWAR/intrinsics
 * versions are selected by BENCH_IMPL_* at compile time inside the stage
 * files, so every variant links the same names and must be bit-exact). */

/* Q15/int32 MFCC front end: 1 s of PCM -> int8 features [49][10].
 * n_samples = original (pre-zero-padding) clip length; the reference
 * pipeline peak-normalizes by the positive maximum over that range (folded
 * into the log stage here, see mfcc.c). */
void kws_mfcc(const int16_t audio[KWS_AUDIO_SAMPLES], int32_t n_samples,
              int8_t feats[KWS_NUM_FRAMES][KWS_NUM_MFCC]);

/* DS-CNN-S int8 inference: features -> logits; returns the argmax class
 * (first index on ties, as numpy argmax). Softmax is skipped. */
int kws_infer(const int8_t feats[KWS_NUM_FRAMES][KWS_NUM_MFCC],
              int8_t logits[KWS_NUM_CLASSES]);

/* Per-utterance goldens, generated into data/golden.c by the host build of
 * these same sources (host/main_host.c, mode `golden`). */
typedef struct {
    uint32_t feats_crc;   /* zlib CRC-32 of feats[49][10] */
    uint32_t logits_crc;  /* zlib CRC-32 of logits[12] */
    int32_t pred;         /* argmax the target run must reproduce */
} kws_golden_t;

extern const kws_golden_t kws_golden[KWS_NUM_UTTERANCES];

#endif /* KWS_H */
