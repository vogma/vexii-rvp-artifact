#!/usr/bin/env python3
"""Generate the frozen fixed-point tables for the JPEG benchmark.

Stdlib only. This file IS the numeric contract record for the encoder (the
`gen_coeffs.py` precedent from sw/audio): float math is used here to derive the
colour matrix and the DCT basis, everything is quantized once, the bounds and
exactness properties are asserted, and the target C never re-derives anything.
`src/jpeg.h` mirrors the shift/scale constants; `data/jpeg_tables.{h,c}` carry
the values. The acceptance oracle is the scalar fixed-point C, not this script.

===========================================================================
Contracts frozen here (mirrored by src/color.c, src/dct.c, src/quant.c and
their intrinsics paths -- every scalar expression below is written to be the
exact semantics of one draft-P packed operation, so scalar/SWAR/RVP builds
are bit-identical by construction, not by luck).

1. RGB565 -> YCbCr, JFIF full range (src/color.c)

     r8 = (r5 << 3) | (r5 >> 2)      g8 = (g6 << 2) | (g6 >> 4)
     b8 = (b5 << 3) | (b5 >> 2)      -- bit replication, exact 5/6 -> 8 bit

     Y  = ((CY [0]*r8 + CY [1]*g8 + CY [2]*b8 + 2^14) >> 15) - 128
     Cb =  (CCB[0]*r8 + CCB[1]*g8 + CCB[2]*b8 + 2^14) >> 15
     Cr =  (CCR[0]*r8 + CCR[1]*g8 + CCR[2]*b8 + 2^14) >> 15

   Q15 coefficients, rounded by the largest-remainder rule so that the rows
   sum EXACTLY to 2^15 (luma) and 0 (chroma): white maps to Y=255 and grey to
   Cb=Cr=0 with no residual bias.  The chroma rows carry no +128 term -- the
   JPEG level shift and the chroma bias cancel, so all three planes leave this
   stage already centred, as signed int16.  int32 accumulation is wrap-free
   because sum(|c|) * 255 = 8355840 < 2^31.
   `(acc + 2^14) >> 15` is exactly one packed rounding shift (psrari.w, i.e.
   __riscv_psshar_s_i32x2(acc, -15)).

   4:2:0 chroma decimation: cb = (a + b + c + d + 2) >> 2 over the 2x2 group of
   per-pixel values -- exactly psrari.h by 2 on the pairwise sums.

2. 8x8 forward DCT, even/odd matrix form (src/dct.c)

     s[i] = x[i] + x[7-i]   d[i] = x[i] - x[7-i]      i = 0..3
     X[2k]   = sum_i DCT_EVEN[k][i] * s[i]            (Q15 matrix)
     X[2k+1] = sum_i DCT_ODD [k][i] * d[i]
     pass 1 (rows):    r[u] = (acc + 2^(S1-1)) >> S1     S1 = 10
     pass 2 (columns): c[v] = (acc + 2^(S2-1)) >> S2     S2 = 20

   The matrices are the orthonormal JPEG FDCT basis rows folded by the
   even/odd symmetry, so the two passes together compute exactly
   S(u,v) = 1/4 C(u) C(v) sum s(x,y) cos(..) cos(..) -- the standard's own
   normalisation, which is what the Annex K quantisation tables assume.
   S1 + S2 = 30 = 2 * 15 restores unit scale; S1 = 10 is the largest split
   that keeps every pass-1 result and every pass-2 butterfly inside int16
   (asserted below), and the smallest that keeps 5 fractional guard bits.
   Each 4-tap dot is one `pm4adda.h` (RV64) or two `pm2adda.h` (RV32); each
   butterfly is one `padd.h`/`psub.h`.

3. Quantisation, divider-free (src/quant.c)

     s = c >> 15  (arithmetic, all-ones iff c < 0)
     a = (c ^ s) - s                                   = |c|
     m = ((a + (Q >> 1)) * RECIP) >> 16                = (a + Q/2) / Q
     q = (m ^ s) - s                                   = sign(c) * m

   RECIP[k] = ceil(2^16 / Q[k]); the (a + Q/2) * RECIP >> 16 == (a + Q/2) / Q
   identity is verified EXHAUSTIVELY below for every table entry and every
   0 <= a + Q/2 <= 2047 + 127 (the 12-bit JPEG coefficient range plus the
   largest possible bias).  `m` is one `pmulh.h`; the abs/sign-restore pair is
   psrai.h + xor + psub.h.  The core has no divider, so this is not an
   optimisation but the only implementation.

4. Huffman (src/huffman.c) -- Annex K tables, expanded here into
   (code, length) arrays indexed by symbol, plus the raw BITS/HUFFVAL lists
   the DHT segment needs.  Scalar in every build, by design.
===========================================================================
"""

