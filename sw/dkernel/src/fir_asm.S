/* dkernel Q31 FIR -- hand-written RV32 P variants.
 *
 * WHY ASSEMBLY. Multiple C accumulator variables do not produce independent
 * hardware chains: every RV32 pair-destination intrinsic in
 * sw/include/riscv_packed_simd.h pins rd to a0:a1, so k C accumulators are
 * shuttled through one physical pair with mv's (see fir_intrinsics.c). A
 * kernel with more than one live accumulator pair has to be written here.
 *
 * The unroll4 and split2 schedules fail the output CRC on the DATE
 * hardware due to a hazard on the high word. See README.md.
 * The two tiled schedules share the same window and coefficient loads.
 *
 * EXACTNESS. Regrouping the sum is bit-exact, not approximate: the vector
 * generator pins sum|c| <= 2^31-1, so the int64 accumulator
 * cannot wrap and integer addition is associative. Every variant must produce
 * FIR_OUT_CRC32; each schedule below was first checked against the golden
 * output in Python before it was written here.
 *
 * ENCODINGS. P is not in -march, so each wmacc or mhacc is a `.word` whose operand
 * registers are baked into the encoding. src/rvp_words.h is generated from
 * the instruction manifest by host/gen_words.py and is the contract for the
 * register allocation below -- the loads here must target exactly the
 * registers named in each macro. README.md gives the disassembly audit.
 *
 * ABI. void fir_q31(int32_t *y, const int32_t *x, const int32_t *c,
 *                   int n, int t)   ->   a0=y a1=x a2=c a3=n a4=t
 * Long-lived state, all variants:
 *      s0 = y cursor   s1 = &x[j]   s2 = y end   s3 = &c[t-1]   s4 = 4*t
 * s0-s8 are saved and restored; everything else used is caller-saved.
 */
#include "rvp_words.h"

	.text
	.align	2
	.globl	fir_q31
	.type	fir_q31, @function
fir_q31:
	addi	sp, sp, -48
	sw	s0, 0(sp)
	sw	s1, 4(sp)
	sw	s2, 8(sp)
	sw	s3, 12(sp)
	sw	s4, 16(sp)
	sw	s5, 20(sp)
	sw	s6, 24(sp)
	sw	s7, 28(sp)
	sw	s8, 32(sp)

	sub	t0, a3, a4		/* n - t */
	blt	t0, zero, 9f		/* fewer than one output */
	addi	t0, t0, 1		/* outputs = n - t + 1 */
	slli	t0, t0, 2
	mv	s0, a0			/* y cursor */
	add	s2, a0, t0		/* y end */
	mv	s1, a1			/* &x[j] */
	slli	s4, a4, 2		/* 4 * t */
	add	s3, a2, s4
	addi	s3, s3, -4		/* &c[t-1] */

/* ------------------------------------------------------------------ */
#if defined(DKERNEL_VARIANT_UNROLL4) || defined(DKERNEL_VARIANT_SPLIT2)
/* Tap loop unrolled x4 over one (unroll4) or two (split2) accumulator
 * pairs. Eight loads are issued ten instructions ahead of the first
 * wmacc that consumes them, so no load-use interlock is inside the
 * dependent region. Requires t % 4 == 0 (asserted in fir_asm.c).
 */
8:					/* one output */
	li	a0, 0
	li	a1, 0
#ifdef DKERNEL_VARIANT_SPLIT2
	li	a2, 0
	li	a3, 0
#endif
	mv	t0, s1			/* px = &x[j]     walks up   */
	mv	t1, s3			/* pc = &c[t-1]   walks down */
	add	t2, s1, s4		/* px end */
1:
	lw	t3, 0(t0)		/* x[j+k+0] */
	lw	t4, 0(t1)		/* c[t-1-k] */
	lw	t5, 4(t0)
	lw	t6, -4(t1)
	lw	a4, 8(t0)
	lw	a5, -8(t1)
	lw	a6, 12(t0)
	lw	a7, -12(t1)
	addi	t0, t0, 16
	addi	t1, t1, -16
