/* dscnn.c — int8 DS-CNN inference, scalar reference implementation.
 *
 * Bit-exact TFLite int8 reference-kernel semantics (see dscnn.h): conv and
 * depthwise-conv accumulate int32 over (input + input_offset) * weight,
 * requantize per channel with SaturatingRoundingDoublingHighMul +
 * RoundingDivideByPOT, add the output zero point, clamp to the fused
 * activation range. Average pool divides round-half-away-from-zero by the
 * constant KWS_POOL_DIV (compile-time constant, so gcc strength-reduces it
 * — the core has no divide instruction). FC is per-tensor, activation NONE.
 */
#include "kws.h"

/* Ping-pong activation buffers; every conv layer in this stack is
 * 25x5x64 = 8000 B out. Aligned so the intrinsics variant may use packed
 * (word/dword) loads on 4-channel groups. */
static int8_t act_a[KWS_ACT_H * KWS_ACT_W * KWS_ACT_C] __attribute__((aligned(8)));
static int8_t act_b[KWS_ACT_H * KWS_ACT_W * KWS_ACT_C] __attribute__((aligned(8)));

/* TFLite MultiplyByQuantizedMultiplier: x * mult * 2^(shift-31).
 * shift > 0 shifts left before the doubling high-mul, shift <= 0 rounds
 * right after it. The doubling high-mul truncates its /2^31 toward zero
 * after the SRDHM nudge (2^30, or 1-2^30 for negative products) — done with
 * a branch, not a divide. The a==b==INT32_MIN saturation case of the
 * reference cannot occur (mult is always in [2^30, 2^31)). */
static int32_t requant_s32(int32_t acc, int32_t mult, int32_t shift)
{
    const int left = shift > 0 ? shift : 0;
    const int right = shift > 0 ? 0 : -shift;
    /* acc * 2^left, written as a multiply: a variable int64 << may lower to
     * the __ashldi3 libcall (gcc picks per inlining context), and libgcc is
     * compiled rv32imac — compressed instructions trap on this RVC-less
     * core. The product is the identical int64 value (|acc| < 2^31,
     * left <= 31), and 64x64 multiplies always inline with zmmul. */
    const int64_t ab = ((int64_t)acc * (int64_t)(1u << left)) * mult;
    const int64_t v = ab + (ab >= 0 ? (1LL << 30) : (1LL - (1LL << 30)));
    const int32_t h = (int32_t)(v >= 0 ? (v >> 31) : -((-v) >> 31));
    /* RoundingDivideByPOT(h, right): round half away from zero. */
    const int32_t mask = (1 << right) - 1;
    const int32_t rem = h & mask;
    const int32_t thr = (mask >> 1) + (h < 0);
    return (h >> right) + (rem > thr);
}

#ifdef BENCH_IMPL_INTRINSICS
/* ---- RVP (draft P) variants ------------------------------------------
 *
 * Bit-exactness argument: the int32 accumulator value handed to
 * requant_s32 is IDENTICAL to the scalar one for every output element.
 *   - pm4adda.b / pm2adda.h / pmacc.w.h00/h11 accumulate exact (wrapping)
 *     int32 sums of exact int8/int16 products; all sums here stay far
 *     below 2^31 (<= 64 taps * 128 * 255 + bias), so no wrap occurs in
 *     either variant and the order of additions is irrelevant.
 *   - The per-element input offset is folded algebraically:
 *       sum_t w_t*(x_t + off) = sum_t w_t*x_t + off*sum_t w_t
 *     with the weight sum taken over the SAME tap set. Where padding makes
 *     the tap set position-dependent, the input is first copied into an
 *     explicitly padded buffer whose pad cells hold in_zp, so a pad tap
 *     contributes w*(in_zp + off) = w*0 = 0 — exactly the skipped tap of
 *     the scalar/TFLite reference.
 *   - requant_s32 itself (SRDHM + RoundingDivideByPOT) stays the shared
 *     scalar routine.
 * The scalar kws_conv_s8 body below remains the fallback for any layer
 * shape the specialized routines don't claim.
 */
#include "riscv_packed_simd.h"

_Static_assert(KWS_ACT_C == 64 && KWS_FC_IN == 64, "dot64 assumes 64 ch");

static const int8_t dot_ones[KWS_ACT_C] __attribute__((aligned(8))) = {
    [0 ... KWS_ACT_C - 1] = 1
};

