# Draft RISC-V P Extension in VexiiRiscv

Hardware implementation and bare-metal benchmark suite for our DATE 2027 paper:

> Marco Vogel and Lena Oden (University of Hagen), "Evaluating the Draft RISC-V
> Packed-SIMD Extension for Embedded DSP: Hardware Cost and Application
> Performance," *Design, Automation and Test in Europe Conference (DATE)*,
> 2027, to appear.

```bibtex
@inproceedings{vogel2027packed,
  author    = {Vogel, Marco and Oden, Lena},
  title     = {Evaluating the Draft {RISC-V} Packed-{SIMD} Extension for
               Embedded {DSP}: Hardware Cost and Application Performance},
  booktitle = {2027 Design, Automation and Test in Europe Conference (DATE)},
  year      = {2027},
  note      = {To appear}
}
```

## Repository layout

| Path | Contents |
|---|---|
| `VexiiRiscv/` | Snapshot of our VexiiRiscv fork implementing all RV32 and RV64 instructions from draft 0.21 of the RISC-V P extension |
| `sw/include/riscv_packed_simd.h` | C intrinsics header generated from the draft specification (`P-ext-intrinsics.adoc`). |
| `sw/common/` | Shared bare-metal benchmark harness: cycle/instruction timers and report formatting (`bench.h`), console I/O, linker script, and common Make rules (`app.mk`). |
| `sw/kws/` | Keyword spotting benchmark: Q15 MFCC front end followed by int8 DS-CNN inference over four utterances. |
| `sw/audio/` | Audio processing pipeline: 1 s of 48 kHz Q15 audio through a biquad equalizer, a polyphase FIR resampler (to 32 kHz), and a soft limiter. |
| `sw/jpeg/` | Baseline JPEG encoder on a QVGA RGB565 image: color conversion, 8x8 DCT, quantization, and scalar Huffman coding. |
| `sw/dkernel/` | Directed Q31 FIR kernel with 64-bit accumulation, included to isolate the benefit of RV32 register-pair instructions. |

