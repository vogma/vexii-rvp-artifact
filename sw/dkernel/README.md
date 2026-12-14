# Q31 FIR with 64-bit accumulation

The three builds in Fig. 2 use the same samples and coefficients. Each
performs 16 passes over 225 outputs with 32 taps per output, for 115,200
multiply-accumulates. All three produce CRC-32 `ee8441bc`.

| Core | FIR build | Cycles | Cycles per tap | Speedup over scalar |
|---|---|---:|---:|---:|
| Baseline | `IMPL=scalar` | 1,556,440 | 13.51 | 1.00× |
| No pairs | `VARIANT=mhacc_tile3` | 739,623 | 6.42 | 2.10× |
| Full P | `VARIANT=tile3` | 575,156 | 4.99 | 2.71× |

Use the [build](../../README.md#building-the-benchmarks) and
[simulation](../../README.md#running-verilator-simulations) commands at the
repository root. These are the SHA-256 hashes of the xPack GCC 15.2.0
simulator ELFs.

```text
74847cf04a574d6c7c2dbad6ce5d7af7d9d62acd0ef1378815b1bc936cb8a626  scalar
33b33ae9086bc3f21a00322ecd374f0eaf2668ef1c7241fca119f3c1d0534e1f  mhacc_tile3
40553002e26eb28caa5ae9fdba263145d124d727324dafebe7b90d35ca0122ee  tile3
```

Both tiled schedules share the same rotating input window and coefficient
loads. `tile3` uses `wmacc` for each product. In `mhacc_tile3`, `mhacc` adds
the high word of the signed product to a single register. Scalar `mul`,
`add`, `sltu` and `add` handle the low word and its carry. The loops take
18 and 54 instructions respectively for nine output taps.

## Arithmetic and schedules

We follow the integer arithmetic of CMSIS-DSP `arm_fir_q31` and compute
only the valid convolution outputs.

```text
y[n] = (int32)((Σ (int64)x[n-k]*(int64)c[k]) >> 31)
```

The vector generator (`host/gen_vectors.py`) enforces `Σ|c[k]| ≤ 2^31-1`.
This keeps the 64-bit accumulator in range even when partial sums are
regrouped. The harness checks the output buffer against a Python reference
using CRC-32.

The scalar build uses portable C at `-O3`. Select a P schedule with
`IMPL=intrinsics VARIANT=<schedule>`. On RV32, only `mhacc_tile3` runs on
both No pairs and Full P. The remaining P schedules require Full P.

**Known limitation of the DATE hardware.** Two `wmacc` instructions
targeting the same pair with zero or one intervening instruction can read
a stale high word. This explains the CRC failures of `unroll4` and
`split2`. The paper uses `tile3`, which spaces those updates farther
apart. The pair-free kernel has no such dependency.

| `VARIANT` | Accumulator pairs | Tap loop | Source |
|---|---:|---|---|
| `k1` (default) | 1 | 6 insn/tap, header `.word` | `src/fir_intrinsics.c` |
| `unroll4` | 1 | 15 insn / 4 taps | `src/fir_asm.S` |
| `split2` | 2 | 15 insn / 4 taps | `src/fir_asm.S` |
| `split4` | 4 | 15 insn / 4 taps | `src/fir_asm.S` |
| `tile3` | 3 | 18 insn / 3 taps × 3 outputs | `src/fir_asm.S` |
| `mhacc_tile3` | 0 | 54 insn / 3 taps × 3 outputs | `src/fir_asm.S` |

`k1` uses the C intrinsic for a single dependent chain. The other
schedules use hand-written assembly. The `unroll4`, `split2` and `split4`
loops share eight loads, two pointer updates, four `wmacc` instructions
and a branch. They distribute the four products across one, two or four
accumulator pairs. The split schedules also combine partial sums after
the loop.

## Optional checks

The build uses the checked-in `src/rvp_words.h`. To regenerate it and
audit the two tiled ELFs after building them, install PyYAML and run
the following from the repository root.

```sh
(
  set -e
  python3 sw/dkernel/host/gen_words.py
  for variant in mhacc_tile3 tile3; do
    ELF=$(make -s -C sw/dkernel TARGET=paper27 XLEN=32 IMPL=intrinsics VARIANT="$variant" CONSOLE=sim print-elf)
    sha256sum "$ELF"
    python3 sw/dkernel/audit_elf.py --variant "$variant" --elf "$ELF"
  done
)
```

The encoder uses the `wmacc` and `mhacc` entries of the draft 0.21
manifest. It checks each word against all 446 RV32 instruction patterns.
The audit checks the P instructions in the ELF, verifies the destination
order and counts instructions in the inner loop.