/* 64-element int8 dot product; both pointers 8-byte aligned. */
static inline int32_t dot64_s8(const int8_t *w, const int8_t *x)
{
#if __riscv_xlen == 64
    int32x2_t acc = { 0, 0 };
    for (int i = 0; i < 64; i += 8)
        acc = __riscv_pm4adda_i8x8(acc, __riscv_pld_i8x8((int8_t *)&w[i]),
                                   __riscv_pld_i8x8((int8_t *)&x[i]));
    return acc[0] + acc[1];
#else
    int32_t acc = 0;
    for (int i = 0; i < 64; i += 4)
        acc = __riscv_pm4adda_i8x4(acc, __riscv_pld_i8x4((int8_t *)&w[i]),
                                   __riscv_pld_i8x4((int8_t *)&x[i]));
    return acc;
#endif
}

static inline int8_t requant_clamp(const kws_conv_layer_t *l, int oc, int32_t acc)
{
    int32_t v = requant_s32(acc, l->mult[oc], l->shift[oc]) + l->out_zp;
    if (v < l->act_min) v = l->act_min;
    if (v > l->act_max) v = l->act_max;
    return (int8_t)v;
}

/* 1x1 pointwise conv, 64ch in/out, no padding: input offset folded into a
 * per-channel base term, inner loop is a pure pm4adda dot. */
static void conv_pw_rvp(const kws_conv_layer_t *l, const int8_t *in, int8_t *out)
{
    const int32_t in_off = -l->in_zp;
    int32_t base[KWS_ACT_C];
    for (int oc = 0; oc < KWS_ACT_C; oc++)
        base[oc] = l->bias[oc]
                 + in_off * dot64_s8(&l->weights[oc * KWS_ACT_C], dot_ones);

    const int n = l->out_h * l->out_w;
    for (int p = 0; p < n; p++) {
        const int8_t *ip = &in[p * KWS_ACT_C];
        int8_t *op = &out[p * KWS_ACT_C];
        for (int oc = 0; oc < KWS_ACT_C; oc++)
            op[oc] = requant_clamp(l, oc,
                base[oc] + dot64_s8(&l->weights[oc * KWS_ACT_C], ip));
    }
}

/* 3x3 depthwise conv on 25x5x64, stride 1, pad 1: explicit in_zp-padded
 * copy makes every position interior. RV64 runs 4 channels per step
 * (pmacc.w.h00/h11 on widened bytes); RV32 has no per-lane 8->32 MAC
 * outside the pair-register forms, so it keeps scalar MACs and banks the
 * branch-free interior + folded offset. */
enum { DW_PH = KWS_ACT_H + 2, DW_PW = KWS_ACT_W + 2, DW_C = KWS_ACT_C };
static int8_t dw_pad[DW_PH * DW_PW * DW_C] __attribute__((aligned(8)));
#if __riscv_xlen == 64
static int16_t dw_w16[9 * DW_C] __attribute__((aligned(8)));
#endif

static void conv_dw_rvp(const kws_conv_layer_t *l, const int8_t *in, int8_t *out)
{
    const int32_t in_off = -l->in_zp;
    int32_t wsum[DW_C];

    __builtin_memset(dw_pad, (uint8_t)l->in_zp, sizeof dw_pad);
    for (int y = 0; y < l->in_h; y++)
        for (int x = 0; x < l->in_w; x++)
            __builtin_memcpy(&dw_pad[((y + 1) * DW_PW + (x + 1)) * DW_C],
                             &in[(y * l->in_w + x) * DW_C], DW_C);

    for (int c = 0; c < DW_C; c++)
        wsum[c] = 0;
    for (int t = 0; t < 9; t++)
        for (int c = 0; c < DW_C; c++) {
            wsum[c] += l->weights[t * DW_C + c];
#if __riscv_xlen == 64
            dw_w16[t * DW_C + c] = l->weights[t * DW_C + c];
#endif
        }

    for (int oy = 0; oy < l->out_h; oy++) {
        for (int ox = 0; ox < l->out_w; ox++) {
            const int8_t *base = &dw_pad[(oy * DW_PW + ox) * DW_C];
            int8_t *op = &out[(oy * l->out_w + ox) * DW_C];
#if __riscv_xlen == 64
            for (int c = 0; c < DW_C; c += 4) {
                int32x2_t a02 = { 0, 0 }, a13 = { 0, 0 };
                for (int ky = 0; ky < 3; ky++)
                    for (int kx = 0; kx < 3; kx++) {
                        uint8x4_t x8 = __riscv_pld_u8x4(
                            (uint8_t *)&base[(ky * DW_PW + kx) * DW_C + c]);
                        int16x4_t x16 = __riscv_psext_b_i16x4(
                            __riscv_preinterpret_u16x4_i16x4(__riscv_pwcvtu_u16x4(x8)));
                        int16x4_t w16 = __riscv_pld_i16x4(
                            (int16_t *)&dw_w16[(ky * 3 + kx) * DW_C + c]);
                        a02 = __riscv_pmacc_h00_i32x2(a02, x16, w16);
                        a13 = __riscv_pmacc_h11_i32x2(a13, x16, w16);
                    }
                const int32_t accs[4] = { a02[0], a13[0], a02[1], a13[1] };
                for (int j = 0; j < 4; j++)
                    op[c + j] = requant_clamp(l, c + j,
                        l->bias[c + j] + in_off * wsum[c + j] + accs[j]);
            }
#else
            for (int c = 0; c < DW_C; c++) {
                int32_t acc = l->bias[c] + in_off * wsum[c];
                for (int ky = 0; ky < 3; ky++)
                    for (int kx = 0; kx < 3; kx++)
                        acc += l->weights[(ky * 3 + kx) * DW_C + c]
                             * base[(ky * DW_PW + kx) * DW_C + c];
                op[c] = requant_clamp(l, c, acc);
            }
#endif
        }
    }
}