import argparse
import datetime
import math
import subprocess
import sys
from pathlib import Path

# --- geometry / quality (mirrored in src/jpeg.h) -----------------------------
WIDTH = 320
HEIGHT = 240
QUALITY = 85
COLOR_SHIFT = 15
DCT_SHIFT1 = 10
DCT_SHIFT2 = 20
DCT_MATRIX_SHIFT = 15
QUANT_SHIFT = 16
COEF_MAX = 2047                  # 12-bit JPEG coefficient range (contract bound)

# --- Annex K quantisation tables (ITU-T T.81 Table K.1 / K.2) ----------------
ANNEX_K_LUMA = [
    16, 11, 10, 16, 24, 40, 51, 61,
    12, 12, 14, 19, 26, 58, 60, 55,
    14, 13, 16, 24, 40, 57, 69, 56,
    14, 17, 22, 29, 51, 87, 80, 62,
    18, 22, 37, 56, 68, 109, 103, 77,
    24, 35, 55, 64, 81, 104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103, 99,
]
ANNEX_K_CHROMA = [
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
]

# --- Annex K Huffman tables (ITU-T T.81 Tables K.3 - K.6) --------------------
# BITS[i] = number of codes of length i+1; HUFFVAL = symbols in code order.
DC_LUMA_BITS = [0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0]
DC_LUMA_VALS = list(range(12))
DC_CHROMA_BITS = [0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0]
DC_CHROMA_VALS = list(range(12))

AC_LUMA_BITS = [0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d]
AC_LUMA_VALS = [
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12,
    0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08,
    0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16,
    0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
    0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79,
    0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98,
    0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
    0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
    0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4,
    0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
    0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa,
]
AC_CHROMA_BITS = [0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77]
AC_CHROMA_VALS = [
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21,
    0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
    0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
    0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34,
    0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38,
    0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78,
    0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96,
    0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
    0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2,
    0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9,
    0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa,
]

# The zigzag scan, pinned literally and cross-checked against the generated
# walk below (T.81 Figure A.6): ZIGZAG[i] = natural index of scan position i.
ZIGZAG = [
    0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
]


# --- colour matrix -----------------------------------------------------------
# BT.601 full-range JFIF rows.  Cb/Cr are stored WITHOUT the +128 bias.
COLOR_ROWS = [
    ("Y",  (0.299, 0.587, 0.114), 1 << COLOR_SHIFT),
    ("Cb", (-0.168736, -0.331264, 0.5), 0),
    ("Cr", (0.5, -0.418688, -0.081312), 0),
]


def quantize_row(weights, target):
    """Largest-remainder rounding of `weights` * 2^COLOR_SHIFT to an exact sum.

    Plain per-entry rounding leaves a +-1 residual that shows up as a DC bias
    on white (luma) or on grey (chroma); distributing the residual over the
    largest fractional remainders is the minimum-error way to remove it.
    """
    scaled = [w * (1 << COLOR_SHIFT) for w in weights]
    base = [math.floor(v) for v in scaled]
    residual = target - sum(base)
    order = sorted(range(len(scaled)), key=lambda i: (scaled[i] - base[i], i),
                   reverse=residual > 0)
    step = 1 if residual > 0 else -1
    for i in order[:abs(residual)]:
        base[i] += step
    assert sum(base) == target, (weights, base, target)
    for value, exact in zip(base, scaled):
        assert abs(value - exact) <= 1.0, (value, exact)
    return base


def color_matrix():
    rows = [(name, quantize_row(w, t)) for name, w, t in COLOR_ROWS]
    worst = max(sum(abs(c) for c in row) for _, row in rows)
    # int32 accumulation must not wrap for any 8-bit input.
    assert worst * 255 < (1 << 31), worst
    return rows, worst


# --- DCT basis ---------------------------------------------------------------

