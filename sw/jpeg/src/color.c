/* RGB565 -> level-shifted YCbCr with 4:2:0 chroma decimation
 * (BENCH kernel row: RGB->YCbCr; contract 1 in host/gen_tables.py).
 *
 * Per pixel, with r8/g8/b8 the bit-replicated 5/6/5 -> 8 expansions:
 *
 *   Y  = ((cy [0]*r8 + cy [1]*g8 + cy [2]*b8 + 2^14) >> 15) - 128
 *   Cb =  (ccb[0]*r8 + ccb[1]*g8 + ccb[2]*b8 + 2^14) >> 15
 *   Cr =  (ccr[0]*r8 + ccr[1]*g8 + ccr[2]*b8 + 2^14) >> 15
 *
 * then cb/cr are decimated 2x2 with (a+b+c+d+2) >> 2. The chroma rows carry no
 * +128 bias, so all three planes leave this stage already centred.
 *
 * The packed paths keep one pixel per LANE: the 5/6/5 unpack becomes five
 * packed shifts and two masks for the whole group, and each colour row is a
 * lane-wise widening MAC chain. RV64 does four pixels per step
 * (pmul.w.hXX / pmacc.w.hXX into two int32 lanes, one psrari.w descale per
 * half, one ppaire.h to narrow and re-interleave); RV32 does two, with the
 * scalar-accumulator spelling of the same instructions (macc.hXX). The
 * alternative -- one pixel's {R,G,B} across the lanes of a single pm4adda.h
 * dot -- barely beats scalar: it needs the unpack per pixel plus three
 * lane-assembly ops to build every dot operand.
 *
 * Every scalar expression below is the exact semantics of the packed op that
 * replaces it, so scalar/SWAR/intrinsics results are bit-identical by
 * construction. There is no separate SWAR path (README).
 */
#include "jpeg.h"
#include "jpeg_tables.h"

#define JPEG_COLOR_ROUND ((int32_t)1 << (JPEG_COLOR_SHIFT - 1))

/* Destination luma block for MCU row `r`, column half `h` (0 = cols 0-7). */
static inline unsigned luma_block(unsigned r, unsigned h)
{
    return (r < 8u) ? (h ? JPEG_BLK_Y01 : JPEG_BLK_Y00)
                    : (h ? JPEG_BLK_Y11 : JPEG_BLK_Y10);
}

#if defined(BENCH_IMPL_INTRINSICS) && __riscv_xlen == 64
/* ===== RV64: four pixels per lane group ==================================== */
#include "riscv_packed_simd.h"

typedef struct { int16x4_t r, g, b; } jpeg_rgb_t;

static inline jpeg_rgb_t unpack565(const uint16_t *src)
{
    const uint16x4_t m6 = __RVP_PUN(uint16x4_t, (uint64_t)0x003f003f003f003fu);
    const uint16x4_t m5 = __RVP_PUN(uint16x4_t, (uint64_t)0x001f001f001f001fu);
    const uint16x4_t px = __riscv_pld_u16x4((uint16_t *)src);
    const uint16x4_t r5 = __riscv_psrl_s_u16x4(px, 11);
    const uint16x4_t g6 = __riscv_psrl_s_u16x4(px, 5) & m6;
    const uint16x4_t b5 = px & m5;
    jpeg_rgb_t out;
    out.r = (int16x4_t)(__riscv_psll_s_u16x4(r5, 3) | __riscv_psrl_s_u16x4(r5, 2));
    out.g = (int16x4_t)(__riscv_psll_s_u16x4(g6, 2) | __riscv_psrl_s_u16x4(g6, 4));
    out.b = (int16x4_t)(__riscv_psll_s_u16x4(b5, 3) | __riscv_psrl_s_u16x4(b5, 2));
    return out;
}

/* One colour row over the whole group: three widening MACs per half, one
 * rounding descale per half, one narrow+interleave. ppaire.h takes the low
 * halfword of each 32-bit lane of both operands, so {e0,o0,e1,o1} puts the
 * four pixels back in order. */