/* First conv (10x4 kernel, 1 input channel, stride 2, pad 4/1): input is
 * widened once into a zero-padded int16 image with the offset already
 * added (pad cell = in_zp + off = 0), weights widened to int16, dot via
 * pm2adda.h halfword pairs — aligned because stride and kernel width are
 * even. */
enum { L0_KH = 10, L0_KW = 4, L0_PH = 4 + 49 + 5, L0_PW = 1 + 10 + 1 };
static int16_t l0_in16[L0_PH * L0_PW] __attribute__((aligned(8)));
static int16_t l0_w16[KWS_ACT_C * L0_KH * L0_KW] __attribute__((aligned(8)));

static void conv_l0_rvp(const kws_conv_layer_t *l, const int8_t *in, int8_t *out)
{
    const int32_t in_off = -l->in_zp;

    for (int i = 0; i < L0_PH * L0_PW; i++)
        l0_in16[i] = 0;
    for (int y = 0; y < l->in_h; y++)
        for (int x = 0; x < l->in_w; x++)
            l0_in16[(y + l->pad_t) * L0_PW + (x + l->pad_l)] =
                (int16_t)(in[y * l->in_w + x] + in_off);
    for (int i = 0; i < l->out_c * L0_KH * L0_KW; i++)
        l0_w16[i] = l->weights[i];

    for (int oy = 0; oy < l->out_h; oy++) {
        for (int ox = 0; ox < l->out_w; ox++) {
            /* padded row = oy*2 - pad_t + pad_t, col = ox*2 - pad_l + pad_l */
            const int16_t *ip0 = &l0_in16[(oy * 2) * L0_PW + ox * 2];
            int8_t *op = &out[(oy * l->out_w + ox) * l->out_c];
            const int16_t *wp = l0_w16;
            for (int oc = 0; oc < l->out_c; oc++) {
                int32_t acc = l->bias[oc];
                const int16_t *ip = ip0;
                for (int ky = 0; ky < L0_KH; ky++) {
                    acc = __riscv_pm2adda_i16x2(acc,
                        __riscv_pld_i16x2((int16_t *)ip),
                        __riscv_pld_i16x2((int16_t *)wp));
                    acc = __riscv_pm2adda_i16x2(acc,
                        __riscv_pld_i16x2((int16_t *)(ip + 2)),
                        __riscv_pld_i16x2((int16_t *)(wp + 2)));
                    ip += L0_PW;
                    wp += L0_KW;
                }
                op[oc] = requant_clamp(l, oc, acc);
            }
        }
    }
}
#endif /* BENCH_IMPL_INTRINSICS */