def dct_matrices():
    """Even/odd halves of the orthonormal 8-point DCT-II basis, in Q15."""
    def basis(u, n):
        c = 1.0 / math.sqrt(2.0) if u == 0 else 1.0
        return 0.5 * c * math.cos((2 * n + 1) * u * math.pi / 16.0)

    even = [[basis(2 * k, n) for n in range(4)] for k in range(4)]
    odd = [[basis(2 * k + 1, n) for n in range(4)] for k in range(4)]
    scale = 1 << DCT_MATRIX_SHIFT
    qe = [[round(v * scale) for v in row] for row in even]
    qo = [[round(v * scale) for v in row] for row in odd]
    for row in qe + qo:
        assert all(-32768 <= v <= 32767 for v in row), row
    return qe, qo


def dct_bounds(qe, qo):
    """Prove every intermediate of the two-pass DCT stays in range.

    The bounds are worst-case over the input box |x| <= 128 (the level-shifted
    luma range, and the chroma range too -- the Q15 chroma rows reach exactly
    +-128), so they hold for every possible image, not just this one.
    """
    row_abs = max(sum(abs(v) for v in row) for row in qe + qo)

    in_max = 128                       # level-shifted sample magnitude
    bf1 = 2 * in_max                   # pass-1 butterfly
    acc1 = row_abs * bf1               # pass-1 dot accumulator
    r1 = (acc1 + (1 << (DCT_SHIFT1 - 1))) >> DCT_SHIFT1
    bf2 = 2 * r1                       # pass-2 butterfly
    acc2 = row_abs * bf2               # pass-2 dot accumulator
    coef = (acc2 + (1 << (DCT_SHIFT2 - 1))) >> DCT_SHIFT2

    assert DCT_SHIFT1 + DCT_SHIFT2 == 2 * DCT_MATRIX_SHIFT
    assert bf1 <= 32767, bf1
    assert r1 <= 32767, r1                       # pass-1 output fits int16
    assert bf2 <= 32767, bf2                     # pass-2 butterfly fits int16
    assert acc1 < (1 << 31), acc1                # RV32 pm2adda accumulator
    assert acc2 < (1 << 31), acc2
    assert coef <= COEF_MAX, coef                # 12-bit JPEG range
    return dict(row_abs=row_abs, bf1=bf1, acc1=acc1, r1=r1, bf2=bf2,
                acc2=acc2, coef=coef)


# --- quantisation tables -----------------------------------------------------