static inline int16x4_t color_row(const jpeg_rgb_t *v, const int16x4_t c[3])
{
    int32x2_t even = __riscv_pmul_h00_i32x2(v->r, c[0]);
    int32x2_t odd  = __riscv_pmul_h11_i32x2(v->r, c[0]);
    even = __riscv_pmacc_h00_i32x2(even, v->g, c[1]);
    odd  = __riscv_pmacc_h11_i32x2(odd,  v->g, c[1]);
    even = __riscv_pmacc_h00_i32x2(even, v->b, c[2]);
    odd  = __riscv_pmacc_h11_i32x2(odd,  v->b, c[2]);
    even = __riscv_psshar_s_i32x2(even, -JPEG_COLOR_SHIFT);   /* psrari.w */
    odd  = __riscv_psshar_s_i32x2(odd,  -JPEG_COLOR_SHIFT);
    return __riscv_ppaire_i16x4(__RVP_PUN(int16x4_t, even),
                                __RVP_PUN(int16x4_t, odd));
}

/* 2x2 chroma average: vertical sum, pairwise horizontal sum through the
 * even/odd lane gathers, one rounding shift by 2 (psrari.h). Lanes 0 and 2
 * hold the two outputs. */
static inline int16x4_t chroma_avg(int16x4_t top, int16x4_t bot)
{
    const int16x4_t sum = __riscv_padd_i16x4(top, bot);
    return __riscv_psshar_s_i16x4(
        __riscv_padd_i16x4(__riscv_ppaire_i16x4(sum, sum),
                           __riscv_ppairo_i16x4(sum, sum)), -2);
}

void jpeg_color_mcu(const uint16_t *src, jpeg_block_t out[JPEG_BLOCKS_PER_MCU])
{
    const int16x4_t cy[3] = { __riscv_pmv_s_i16x4(jpeg_color_y[0]),
                              __riscv_pmv_s_i16x4(jpeg_color_y[1]),
                              __riscv_pmv_s_i16x4(jpeg_color_y[2]) };
    const int16x4_t ccb[3] = { __riscv_pmv_s_i16x4(jpeg_color_cb[0]),
                               __riscv_pmv_s_i16x4(jpeg_color_cb[1]),
                               __riscv_pmv_s_i16x4(jpeg_color_cb[2]) };
    const int16x4_t ccr[3] = { __riscv_pmv_s_i16x4(jpeg_color_cr[0]),
                               __riscv_pmv_s_i16x4(jpeg_color_cr[1]),
                               __riscv_pmv_s_i16x4(jpeg_color_cr[2]) };
    const int16x4_t level = __riscv_pmv_s_i16x4(128);

    for (unsigned r = 0; r < JPEG_MCU_H; r += 2) {
        int16_t *cbo = out[JPEG_BLK_CB] + (r >> 1) * 8;
        int16_t *cro = out[JPEG_BLK_CR] + (r >> 1) * 8;

        for (unsigned h = 0; h < 2; h++) {
            int16_t *y0 = out[luma_block(r, h)] + (r & 7u) * 8;

            for (unsigned x = 0; x < 8; x += 4) {
                const uint16_t *p = src + r * JPEG_WIDTH + h * 8 + x;
                const jpeg_rgb_t top = unpack565(p);
                const jpeg_rgb_t bot = unpack565(p + JPEG_WIDTH);
                const unsigned o = (h * 8 + x) >> 1;

                *(int16x4_t *)(void *)(y0 + x) =
                    __riscv_psub_i16x4(color_row(&top, cy), level);
                *(int16x4_t *)(void *)(y0 + 8 + x) =
                    __riscv_psub_i16x4(color_row(&bot, cy), level);

                const int16x4_t cb = chroma_avg(color_row(&top, ccb),
                                                color_row(&bot, ccb));
                const int16x4_t cr = chroma_avg(color_row(&top, ccr),
                                                color_row(&bot, ccr));
                cbo[o] = cb[0];
                cbo[o + 1] = cb[2];
                cro[o] = cr[0];
                cro[o + 1] = cr[2];
            }
        }
    }
}