This snapshot preserves the fork revision measured for DATE. The
[maintained fork](https://github.com/vogma/VexiiRiscv/tree/rvp) has since
changed. Cycle counts can differ across revisions.

**Known limitation.** On this snapshot, closely spaced multiply-accumulates
to the same register pair can read a stale high word. This affects the
experimental `unroll4` and `split2` FIR schedules. All three FIR builds
reported in the paper pass the output check. See the
[FIR results](sw/dkernel/README.md) for details.

Each benchmark directory under `sw/` has a README covering the pipeline
stages, input provenance, and build variants. Source comments occasionally
mention development tools from our larger project. We include the draft
0.21 RV32 decode table and the two FIR manifest entries under
`pgen/generated/` for the optional encoding and ELF checks. The benchmark
builds use the generated header directly.

## Hardware implementation

The RTL targets draft 0.21 of the P specification
([`riscv/riscv-p-spec`](https://github.com/riscv/riscv-p-spec) at commit
`d9d8df2f`, 2026-09-04) and decodes all 446 RV32 and 312 RV64 mnemonics from
that revision. It is based on
[VexiiRiscv](https://github.com/SpinalHDL/VexiiRiscv) (MIT, upstream `dev`
through commit `cd2d042`).

All P-extension execute units and decode tables (~6,200 lines of SpinalHDL)
are located in `VexiiRiscv/src/main/scala/vexiiriscv/execute/rvp/`:

| File | Purpose |
|---|---|
| `RvpPluginSuite.scala` | Registers the P plugins on the execute lane. Passing `pairs = false` builds the RV32 *No pairs* variant, dropping all pair-operand and pair-result instructions along with `RvpNarrowPlugin` and `RvpPairWritePlugin`. |
| `RvpPackedAluPlugin.scala` | Packed add/sub, comparisons, min/max, averaging, absolute difference, and saturating add built around a single shared segmented adder. |
| `RvpPackedShiftPlugin.scala` | Standard packed shifts. |
| `RvpSaturatingShiftPlugin.scala` | Saturating and rounding shifts (separate datapath). |
| `RvpMulPlugin.scala` | Packed multiply, multiply-accumulate, fixed-point (Q-format), and widening multiplies. |
| `RvpNarrowPlugin.scala` | Narrowing instructions (reading a register pair into a single register on RV32; also handles RV64 narrowing). |
| `RvpMiscPlugin.scala` | Load-immediate, funnel shifts, pack/unpack/permute, and remaining miscellaneous ops. Also covers RV32 Zbb `zext.h` (via `pack`) when P is enabled. |
| `RvpPairWritePlugin.scala` | RV32 pair writeback over the single integer register-file write port: stalls the lane for one cycle to write the odd half first and the even half on the next cycle, with an odd-half interlock in dispatch (see the limitation above). |
| `RvpDoubleWidePass.scala` | Two-pass sequencer that steps a single-width datapath across both words of a double-wide operation (the compute stall analyzed in the paper). |
| `RvpVxsatPlugin.scala` | Implements the sticky `vxsat` saturation CSR. |
| `RvpInventoryPlugin.scala` | Optional elaboration-time dump of decoded P instructions when `RVP_INVENTORY_DUMP` is set; adds no hardware. |
| `kinds/`, `ops/` | Operand shapes, element widths, readout modes, and per-family instruction tables. |

Outside `execute/rvp/`, the rvp integration touches a few core files.
`Param.scala` adds the `--with-rvp` and `--rvp-no-pairs` flags, installs the
plugin suite, and appends `Xrvp` or `XrvpNopair` to the ISA string. The decoder
and integer register file gain an `RDS` read port for destination-reading
instructions, plus a third source port (`RS3`) for pair operands under *Full P*
on RV32 (*No pairs* keeps `RDS` only). `schedule/DispatchPlugin.scala` tracks
register-pair hazards, and `execute/Bitmanip.scala` defers RV32 `zext.h` to P's
`pack` instruction when P is active. Without `--with-rvp` (*Baseline*), none of
the P plugins are elaborated.

## Prerequisites and external dependencies

Running the RTL simulations requires a JDK, `sbt`, Verilator, and a C++ build
toolchain (see the upstream
[VexiiRiscv setup guide](https://spinalhdl.github.io/VexiiRiscv-RTD/master/VexiiRiscv/HowToUse/index.html)).
The measurements in the paper used Java 23, sbt 1.10.0, and Verilator 5.032.

This archive does not bundle Git submodules. Clone the external
dependencies into `VexiiRiscv/ext/` at their pinned commits from the repository
root:

```sh
(
  set -e
  cd VexiiRiscv/ext
  git clone https://github.com/SpinalHDL/SpinalHDL.git
  git -C SpinalHDL checkout 3ade132e2dd90bff412885e2c2054bd98b9e4d68
  git clone https://github.com/SpinalHDL/NaxSoftware.git
  git -C NaxSoftware checkout b801c3ee0c2ef32f982a95fc7f7a063f47689971
  git clone https://github.com/SpinalHDL/rvls.git
  git -C rvls checkout bcff90eb7877df4ba5f5be5e2fbc00ce7018de4e
  git clone https://github.com/SpinalHDL/riscv-isa-sim.git
  git -C riscv-isa-sim checkout 6bd1623d89e1859e32b6547cca4d94045e3a64bc
)
```

`sbt` compiles SpinalHDL from source on the first run and pulls Scala testbench
bindings from `rvls`, while the bare-metal benchmarks use
`baremetal/common/start.S` from `NaxSoftware`. Because the simulation commands
below disable lock-step verification (`--no-rvls-check`), you do not need to
build the native `rvls` library or Spike.

## Building the benchmarks

Compiling the benchmark ELFs requires
[xPack GNU RISC-V Embedded GCC 15.2.0](https://github.com/xpack-dev-tools/riscv-none-elf-gcc-xpack)
(`riscv-none-elf-gcc` on `PATH`), GNU Make, Python 3, and the `NaxSoftware`
checkout above.

To build the RV32 scalar and P-intrinsics binaries for the three full
applications from the repository root:

```sh
(
  set -e
  for app in audio jpeg kws; do
    make -C "sw/$app" TARGET=paper27 XLEN=32 IMPL=scalar CONSOLE=sim
    make -C "sw/$app" TARGET=paper27 XLEN=32 IMPL=intrinsics CONSOLE=sim
  done
)
```

`TARGET=paper27` builds at `-O3` for `rv32imac_zba_zbb_zbs_zicsr` / `ilp32` (or
`rv64imac_zba_zbb_zbs_zicsr` / `lp64` with `XLEN=64`), placing build artifacts
in `sw/<program>/build/`. Because mainline GCC 15.2.0 does not yet support
draft P, `-march` specifies only the scalar base ISA while
`riscv_packed_simd.h` emits P encodings directly via `.insn` and `.word`. Both
`IMPL=scalar` and `IMPL=intrinsics` compile from the same C sources, selected
via `BENCH_IMPL_SCALAR` or `BENCH_IMPL_INTRINSICS`. Scalar binaries run on all
three core configurations (*Baseline*, *Full P*, and *No pairs*), and the
intrinsics variants of `audio`, `jpeg`, and `kws` run on both *Full P* and *No
pairs*.

The Q31 FIR in Fig. 2 uses scalar C on *Baseline*, `mhacc_tile3` on
*No pairs* and `tile3` on *Full P*. Both assembly versions compute three
outputs per iteration and preserve the full 64-bit sum. The pair-free
`mhacc_tile3` also runs on *Full P*.

```sh
(
  set -e
  make -C sw/dkernel TARGET=paper27 XLEN=32 IMPL=scalar CONSOLE=sim
  for variant in mhacc_tile3 tile3; do
    make -C sw/dkernel TARGET=paper27 XLEN=32 IMPL=intrinsics VARIANT="$variant" CONSOLE=sim
  done
)
```

Built with xPack GCC 15.2.0, the RV32 simulator ELFs from the commands above
are byte-for-byte identical to the archived binaries measured for the paper. For
any target, invoking `make ... print-elf` with the same variables prints the
absolute path to the ELF.

## Running Verilator simulations

The host core evaluated in the paper is a single-issue RV32IMAFC VexiiRiscv
with Zba/Zbb/Zbs, M/U modes (8 PMP entries), a radix-4 divider, full result
bypass, 8 KiB 2-way set-associative L1 instruction and data caches, and
BTB + gshare + RAS branch prediction:

```sh
HOST="--with-mul --with-div --with-rva --with-rvf --with-rvc --with-rvZba --with-rvZbb --with-rvZbs --with-user --pmp-size 8 --div-radix 4 --allow-bypass-from 0 --with-btb --with-gshare --with-ras --with-fetch-l1 --fetch-l1-sets 64 --fetch-l1-ways 2 --with-lsu-l1 --lsu-l1-sets 64 --lsu-l1-ways 2 --with-lsu-bypass --performance-counters 0"
```

All evaluated core configurations share `$HOST` and differ only in the P flags:

| Configuration | Flags |
|---|---|
| *Baseline* | `$HOST` |
| *Full P* | `$HOST --with-rvp` |
| *No pairs* | `$HOST --with-rvp --rvp-no-pairs` |
| RV64 (*Baseline* / *Full P*) | Append `--xlen 64` (register pairs are RV32-only, so there is no RV64 *No pairs* variant) |

With `HOST` defined in your shell, run an ELF on the Verilator testbench from
the repository root (shown here for `dkernel` `tile3` on *Full P*):

```sh
ELF=$(make -s -C sw/dkernel TARGET=paper27 XLEN=32 IMPL=intrinsics VARIANT=tile3 CONSOLE=sim print-elf)
(cd VexiiRiscv && sbt "Test/runMain vexiiriscv.tester.TestBench $HOST --with-rvp --load-elf $ELF --no-rvls-check --start-symbol _start --fail-after 8000000000")
```

Run the matched pair-free kernel on *No pairs* with the same host settings.

```sh
ELF=$(make -s -C sw/dkernel TARGET=paper27 XLEN=32 IMPL=intrinsics VARIANT=mhacc_tile3 CONSOLE=sim print-elf)
(cd VexiiRiscv && sbt "Test/runMain vexiiriscv.tester.TestBench $HOST --with-rvp --rvp-no-pairs --load-elf $ELF --no-rvls-check --start-symbol _start --fail-after 8000000000")
```

For *Baseline*, select the scalar ELF and omit both P flags.

```sh
ELF=$(make -s -C sw/dkernel TARGET=paper27 XLEN=32 IMPL=scalar CONSOLE=sim print-elf)
(cd VexiiRiscv && sbt "Test/runMain vexiiriscv.tester.TestBench $HOST --load-elf $ELF --no-rvls-check --start-symbol _start --fail-after 8000000000")
```

The first invocation compiles SpinalHDL, elaborates the RTL, and builds the
Verilator simulator. Changing any core configuration flag will trigger a fresh
elaboration and Verilator build. A few notes on the simulation setup:

- `--start-symbol _start` is needed because the linker script reserves 2 KiB
  at the base of RAM for a boot stub.
- `--fail-after` is given in simulation time units (10 units per clock cycle).
- Backing main memory responds with zero latency, matching the paper.
- Running a binary containing P encodings on *Baseline* (or pair instructions
  on *No pairs*) traps with an illegal-instruction exception.

Each program prints per-stage cycle and retired-instruction counts, verifies
output CRCs against reference values, and ends with `BENCH: DONE` (or
`BENCH: FAIL` on mismatch), after which the simulator terminates at `pass` or
`fail`:

```text
BENCH <stage> cycles=<n> instret=<n> iters=<n>
CHECK <stage> ok crc=<hex>
BENCH: DONE
```

Cycle counts are `mcycle` differences taken around each compute stage and
exclude initialization, CRC checks, and console output. Speedups divide the
scalar cycle count on *Baseline* by the cycle count of the P variant. For
reference, the total RV32 cycle counts summed across all measured stages in the
paper are:

| Benchmark | Scalar (*Baseline*) | P variant (*Full P*) | Speedup |
|---|---:|---:|---:|
| `audio` | 16,045,215 | 7,942,625 | 2.02x |
| `jpeg` | 14,356,631 | 10,257,264 | 1.40x |
| `kws` | 234,952,825 | 100,600,972 | 2.34x |
| `dkernel` (`tile3`) | 1,556,440 | 575,156 | 2.71x |

On *No pairs*, `mhacc_tile3` takes 739,623 cycles (2.10× over scalar).
Comparing the two tiled schedules gives 739,623 / 575,156 = **1.29×**
for register pairs. The [FIR README](sw/dkernel/README.md) lists the
ELF hashes and instructions for checking the loop bodies.

## Generating RTL for FPGA synthesis

To generate Verilog for the `MicroSoc` system evaluated on FPGA (core, 64 KiB
on-chip RAM, CLINT, PLIC, and UART), run `MicroSocGen` from the repository root
with `HOST` set as above:

```sh
(cd VexiiRiscv && sbt "runMain vexiiriscv.soc.micro.MicroSocGen $HOST --with-rvp --jtag-tap false --system-frequency 100000000 --ram-bytes 65536")
```

Omit `--with-rvp` for *Baseline*, or append `--rvp-no-pairs` for *No pairs*.

For the paper, the three configurations were synthesized and routed in Vivado
2025.2 targeting an Arty A7-100T (`xc7a100tcsg324-1`) with a 10 ns system clock
constraint and the `Performance_ExplorePostRoutePhysOpt` strategy to obtain
routed LUT, flip-flop, DSP, and BRAM counts as well as worst setup slack. Only
RTL generation is included here; to run synthesis yourself, import the
generated Verilog into a Vivado project with your own board pin and clock
constraints.

## License and third-party data

Original software and documentation in this repository are licensed under the
[MIT License](LICENSE), while `VexiiRiscv/` retains its upstream
[MIT license](VexiiRiscv/LICENSE).

Benchmark inputs are compiled into the programs as C arrays under each
benchmark's `data/` directory rather than shipping raw audio, image, or model
files. Each `data/README.md` records the upstream source, hashes, and
extraction steps (with conversion scripts in `host/`), and those inputs carry
their own licenses:

- [Keyword spotting (`sw/kws/data/`)](sw/kws/data/README.md): MLPerf Tiny
  DS-CNN keyword-spotting model (Apache-2.0) and four clips from Google Speech
  Commands v0.02 (CC BY 4.0).
- [Audio pipeline (`sw/audio/data/`)](sw/audio/data/README.md): One-second mono
  excerpt of *pona o tawa kulupu* by Jan Ke Tami (CC BY 4.0).
- [JPEG encoder (`sw/jpeg/data/`)](sw/jpeg/data/README.md): 1911 photograph by
  Sergei Prokudin-Gorsky (public domain).
