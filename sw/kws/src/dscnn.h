/* dscnn.h — int8 DS-CNN inference, TFLite reference-kernel semantics.
 *
 * Layer descriptors are generated into data/weights.c by
 * host/export_data.py; the generic kernels here consume them. Quantization
 * follows the TFLite int8 reference exactly (per-channel conv requantize
 * via SaturatingRoundingDoublingHighMul + RoundingDivideByPOT), so a host
 * build of this code is bit-exact with the target build.
 */
#ifndef KWS_DSCNN_H
#define KWS_DSCNN_H

#include <stdint.h>

typedef struct {
    int32_t is_dw;              /* 0 = CONV_2D (OHWI weights), 1 = DEPTHWISE (HWC) */
    int32_t in_h, in_w, in_c;
    int32_t out_h, out_w, out_c;
    int32_t k_h, k_w, stride_h, stride_w, pad_t, pad_l;
    const int8_t *weights;
    const int32_t *bias;        /* [out_c] */
    const int32_t *mult;        /* [out_c] per-channel quantized multiplier */
    const int8_t *shift;        /* [out_c] per-channel shift (TFLite: >0 = left) */
    int32_t in_zp, out_zp;
    int32_t act_min, act_max;   /* fused activation clamp, int8 domain */
} kws_conv_layer_t;

typedef struct {
    const int8_t *weights;      /* [out][in] */
    const int32_t *bias;
    int32_t mult, shift;        /* per-tensor */
    int32_t in_zp, out_zp;
} kws_fc_layer_t;

/* Run one conv/depthwise layer (NHWC int8 activations). */
void kws_conv_s8(const kws_conv_layer_t *l, const int8_t *in, int8_t *out);

#endif /* KWS_DSCNN_H */
