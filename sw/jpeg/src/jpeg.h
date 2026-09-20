/* JPEG benchmark pipeline contract (see ../README.md).
 *
 * Geometry, stage ABI and the fixed-point constants. Every numeric value here
 * mirrors host/gen_tables.py, whose docstring IS the contract record; the
 * generated data/jpeg_tables.c carries the tables those constants describe.
 * Changing anything in this header means regenerating data/ and the goldens.
 *
 * Baseline sequential JFIF, 4:2:0, no restart markers, fixed Annex K tables.
 * Arithmetic-shift-right of negative values is used throughout (GCC defines
 * it as arithmetic; the draft-P shifts it stands in for are too).
 */
#ifndef RVP_JPEG_H
#define RVP_JPEG_H

#include <stdint.h>

/* --- geometry -------------------------------------------------------------- */

#define JPEG_WIDTH              320u
#define JPEG_HEIGHT             240u
#define JPEG_PIXELS             (JPEG_WIDTH * JPEG_HEIGHT)   /* 76,800 */

/* 4:2:0 -> the MCU is 16x16 and carries 4 luma + 1 Cb + 1 Cr block. 320x240
 * divides exactly into 20x15 MCUs, so there is no edge-padding path at all. */
#define JPEG_MCU_W               16u
#define JPEG_MCU_H               16u
#define JPEG_MCU_COLS            (JPEG_WIDTH / JPEG_MCU_W)    /* 20  */
#define JPEG_MCU_ROWS            (JPEG_HEIGHT / JPEG_MCU_H)   /* 15  */
#define JPEG_MCUS                (JPEG_MCU_COLS * JPEG_MCU_ROWS)
#define JPEG_BLOCKS_PER_MCU       6u
#define JPEG_BLOCKS              (JPEG_MCUS * JPEG_BLOCKS_PER_MCU)  /* 1800 */

/* Block order inside an MCU (the interleave the scan uses, and the order the
 * stage CRCs walk): Y00 Y01 Y10 Y11 Cb Cr. */
#define JPEG_BLK_Y00 0u
#define JPEG_BLK_Y01 1u
#define JPEG_BLK_Y10 2u
#define JPEG_BLK_Y11 3u
#define JPEG_BLK_CB  4u
#define JPEG_BLK_CR  5u

#define JPEG_COMPONENTS           3u
#define JPEG_QUANT_TABLES         2u    /* 0 = luma, 1 = chroma */
#define JPEG_HUFF_CLASSES         2u    /* 0 = luma, 1 = chroma */
#define JPEG_DC_SYMBOLS          12u    /* magnitude categories 0..11 */
#define JPEG_AC_SYMBOLS         256u    /* (run << 4) | size            */

#if JPEG_WIDTH % JPEG_MCU_W || JPEG_HEIGHT % JPEG_MCU_H
#error "4:2:0 geometry must divide into whole 16x16 MCUs (no padding path)"
#endif

/* --- fixed-point contract (host/gen_tables.py) ----------------------------- */

#define JPEG_QUALITY             85     /* libjpeg quality -> Annex K scaling */
#define JPEG_COLOR_SHIFT         15     /* Q15 JFIF colour matrix             */
#define JPEG_DCT_MATRIX_SHIFT    15     /* Q15 DCT basis                      */
#define JPEG_DCT_SHIFT1          10     /* pass-1 (rows) descale              */
#define JPEG_DCT_SHIFT2          20     /* pass-2 (columns) descale           */
#define JPEG_QUANT_SHIFT         16     /* reciprocal multiply, one pmulh.h   */
#define JPEG_COEF_MAX          2047     /* 12-bit coefficient range, asserted */

#if JPEG_DCT_SHIFT1 + JPEG_DCT_SHIFT2 != 2 * JPEG_DCT_MATRIX_SHIFT
#error "the two DCT descales must undo exactly the two Q15 matrix products"
#endif

/* --- shared helpers -------------------------------------------------------- */

/* Rounding arithmetic right shift: (v + 2^(s-1)) >> s. This is exactly one
 * psrari/psshar lane, and the descale used by every stage. */
static inline int32_t jpeg_rsr32(int32_t v, unsigned s)
{
    return (v + (int32_t)(1u << (s - 1))) >> s;
}

/* Branchless |v| / sign-restore pair (contract 3): s = v >> 15 is all-ones
 * exactly when v < 0, so (v ^ s) - s is |v| and re-applying it restores the
 * sign. Written this way so the packed path is the same three operations. */
static inline int32_t jpeg_sign16(int32_t v) { return v >> 15; }
static inline int32_t jpeg_applysign(int32_t v, int32_t s) { return (v ^ s) - s; }

typedef struct {
    uint16_t code;
    uint16_t len;      /* 0 = symbol not in the table (encoder never emits it) */
} jpeg_huff_code_t;

/* --- stage ABI ------------------------------------------------------------- */
/* Stage implementations keep these names for every IMPL; variant selection is
 * compile-time inside the source files under BENCH_IMPL_{SCALAR,SWAR,
 * INTRINSICS}, so callers and the generated goldens see one ABI. Blocks are
 * int16[64] in natural (row-major) order until quantisation, which stores in
 * zigzag order. All block arrays are 8-byte aligned by their definitions. */

typedef int16_t jpeg_block_t[64];

/* RGB565 (row-major, JPEG_WIDTH stride) -> 6 centred int16 blocks. `src`
 * points at the MCU's top-left pixel. */
void jpeg_color_mcu(const uint16_t *src, jpeg_block_t out[JPEG_BLOCKS_PER_MCU]);

/* 8x8 forward DCT over the 6 blocks of one MCU. */
void jpeg_dct_mcu(const jpeg_block_t in[JPEG_BLOCKS_PER_MCU],
                  jpeg_block_t out[JPEG_BLOCKS_PER_MCU]);

/* Quantise + zigzag-permute the 6 blocks of one MCU. */
void jpeg_quant_mcu(const jpeg_block_t in[JPEG_BLOCKS_PER_MCU],
                    jpeg_block_t out[JPEG_BLOCKS_PER_MCU]);

/* Kernel-table entry points (the micro-kernel rows reuse these, no second
 * implementation): one block of the DCT, one MCU of the colour conversion. */
void jpeg_dct_block(const int16_t in[64], int16_t out[64]);

#endif /* RVP_JPEG_H */