#elif defined(BENCH_IMPL_INTRINSICS)
/* ===== RV32: two pixels per lane group ==================================== */
#include "riscv_packed_simd.h"

typedef struct { int16x2_t r, g, b; } jpeg_rgb_t;
typedef struct { int32_t even, odd; } jpeg_pair_t;

static inline jpeg_rgb_t unpack565(const uint16_t *src)
{
    const uint16x2_t m6 = __RVP_PUN(uint16x2_t, (uint32_t)0x003f003fu);
    const uint16x2_t m5 = __RVP_PUN(uint16x2_t, (uint32_t)0x001f001fu);
    const uint16x2_t px = __riscv_pld_u16x2((uint16_t *)src);
    const uint16x2_t r5 = __riscv_psrl_s_u16x2(px, 11);
    const uint16x2_t g6 = __riscv_psrl_s_u16x2(px, 5) & m6;
    const uint16x2_t b5 = px & m5;
    jpeg_rgb_t out;
    out.r = (int16x2_t)(__riscv_psll_s_u16x2(r5, 3) | __riscv_psrl_s_u16x2(r5, 2));
    out.g = (int16x2_t)(__riscv_psll_s_u16x2(g6, 2) | __riscv_psrl_s_u16x2(g6, 4));
    out.b = (int16x2_t)(__riscv_psll_s_u16x2(b5, 3) | __riscv_psrl_s_u16x2(b5, 2));
    return out;
}

/* macc.h00 / macc.h11 are the RV32 spelling of pmacc.w.hXX with a scalar
 * accumulator; seeding it with the rounding constant makes the descale a
 * plain arithmetic shift. */
static inline jpeg_pair_t color_row(const jpeg_rgb_t *v, const int16x2_t c[3])
{
    int32_t even = __riscv_macc_h00_i32(JPEG_COLOR_ROUND, v->r, c[0]);
    int32_t odd  = __riscv_macc_h11_i32(JPEG_COLOR_ROUND, v->r, c[0]);
    even = __riscv_macc_h00_i32(even, v->g, c[1]);
    odd  = __riscv_macc_h11_i32(odd,  v->g, c[1]);
    even = __riscv_macc_h00_i32(even, v->b, c[2]);
    odd  = __riscv_macc_h11_i32(odd,  v->b, c[2]);
    jpeg_pair_t out = { even >> JPEG_COLOR_SHIFT, odd >> JPEG_COLOR_SHIFT };
    return out;
}