#ifdef DKERNEL_VARIANT_SPLIT2
	.word	DK_WMACC_P5_T3_T4	/* acc0 += x*c, tap k+0 */
	.word	DK_WMACC_P6_T5_T6	/* acc1 +=      tap k+1 */
	.word	DK_WMACC_P5_A4_A5	/* acc0 +=      tap k+2 */
	.word	DK_WMACC_P6_A6_A7	/* acc1 +=      tap k+3 */
#else
	.word	DK_WMACC_P5_T3_T4	/* one chain: all four taps */
	.word	DK_WMACC_P5_T5_T6
	.word	DK_WMACC_P5_A4_A5
	.word	DK_WMACC_P5_A6_A7
#endif
	bne	t0, t2, 1b
#ifdef DKERNEL_VARIANT_SPLIT2
	add	a0, a0, a2		/* acc0 += acc1, 64-bit */
	sltu	t3, a0, a2
	add	a1, a1, a3
	add	a1, a1, t3
#endif
	srli	a0, a0, 31		/* y[j] = (int32)(acc >> 31) */
	slli	a1, a1, 1
	or	a0, a0, a1
	sw	a0, 0(s0)
	addi	s0, s0, 4
	addi	s1, s1, 4
	bne	s0, s2, 8b
#endif

/* ------------------------------------------------------------------ */
#ifdef DKERNEL_VARIANT_SPLIT4
/* The same fifteen-instruction tap group over four accumulator pairs
 * a0:a1 .. a6:a7, so the eight temporaries move to t3-t6 / s5-s8.
 * Requires t % 4 == 0.
 */
8:
	li	a0, 0
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	li	a6, 0
	li	a7, 0
	mv	t0, s1
	mv	t1, s3
	add	t2, s1, s4
1:
	lw	t3, 0(t0)
	lw	t4, 0(t1)
	lw	t5, 4(t0)
	lw	t6, -4(t1)
	lw	s5, 8(t0)
	lw	s6, -8(t1)
	lw	s7, 12(t0)
	lw	s8, -12(t1)
	addi	t0, t0, 16
	addi	t1, t1, -16
	.word	DK_WMACC_P5_T3_T4	/* acc0, tap k+0 */
	.word	DK_WMACC_P6_T5_T6	/* acc1, tap k+1 */
	.word	DK_WMACC_P7_S5_S6	/* acc2, tap k+2 */
	.word	DK_WMACC_P8_S7_S8	/* acc3, tap k+3 */
	bne	t0, t2, 1b
	add	a0, a0, a2		/* (acc0+acc1) */
	sltu	t3, a0, a2
	add	a1, a1, a3
	add	a1, a1, t3
	add	a4, a4, a6		/* (acc2+acc3) */
	sltu	t3, a4, a6
	add	a5, a5, a7
	add	a5, a5, t3
	add	a0, a0, a4		/* + */
	sltu	t3, a0, a4
	add	a1, a1, a5
	add	a1, a1, t3
	srli	a0, a0, 31
	slli	a1, a1, 1
	or	a0, a0, a1
	sw	a0, 0(s0)
	addi	s0, s0, 4
	addi	s1, s1, 4
	bne	s0, s2, 8b
#endif

/* ------------------------------------------------------------------ */
#ifdef DKERNEL_VARIANT_TILE3
/* Library-style output tile: three consecutive outputs share every
 * coefficient load. A rotating three-element window w0/w1/w2 = a6/a7/t3
 * holds x[j+k], x[j+k+1], x[j+k+2]; the tap loop is unrolled x3 so the
 * rotation is a renaming rather than two mv's, and each reload is issued
 * three instructions before the wmacc that consumes it. Nineteen
 * instructions per three taps, i.e. 2.11 per output-tap.
 *
 * Requires (n-t+1) % 3 == 0 and, so that the window reads no further than
 * x[j+t+1] (the last element the three outputs need), t % 3 == 2. Both are
 * asserted in fir_asm.c; the remainder blocks below are written for the
 * general case anyway.
 */
	mv	s5, a2			/* c base, for the remainder guards */
	addi	t2, a2, 8		/* main loop runs while pc >= c+8 */
