# dkernel — Q31 FIR, the `.D` fair-trial kernel

A Q31 FIR with 64-bit accumulation — the designed-for case of the register-pair
(`.d` / pair-written) family. The row gives the family a measured verdict in
its intended use instead of an absence. It is a directed trial of the
pair-accumulate (`wmacc`) niche.

Semantics: CMSIS-DSP `arm_fir_q31` integers —
`y[n] = (int32)((Σ (int64)x[n-k]*(int64)c[k]) >> 31)`, valid convolution
only. The generator (`host/gen_vectors.py`) enforces `Σ|c[k]| ≤ 2^31-1`,
so the int64 accumulator cannot wrap: scalar, intrinsics and the exact
Python golden agree bit-for-bit by construction. Acceptance is the zlib
CRC-32 of the output buffer (`bench_check_crc`), region name `q31fir`.

Variants (`IMPL=`): `scalar` portable C at `-O3`; `intrinsics` one
`__riscv_macc_w00_i64` per MAC (RV32 `wmacc` into the a0:a1 pair, RV64
`macc.w00`, single dependent chain by design); no `swar` (no honest
32-bit SWAR for a 32×32→64 MAC; the Makefile rejects it).

## Pair-accumulate schedules (`VARIANT=`, RV32 P builds only)

A directed instruction-stream probe measured
a bare `wmacc` stream at 5.33 / 4.25 / 3.75 steady-state cycles per op over
one, two and four destination pairs. That is not a filter speedup: a kernel
also pays for loads, for combining the partial sums and for loop overhead.
The probe counted cycles without checking results. The archived kernel runs
failed the output CRC for `unroll4` and `split2`. Treat those schedules as
experimental. The paper uses `tile3` for the Full P result.

| `VARIANT` | Accumulator pairs | Tap loop | Source |
|---|---:|---|---|
| `k1` (default) | 1 | 6 insn/tap, header `.word` | `src/fir_intrinsics.c` |
| `unroll4` | 1 | 15 insn / 4 taps | `src/fir_asm.S` |
| `split2` | 2 | 15 insn / 4 taps | `src/fir_asm.S` |
| `split4` | 4 | 15 insn / 4 taps | `src/fir_asm.S` |
| `tile3` | 3 | 18 insn / 3 taps × 3 outputs | `src/fir_asm.S` |

Everything but `k1` is hand-written assembly.

`unroll4`, `split2` and `split4` share one tap-loop shape — eight loads,
two pointer bumps, four `wmacc`, one branch — and differ only in how many
accumulator pairs those four `wmacc` target. `unroll4` is therefore the
matched control that separates tap unrolling from dependency hiding; the
split variants additionally pay a 64-bit combine per output (4 instructions
for k=2, 12 for k=4) that `unroll4` does not, and that cost is part of their
verdict. `tile3` is the separate library-style question: three consecutive
outputs share every coefficient load, through a rotating three-element input
window with the tap loop unrolled ×3.

Regrouping the sum is bit-exact, not approximate: the generator's gain
bound means the int64 accumulator cannot wrap, so integer addition stays
associative. On the target, `bench_check_crc` tests the output against
CRC-32 `ee8441bc`.

### Encodings and audit

P is not in `-march`, so each `wmacc` is a raw `.word` with its operand
registers baked into the encoding. `src/rvp_words.h` was **generated** from the
instruction tables of the draft by `host/gen_words.py` (through the shared
`sw/common/rvp_encode.py`, which also proves every word decodes uniquely to
`wmacc`) and is committed. It is the contract for the register allocation in
`src/fir_asm.S`. Never type an encoding by hand.


## Running

Build with `TARGET=paper27 XLEN=32 IMPL=intrinsics VARIANT=<schedule>` (or
`IMPL=scalar`) and run the ELF on the simulated core as the top-level
README describes. The scalar ELF runs on Baseline, Full P and No pairs. The
P schedules need Full P. The paper's register-pair row is `tile3`.