def scale_table(base, quality):
    """libjpeg quality -> linear scale, then clamp to the 8-bit DQT range."""
    quality = max(1, min(100, quality))
    scale = 5000 // quality if quality < 50 else 200 - 2 * quality
    out = [max(1, min(255, (v * scale + 50) // 100)) for v in base]
    assert all(1 <= v <= 255 for v in out)
    return out


def reciprocals(table):
    """RECIP[k] = ceil(2^16 / Q[k]), verified exhaustively (contract 3)."""
    recip = []
    for q in table:
        r = -((-1 << QUANT_SHIFT) // q)          # ceil(2^QUANT_SHIFT / q)
        assert 0 < r <= 32767, (q, r)            # must fit an int16 lane
        limit = COEF_MAX + (q >> 1)
        for v in range(limit + 1):
            assert (v * r) >> QUANT_SHIFT == v // q, (q, v, r)
        recip.append(r)
    return recip


# --- Huffman table expansion -------------------------------------------------

def expand_huffman(bits, vals, name):
    """BITS/HUFFVAL -> {symbol: (code, length)}, per T.81 Annex C."""
    assert len(bits) == 16, name
    assert sum(bits) == len(vals), (name, sum(bits), len(vals))
    assert len(set(vals)) == len(vals), name
    codes = {}
    code = 0
    k = 0
    for length in range(1, 17):
        for _ in range(bits[length - 1]):
            assert code < (1 << length), (name, length, code)
            codes[vals[k]] = (code, length)
            code += 1
            k += 1
        code <<= 1
    # Prefix-freeness: no code may be a prefix of a longer one.
    ordered = sorted(codes.values(), key=lambda cl: cl[1])
    for i, (c1, l1) in enumerate(ordered):
        for c2, l2 in ordered[i + 1:]:
            assert (c2 >> (l2 - l1)) != c1, (name, c1, l1, c2, l2)
    return codes


def zigzag_walk():
    """Regenerate T.81 Figure A.6 to cross-check the pinned ZIGZAG literal."""
    order = []
    for s in range(15):
        cells = [(r, s - r) for r in range(8) if 0 <= s - r < 8]
        order += cells if s % 2 else cells[::-1]
    return [r * 8 + c for r, c in order]


# --- emission ----------------------------------------------------------------

def git_state(repo):
    try:
        rev = subprocess.run(["git", "-C", str(repo), "rev-parse", "--short", "HEAD"],
                             capture_output=True, text=True, check=True).stdout.strip()
        dirty = subprocess.run(["git", "-C", str(repo), "status", "--porcelain"],
                               capture_output=True, text=True, check=True).stdout
        return rev + ("+dirty" if dirty.strip() else "")
    except Exception:
        return "unknown"


def fmt_rows(values, per_row=8, fmt=str, indent="    "):
    lines = []
    for off in range(0, len(values), per_row):
        lines.append(indent + ", ".join(fmt(v) for v in values[off:off + per_row]) + ",")
    return "\n".join(lines)


def huff_rows(codes, size):
    rows = []
    for off in range(0, size, 4):
        cells = []
        for sym in range(off, min(off + 4, size)):
            code, length = codes.get(sym, (0, 0))
            cells.append("{ 0x%04x, %2d }" % (code, length))
        rows.append("    " + ", ".join(cells) + ",")
    return "\n".join(rows)


def build():
    colors, color_abs = color_matrix()
    qe, qo = dct_matrices()
    bounds = dct_bounds(qe, qo)
    ql = scale_table(ANNEX_K_LUMA, QUALITY)
    qc = scale_table(ANNEX_K_CHROMA, QUALITY)
    rl = reciprocals(ql)
    rc = reciprocals(qc)
    assert zigzag_walk() == ZIGZAG, zigzag_walk()
    assert sorted(ZIGZAG) == list(range(64))
    huff = {
        "dc_luma": expand_huffman(DC_LUMA_BITS, DC_LUMA_VALS, "dc_luma"),
        "dc_chroma": expand_huffman(DC_CHROMA_BITS, DC_CHROMA_VALS, "dc_chroma"),
        "ac_luma": expand_huffman(AC_LUMA_BITS, AC_LUMA_VALS, "ac_luma"),
        "ac_chroma": expand_huffman(AC_CHROMA_BITS, AC_CHROMA_VALS, "ac_chroma"),
    }
    # The DC tables must cover every magnitude category the contract can
    # produce, and the AC tables every (run, size) the encoder can emit.
    # Worst case over the whole contract range: the smallest quantiser at the
    # DC / at any AC position, against |coef| <= COEF_MAX.
    dc_q = min(ql[0], qc[0])
    ac_q = min(ql[1:] + qc[1:])
    max_dc_cat = (2 * ((COEF_MAX + (dc_q >> 1)) // dc_q)).bit_length()
    max_ac_size = ((COEF_MAX + (ac_q >> 1)) // ac_q).bit_length()
    assert max_dc_cat <= 11, max_dc_cat         # baseline DC category limit
    assert max_ac_size <= 10, max_ac_size       # baseline AC size limit
    for cat in range(12):
        assert cat in huff["dc_luma"] and cat in huff["dc_chroma"], cat
    for run in range(16):
        for size in range(1, 11):
            sym = (run << 4) | size
            assert sym in huff["ac_luma"] and sym in huff["ac_chroma"], sym
    assert 0x00 in huff["ac_luma"] and 0xf0 in huff["ac_luma"]
    return colors, color_abs, qe, qo, bounds, ql, qc, rl, rc, huff


def emit(out_dir, repo):
    (colors, color_abs, qe, qo, bounds, ql, qc, rl, rc, huff) = build()
    stamp = (f"generator: host/gen_tables.py @ {git_state(repo)}, "
             f"{datetime.date.today().isoformat()}")

    header = f"""/* GENERATED by host/gen_tables.py; do not edit.
 * {stamp}
 */
#ifndef RVP_JPEG_TABLES_H
#define RVP_JPEG_TABLES_H

#include <stdint.h>
#include "jpeg.h"

/* Q15 JFIF colour rows, {{r, g, b}}; chroma rows carry no +128 bias. */
extern const int16_t jpeg_color_y[4];
extern const int16_t jpeg_color_cb[4];
extern const int16_t jpeg_color_cr[4];

/* Even/odd halves of the orthonormal 8-point DCT-II basis, Q15. */
extern const int16_t jpeg_dct_even[4][4];
extern const int16_t jpeg_dct_odd[4][4];

/* Quantisation tables in NATURAL order, quality {QUALITY}, with the matching
 * ceil(2^{QUANT_SHIFT}/Q) reciprocals and half-step biases. */
extern const uint8_t jpeg_quant[JPEG_QUANT_TABLES][64];
extern const int16_t jpeg_recip[JPEG_QUANT_TABLES][64];
extern const int16_t jpeg_qbias[JPEG_QUANT_TABLES][64];

/* ZIGZAG[i] = natural index of scan position i; ZIGZAG_INV is its inverse
 * (the permutation src/quant.c applies on store). */
extern const uint8_t jpeg_zigzag[64];
extern const uint8_t jpeg_zigzag_inv[64];

/* Annex K entropy tables: (code, length) by symbol for encoding, plus the raw
 * BITS/HUFFVAL lists the DHT segment carries. */
extern const jpeg_huff_code_t jpeg_dc_code[JPEG_HUFF_CLASSES][JPEG_DC_SYMBOLS];
extern const jpeg_huff_code_t jpeg_ac_code[JPEG_HUFF_CLASSES][JPEG_AC_SYMBOLS];
extern const uint8_t jpeg_dc_bits[JPEG_HUFF_CLASSES][16];
extern const uint8_t jpeg_dc_vals[JPEG_HUFF_CLASSES][{len(DC_LUMA_VALS)}];
extern const uint8_t jpeg_ac_bits[JPEG_HUFF_CLASSES][16];
extern const uint8_t jpeg_ac_vals[JPEG_HUFF_CLASSES][{len(AC_LUMA_VALS)}];

#endif /* RVP_JPEG_TABLES_H */
"""

    color_lines = []
    for name, row in colors:
        color_lines.append(
            f"const int16_t jpeg_color_{name.lower()}[4]"
            " __attribute__((aligned(8))) = {\n"
            f"    {row[0]}, {row[1]}, {row[2]}, 0"
            f"    /* {name}: sum = {sum(row)} */\n}};")

    def matrix(name, rows):
        body = "\n".join(
            "    { " + ", ".join("%6d" % v for v in row) + " },"
            for row in rows)
        return (f"const int16_t {name}[4][4] __attribute__((aligned(8))) = {{\n"
                f"{body}\n}};")

    source = f"""/* GENERATED by host/gen_tables.py; do not edit.
 * {stamp}
 *
 * Colour: JFIF full-range BT.601 in Q{COLOR_SHIFT}, largest-remainder rounded to
 * exact row sums ({(1 << COLOR_SHIFT)} / 0 / 0); max sum|c| = {color_abs}, so the
 * int32 dot is wrap-free for 8-bit inputs ({color_abs} * 255 = {color_abs * 255}).
 * DCT: orthonormal JPEG basis in Q{DCT_MATRIX_SHIFT}, even/odd split; worst-case
 * row sum {bounds['row_abs']} gives pass-1 |acc| <= {bounds['acc1']}, |r| <= {bounds['r1']},
 * pass-2 butterfly <= {bounds['bf2']}, |acc| <= {bounds['acc2']} (< 2^31) and
 * |coef| <= {bounds['coef']} (<= {COEF_MAX}).
 * Quant: Annex K at quality {QUALITY}; Q in [{min(ql + qc)}, {max(ql + qc)}], reciprocals
 * verified exhaustively against integer division over the whole contract range.
 * The full contract is the generator docstring; src/jpeg.h mirrors the shifts.
 */
#include "jpeg_tables.h"

{chr(10).join(color_lines)}

{matrix("jpeg_dct_even", qe)}

{matrix("jpeg_dct_odd", qo)}

const uint8_t jpeg_quant[JPEG_QUANT_TABLES][64] = {{
    {{  /* luminance */
{fmt_rows(ql, 8, lambda v: "%3d" % v, "        ")}
    }},
    {{  /* chrominance */
{fmt_rows(qc, 8, lambda v: "%3d" % v, "        ")}
    }},
}};

const int16_t jpeg_recip[JPEG_QUANT_TABLES][64] __attribute__((aligned(8))) = {{
    {{
{fmt_rows(rl, 8, lambda v: "%6d" % v, "        ")}
    }},
    {{
{fmt_rows(rc, 8, lambda v: "%6d" % v, "        ")}
    }},
}};

const int16_t jpeg_qbias[JPEG_QUANT_TABLES][64] __attribute__((aligned(8))) = {{
    {{
{fmt_rows([q >> 1 for q in ql], 8, lambda v: "%3d" % v, "        ")}
    }},
    {{
{fmt_rows([q >> 1 for q in qc], 8, lambda v: "%3d" % v, "        ")}
    }},
}};

const uint8_t jpeg_zigzag[64] = {{
{fmt_rows(ZIGZAG, 8, lambda v: "%2d" % v)}
}};

const uint8_t jpeg_zigzag_inv[64] = {{
{fmt_rows([ZIGZAG.index(k) for k in range(64)], 8, lambda v: "%2d" % v)}
}};

const jpeg_huff_code_t jpeg_dc_code[JPEG_HUFF_CLASSES][JPEG_DC_SYMBOLS] = {{
    {{
{huff_rows(huff["dc_luma"], 12)}
    }},
    {{
{huff_rows(huff["dc_chroma"], 12)}
    }},
}};

const jpeg_huff_code_t jpeg_ac_code[JPEG_HUFF_CLASSES][JPEG_AC_SYMBOLS] = {{
    {{
{huff_rows(huff["ac_luma"], 256)}
    }},
    {{
{huff_rows(huff["ac_chroma"], 256)}
    }},
}};

const uint8_t jpeg_dc_bits[JPEG_HUFF_CLASSES][16] = {{
    {{ {", ".join(str(v) for v in DC_LUMA_BITS)} }},
    {{ {", ".join(str(v) for v in DC_CHROMA_BITS)} }},
}};

const uint8_t jpeg_dc_vals[JPEG_HUFF_CLASSES][{len(DC_LUMA_VALS)}] = {{
    {{ {", ".join(str(v) for v in DC_LUMA_VALS)} }},
    {{ {", ".join(str(v) for v in DC_CHROMA_VALS)} }},
}};

const uint8_t jpeg_ac_bits[JPEG_HUFF_CLASSES][16] = {{
    {{ {", ".join(str(v) for v in AC_LUMA_BITS)} }},
    {{ {", ".join(str(v) for v in AC_CHROMA_BITS)} }},
}};

const uint8_t jpeg_ac_vals[JPEG_HUFF_CLASSES][{len(AC_LUMA_VALS)}] = {{
    {{
{fmt_rows(AC_LUMA_VALS, 12, lambda v: "0x%02x" % v, "        ")}
    }},
    {{
{fmt_rows(AC_CHROMA_VALS, 12, lambda v: "0x%02x" % v, "        ")}
    }},
}};
"""

    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "jpeg_tables.h").write_text(header, encoding="utf-8")
    (out_dir / "jpeg_tables.c").write_text(source, encoding="utf-8")
    return colors, bounds, ql, qc


def selftest():
    colors, color_abs, qe, qo, bounds, ql, qc, rl, rc, huff = build()
    # Colour rows must be the classic JFIF integer constants at Q15.
    assert dict(colors)["Y"] == [9798, 19235, 3735], colors
    assert dict(colors)["Cb"] == [-5529, -10855, 16384], colors
    assert dict(colors)["Cr"] == [16384, -13720, -2664], colors
    # White -> 255, black -> 0, grey -> chroma 0, over the whole 8-bit cube edge.
    for value in (0, 1, 127, 128, 254, 255):
        y = (sum(c * value for c in dict(colors)["Y"]) + (1 << 14)) >> 15
        cb = (sum(c * value for c in dict(colors)["Cb"]) + (1 << 14)) >> 15
        cr = (sum(c * value for c in dict(colors)["Cr"]) + (1 << 14)) >> 15
        assert y == value, (value, y)
        assert cb == 0 and cr == 0, (value, cb, cr)
    # Centred chroma stays inside the DCT input box the bounds assume.
    extremes = []
    for r in (0, 255):
        for g in (0, 255):
            for b in (0, 255):
                for name in ("Cb", "Cr"):
                    row = dict(colors)[name]
                    extremes.append((row[0] * r + row[1] * g + row[2] * b
                                     + (1 << 14)) >> 15)
    assert max(abs(v) for v in extremes) <= 128, (min(extremes), max(extremes))

    # The quantized DCT matrices must reproduce the float basis and, through
    # the two pinned passes, the reference floating-point 2-D DCT.
    scale = float(1 << DCT_MATRIX_SHIFT)
    for k in range(4):
        for n in range(4):
            ref_e = 0.5 * (1 / math.sqrt(2) if k == 0 else 1) * \
                math.cos((2 * n + 1) * (2 * k) * math.pi / 16)
            ref_o = 0.5 * math.cos((2 * n + 1) * (2 * k + 1) * math.pi / 16)
            assert abs(qe[k][n] / scale - ref_e) <= 0.5 / scale + 1e-12
            assert abs(qo[k][n] / scale - ref_o) <= 0.5 / scale + 1e-12

    def fixed_dct(block):
        def pass1(src, shift):
            dst = [0] * 64
            for row in range(8):
                x = src[row * 8:row * 8 + 8]
                s = [x[i] + x[7 - i] for i in range(4)]
                d = [x[i] - x[7 - i] for i in range(4)]
                for k in range(4):
                    ae = sum(qe[k][i] * s[i] for i in range(4))
                    ao = sum(qo[k][i] * d[i] for i in range(4))
                    dst[(2 * k) * 8 + row] = (ae + (1 << (shift - 1))) >> shift
                    dst[(2 * k + 1) * 8 + row] = (ao + (1 << (shift - 1))) >> shift
            return dst
        return pass1(pass1(block, DCT_SHIFT1), DCT_SHIFT2)

    def float_dct(block):
        out = [0.0] * 64
        for u in range(8):
            for v in range(8):
                cu = 1 / math.sqrt(2) if u == 0 else 1.0
                cv = 1 / math.sqrt(2) if v == 0 else 1.0
                acc = 0.0
                for y in range(8):
                    for x in range(8):
                        acc += (block[y * 8 + x]
                                * math.cos((2 * x + 1) * v * math.pi / 16)
                                * math.cos((2 * y + 1) * u * math.pi / 16))
                out[u * 8 + v] = 0.25 * cu * cv * acc
        return out

    rng = 12345
    worst = 0.0
    peak = 0
    for trial in range(40):
        block = []
        for _ in range(64):
            rng = (rng * 1103515245 + 12345) & 0x7fffffff
            block.append((rng % 257) - 128)
        if trial == 0:
            block = [-128] * 64
        elif trial == 1:
            block = [127 if (i // 8 + i % 8) % 2 else -128 for i in range(64)]
        got = fixed_dct(block)
        ref = float_dct(block)
        worst = max(worst, max(abs(g - r) for g, r in zip(got, ref)))
        peak = max(peak, max(abs(v) for v in got))
    assert worst < 1.0, worst          # < 1 LSB of the 12-bit coefficient scale
    assert peak <= COEF_MAX, peak
    assert fixed_dct([-128] * 64)[0] == -1024      # flat block -> exact DC

    # Reciprocal exactness is asserted inside reciprocals(); re-state the
    # bound that makes it meaningful, and the int16 lane fit.
    assert max(rl + rc) <= 32767
    for table, recip in ((ql, rl), (qc, rc)):
        for q, r in zip(table, recip):
            limit = COEF_MAX + (q >> 1)
            assert (limit * r) >> QUANT_SHIFT == limit // q

    # Huffman: Annex K lengths, prefix-freeness and coverage (in build()).
    assert huff["dc_luma"][0] == (0, 2), huff["dc_luma"][0]
    assert huff["ac_luma"][0x01] == (0, 2), huff["ac_luma"][0x01]
    assert len(huff["ac_luma"]) == 162 and len(huff["ac_chroma"]) == 162
    assert sum(AC_LUMA_BITS) == len(AC_LUMA_VALS)
    assert sum(AC_CHROMA_BITS) == len(AC_CHROMA_VALS)

    print("gen_tables selftest: OK "
          f"(dct worst |fixed-float| = {worst:.3f} LSB, peak |coef| = {peak}, "
          f"Q in [{min(ql + qc)}, {max(ql + qc)}])")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", type=Path,
                        default=Path(__file__).resolve().parents[1] / "data")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()
    repo = Path(__file__).resolve().parents[3]
    colors, bounds, ql, qc = emit(args.out_dir, repo)
    for name, row in colors:
        print(f"color {name}: {row} (sum {sum(row)})")
    print(f"dct bounds: {bounds}")
    print(f"quant q{QUALITY}: luma [{min(ql)}, {max(ql)}], "
          f"chroma [{min(qc)}, {max(qc)}]")
    print(f"wrote {args.out_dir}/jpeg_tables.{{h,c}}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