8:					/* three outputs */
	li	a0, 0
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	lw	a6, 0(s1)		/* w0 = x[j+0] */
	lw	a7, 4(s1)		/* w1 = x[j+1] */
	lw	t3, 8(s1)		/* w2 = x[j+2] */
	addi	t0, s1, 12		/* px = &x[j+3] */
	mv	t1, s3			/* pc = &c[t-1] */
	bltu	t1, t2, 2f		/* t < 3 */
1:
	lw	t4, 0(t1)		/* v0 = c[t-1-k] */
	lw	t5, -4(t1)		/* v1 */
	lw	t6, -8(t1)		/* v2 */
	addi	t1, t1, -12
	.word	DK_WMACC_P5_A6_T4	/* y0 += w0*v0 */
	.word	DK_WMACC_P6_A7_T4	/* y1 += w1*v0 */
	.word	DK_WMACC_P7_T3_T4	/* y2 += w2*v0 */
	lw	a6, 0(t0)		/* w0 <- x[..+3], slot now dead */
	.word	DK_WMACC_P5_A7_T5	/* y0 += w1*v1 */
	.word	DK_WMACC_P6_T3_T5
	.word	DK_WMACC_P7_A6_T5
	lw	a7, 4(t0)		/* w1 <- x[..+4] */
	.word	DK_WMACC_P5_T3_T6	/* y0 += w2*v2 */
	.word	DK_WMACC_P6_A6_T6
	.word	DK_WMACC_P7_A7_T6
	lw	t3, 8(t0)		/* w2 <- x[..+5] */
	addi	t0, t0, 12
	bgeu	t1, t2, 1b
2:					/* remainder tap A: taps left >= 1 */
	bltu	t1, s5, 3f
	lw	t4, 0(t1)
	addi	t1, t1, -4
	.word	DK_WMACC_P5_A6_T4
	.word	DK_WMACC_P6_A7_T4
	.word	DK_WMACC_P7_T3_T4
	bltu	t1, s5, 3f		/* remainder tap B */
	lw	a6, 0(t0)		/* only now is a fourth x needed */
	lw	t4, 0(t1)
	.word	DK_WMACC_P5_A7_T4
	.word	DK_WMACC_P6_T3_T4
	.word	DK_WMACC_P7_A6_T4
3:
	srli	a0, a0, 31
	slli	a1, a1, 1
	or	a0, a0, a1
	sw	a0, 0(s0)
	srli	a2, a2, 31
	slli	a3, a3, 1
	or	a2, a2, a3
	sw	a2, 4(s0)
	srli	a4, a4, 31
	slli	a5, a5, 1
	or	a4, a4, a5
	sw	a4, 8(s0)
	addi	s0, s0, 12
	addi	s1, s1, 12
	bne	s0, s2, 8b
#endif

/* ------------------------------------------------------------------ */
#ifdef DKERNEL_VARIANT_MHACC_TILE3
/* tile3's control flow, window (w0/w1/w2 = a6/a7/t3) and coefficient
 * registers (v0/v1/v2 = t4/t5/t6), with each wmacc replaced by mhacc for
 * the high word and mul/add/sltu/add for the low word and carry.
 * Accumulators y0/y1/y2 = a1:a0, a3:a2, a5:a4;
 * s6/s7/s8 carry the low products and then the carries of the three
 * outputs, so the three chains interleave. Fifteen instructions per
 * sub-tap, fifty-four per three taps (6.0 per output-tap). Same shape
 * requirements as tile3.
 */