void kws_conv_s8(const kws_conv_layer_t *l, const int8_t *in, int8_t *out)
{
#ifdef BENCH_IMPL_INTRINSICS
    if (!l->is_dw && l->k_h == 1 && l->k_w == 1 && l->in_c == KWS_ACT_C
        && l->out_c == KWS_ACT_C && l->stride_h == 1 && l->stride_w == 1
        && l->pad_t == 0 && l->pad_l == 0) {
        conv_pw_rvp(l, in, out);
        return;
    }
    if (l->is_dw && l->in_c == DW_C && l->out_c == DW_C
        && l->in_h == KWS_ACT_H && l->in_w == KWS_ACT_W
        && l->k_h == 3 && l->k_w == 3 && l->stride_h == 1 && l->stride_w == 1
        && l->pad_t == 1 && l->pad_l == 1) {
        conv_dw_rvp(l, in, out);
        return;
    }
    if (!l->is_dw && l->in_c == 1 && l->in_h == 49 && l->in_w == 10
        && l->k_h == L0_KH && l->k_w == L0_KW
        && l->stride_h == 2 && l->stride_w == 2
        && l->pad_t == 4 && l->pad_l == 1) {
        conv_l0_rvp(l, in, out);
        return;
    }
#endif
    const int32_t in_off = -l->in_zp;
    for (int oy = 0; oy < l->out_h; oy++) {
        const int y0 = oy * l->stride_h - l->pad_t;
        for (int ox = 0; ox < l->out_w; ox++) {
            const int x0 = ox * l->stride_w - l->pad_l;
            for (int oc = 0; oc < l->out_c; oc++) {
                int32_t acc = l->bias[oc];
                if (l->is_dw) {
                    /* weights [1][kh][kw][c], in_c == out_c */
                    for (int ky = 0; ky < l->k_h; ky++) {
                        const int iy = y0 + ky;
                        if (iy < 0 || iy >= l->in_h)
                            continue;
                        for (int kx = 0; kx < l->k_w; kx++) {
                            const int ix = x0 + kx;
                            if (ix < 0 || ix >= l->in_w)
                                continue;
                            acc += l->weights[(ky * l->k_w + kx) * l->out_c + oc]
                                 * (in[(iy * l->in_w + ix) * l->in_c + oc] + in_off);
                        }
                    }
                } else {
                    /* weights [oc][kh][kw][ic] */
                    const int8_t *w = &l->weights[oc * l->k_h * l->k_w * l->in_c];
                    for (int ky = 0; ky < l->k_h; ky++) {
                        const int iy = y0 + ky;
                        if (iy < 0 || iy >= l->in_h)
                            continue;
                        for (int kx = 0; kx < l->k_w; kx++) {
                            const int ix = x0 + kx;
                            if (ix < 0 || ix >= l->in_w)
                                continue;
                            const int8_t *wp = &w[(ky * l->k_w + kx) * l->in_c];
                            const int8_t *ip = &in[(iy * l->in_w + ix) * l->in_c];
                            for (int ic = 0; ic < l->in_c; ic++)
                                acc += wp[ic] * (ip[ic] + in_off);
                        }
                    }
                }
                int32_t v = requant_s32(acc, l->mult[oc], l->shift[oc]) + l->out_zp;
                if (v < l->act_min) v = l->act_min;
                if (v > l->act_max) v = l->act_max;
                out[(oy * l->out_w + ox) * l->out_c + oc] = (int8_t)v;
            }
        }
    }
}

int kws_infer(const int8_t feats[KWS_NUM_FRAMES][KWS_NUM_MFCC],
              int8_t logits[KWS_NUM_CLASSES])
{
    const int8_t *in = &feats[0][0];
    for (int i = 0; i < KWS_NUM_CONV_LAYERS; i++) {
        int8_t *out = (i & 1) ? act_b : act_a;
        kws_conv_s8(&kws_conv_layers[i], in, out);
        in = out;
    }

    /* Average pool 25x5 VALID (in/out scale and zero point identical, so
     * plain rounded mean; activation NONE = full int8 range). */
    int8_t pooled[KWS_ACT_C] __attribute__((aligned(8)));
    for (int c = 0; c < KWS_ACT_C; c++) {
        int32_t acc = 0;
        for (int i = 0; i < KWS_ACT_H * KWS_ACT_W; i++)
            acc += in[i * KWS_ACT_C + c];
        acc = acc > 0 ? (acc + KWS_POOL_DIV / 2) / KWS_POOL_DIV
                      : (acc - KWS_POOL_DIV / 2) / KWS_POOL_DIV;
        if (acc < -128) acc = -128;
        if (acc > 127) acc = 127;
        pooled[c] = (int8_t)acc;
    }

    const kws_fc_layer_t *fc = &kws_fc_layer;
    int best = 0;
    for (int o = 0; o < KWS_NUM_CLASSES; o++) {
        const int8_t *w = &fc->weights[o * KWS_FC_IN];
#ifdef BENCH_IMPL_INTRINSICS
        /* sum w*(p - zp) = sum w*p - zp*sum w, exact in int32 */
        int32_t acc = fc->bias[o] - fc->in_zp * dot64_s8(w, dot_ones)
                    + dot64_s8(w, pooled);
#else
        int32_t acc = fc->bias[o];
        for (int i = 0; i < KWS_FC_IN; i++)
            acc += w[i] * (pooled[i] - fc->in_zp);
#endif
        int32_t v = requant_s32(acc, fc->mult, fc->shift) + fc->out_zp;
        if (v < -128) v = -128;
        if (v > 127) v = 127;
        logits[o] = (int8_t)v;
        if (logits[o] > logits[best])
            best = o;
    }
    return best;
}