void jpeg_color_mcu(const uint16_t *src, jpeg_block_t out[JPEG_BLOCKS_PER_MCU])
{
    const int16x2_t cy[3] = { __riscv_pmv_s_i16x2(jpeg_color_y[0]),
                              __riscv_pmv_s_i16x2(jpeg_color_y[1]),
                              __riscv_pmv_s_i16x2(jpeg_color_y[2]) };
    const int16x2_t ccb[3] = { __riscv_pmv_s_i16x2(jpeg_color_cb[0]),
                               __riscv_pmv_s_i16x2(jpeg_color_cb[1]),
                               __riscv_pmv_s_i16x2(jpeg_color_cb[2]) };
    const int16x2_t ccr[3] = { __riscv_pmv_s_i16x2(jpeg_color_cr[0]),
                               __riscv_pmv_s_i16x2(jpeg_color_cr[1]),
                               __riscv_pmv_s_i16x2(jpeg_color_cr[2]) };

    for (unsigned r = 0; r < JPEG_MCU_H; r += 2) {
        int16_t *cbo = out[JPEG_BLK_CB] + (r >> 1) * 8;
        int16_t *cro = out[JPEG_BLK_CR] + (r >> 1) * 8;

        for (unsigned h = 0; h < 2; h++) {
            int16_t *y0 = out[luma_block(r, h)] + (r & 7u) * 8;

            for (unsigned x = 0; x < 8; x += 2) {
                const uint16_t *p = src + r * JPEG_WIDTH + h * 8 + x;
                const jpeg_rgb_t top = unpack565(p);
                const jpeg_rgb_t bot = unpack565(p + JPEG_WIDTH);
                const unsigned o = (h * 8 + x) >> 1;

                const jpeg_pair_t yt = color_row(&top, cy);
                const jpeg_pair_t yb = color_row(&bot, cy);
                y0[x] = (int16_t)(yt.even - 128);
                y0[x + 1] = (int16_t)(yt.odd - 128);
                y0[8 + x] = (int16_t)(yb.even - 128);
                y0[8 + x + 1] = (int16_t)(yb.odd - 128);

                const jpeg_pair_t cbt = color_row(&top, ccb);
                const jpeg_pair_t cbb = color_row(&bot, ccb);
                const jpeg_pair_t crt = color_row(&top, ccr);
                const jpeg_pair_t crb = color_row(&bot, ccr);
                cbo[o] = (int16_t)((cbt.even + cbt.odd + cbb.even + cbb.odd + 2) >> 2);
                cro[o] = (int16_t)((crt.even + crt.odd + crb.even + crb.odd + 2) >> 2);
            }
        }
    }
}

#else
/* ===== scalar (and swar, which has no honest variant of this kernel) ====== */

typedef struct { int32_t r, g, b; } jpeg_rgb_t;

static inline jpeg_rgb_t unpack565(uint16_t px)
{
    const int32_t r5 = px >> 11, g6 = (px >> 5) & 0x3f, b5 = px & 0x1f;
    jpeg_rgb_t out;
    out.r = (r5 << 3) | (r5 >> 2);
    out.g = (g6 << 2) | (g6 >> 4);
    out.b = (b5 << 3) | (b5 >> 2);
    return out;
}

static inline int32_t color_row(const jpeg_rgb_t *v, const int16_t c[4])
{
    const int32_t acc = c[0] * v->r + c[1] * v->g + c[2] * v->b;
    return jpeg_rsr32(acc, JPEG_COLOR_SHIFT);
}

void jpeg_color_mcu(const uint16_t *src, jpeg_block_t out[JPEG_BLOCKS_PER_MCU])
{
    for (unsigned r = 0; r < JPEG_MCU_H; r += 2) {
        int16_t *cbo = out[JPEG_BLK_CB] + (r >> 1) * 8;
        int16_t *cro = out[JPEG_BLK_CR] + (r >> 1) * 8;

        for (unsigned h = 0; h < 2; h++) {
            int16_t *y0 = out[luma_block(r, h)] + (r & 7u) * 8;

            for (unsigned x = 0; x < 8; x += 2) {
                const uint16_t *p = src + r * JPEG_WIDTH + h * 8 + x;
                int32_t cb_sum = 0, cr_sum = 0;

                for (unsigned dx = 0; dx < 2; dx++) {
                    const jpeg_rgb_t top = unpack565(p[dx]);
                    const jpeg_rgb_t bot = unpack565(p[dx + JPEG_WIDTH]);
                    y0[x + dx] = (int16_t)(color_row(&top, jpeg_color_y) - 128);
                    y0[8 + x + dx] = (int16_t)(color_row(&bot, jpeg_color_y) - 128);
                    cb_sum += color_row(&top, jpeg_color_cb)
                            + color_row(&bot, jpeg_color_cb);
                    cr_sum += color_row(&top, jpeg_color_cr)
                            + color_row(&bot, jpeg_color_cr);
                }

                const unsigned o = (h * 8 + x) >> 1;
                cbo[o] = (int16_t)((cb_sum + 2) >> 2);
                cro[o] = (int16_t)((cr_sum + 2) >> 2);
            }
        }
    }
}

#endif