#define MHT_MAC3(WA, WB, WC, V, HA, HB, HC) \
	mul	s6, WA, V;		\
	mul	s7, WB, V;		\
	mul	s8, WC, V;		\
	.word	HA;			\
	.word	HB;			\
	.word	HC;			\
	add	a0, a0, s6;		\
	add	a2, a2, s7;		\
	add	a4, a4, s8;		\
	sltu	s6, a0, s6;		\
	sltu	s7, a2, s7;		\
	sltu	s8, a4, s8;		\
	add	a1, a1, s6;		\
	add	a3, a3, s7;		\
	add	a5, a5, s8

	mv	s5, a2			/* c base, for the remainder guards */
	addi	t2, a2, 8		/* main loop runs while pc >= c+8 */
8:					/* three outputs */
	li	a0, 0
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	lw	a6, 0(s1)		/* w0 = x[j+0] */
	lw	a7, 4(s1)		/* w1 = x[j+1] */
	lw	t3, 8(s1)		/* w2 = x[j+2] */
	addi	t0, s1, 12		/* px = &x[j+3] */
	mv	t1, s3			/* pc = &c[t-1] */
	bltu	t1, t2, 2f		/* t < 3 */
1:
	lw	t4, 0(t1)		/* v0 = c[t-1-k] */
	lw	t5, -4(t1)		/* v1 */
	lw	t6, -8(t1)		/* v2 */
	addi	t1, t1, -12
	MHT_MAC3(a6, a7, t3, t4, DK_MHACC_A1_A6_T4, DK_MHACC_A3_A7_T4, DK_MHACC_A5_T3_T4)
	lw	a6, 0(t0)		/* w0 <- x[..+3], slot now dead */
	MHT_MAC3(a7, t3, a6, t5, DK_MHACC_A1_A7_T5, DK_MHACC_A3_T3_T5, DK_MHACC_A5_A6_T5)
	lw	a7, 4(t0)		/* w1 <- x[..+4] */
	MHT_MAC3(t3, a6, a7, t6, DK_MHACC_A1_T3_T6, DK_MHACC_A3_A6_T6, DK_MHACC_A5_A7_T6)
	lw	t3, 8(t0)		/* w2 <- x[..+5] */
	addi	t0, t0, 12
	bgeu	t1, t2, 1b
2:					/* remainder tap A: taps left >= 1 */
	bltu	t1, s5, 3f
	lw	t4, 0(t1)
	addi	t1, t1, -4
	MHT_MAC3(a6, a7, t3, t4, DK_MHACC_A1_A6_T4, DK_MHACC_A3_A7_T4, DK_MHACC_A5_T3_T4)
	bltu	t1, s5, 3f		/* remainder tap B */
	lw	a6, 0(t0)		/* only now is a fourth x needed */
	lw	t4, 0(t1)
	MHT_MAC3(a7, t3, a6, t4, DK_MHACC_A1_A7_T4, DK_MHACC_A3_T3_T4, DK_MHACC_A5_A6_T4)
3:
	srli	a0, a0, 31
	slli	a1, a1, 1
	or	a0, a0, a1
	sw	a0, 0(s0)
	srli	a2, a2, 31
	slli	a3, a3, 1
	or	a2, a2, a3
	sw	a2, 4(s0)
	srli	a4, a4, 31
	slli	a5, a5, 1
	or	a4, a4, a5
	sw	a4, 8(s0)
	addi	s0, s0, 12
	addi	s1, s1, 12
	bne	s0, s2, 8b
#endif

9:
	lw	s0, 0(sp)
	lw	s1, 4(sp)
	lw	s2, 8(sp)
	lw	s3, 12(sp)
	lw	s4, 16(sp)
	lw	s5, 20(sp)
	lw	s6, 24(sp)
	lw	s7, 28(sp)
	lw	s8, 32(sp)
	addi	sp, sp, 48
	ret
	.size	fir_q31, .-fir_q31
