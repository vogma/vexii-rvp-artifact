# Draft RISC-V P in VexiiRiscv: implementation and evaluation software

Marco Vogel and Lena Oden (University of Hagen),
“Evaluating the Draft RISC-V Packed-SIMD Extension for Embedded DSP: Hardware
Cost and Application Performance,” DATE 2027, to appear.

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

| directory | what it is |
|---|---|
| `VexiiRiscv/` | Our fork of the VexiiRiscv core with every RV32 and RV64 instruction of draft 0.21 of the P extension. Snapshot of the implementation measured for the paper. The original import edited a few source comments. |
| `sw/include/riscv_packed_simd.h` | The C intrinsics header, generated from the intrinsic definitions of the draft (`P-ext-intrinsics.adoc`). |
| `sw/common/` | Shared bare-metal harness: measured regions and report format (`bench.h`), console, linker script, and `app.mk`. |
| `sw/kws/` | Application 1, keyword spotting: Q15 MFCC front end and int8 DS-CNN inference over four utterances. |
| `sw/audio/` | Application 2, audio processing: one second of 48 kHz Q15 audio through a biquad equalizer, a polyphase FIR resampler to 32 kHz and a soft limiter. |
| `sw/jpeg/` | Application 3, baseline JPEG encoding of a QVGA RGB565 image: color conversion, 8x8 DCT, quantization, scalar Huffman coding. |
| `sw/dkernel/` | The directed Q31 FIR kernel with 64-bit accumulation that measures what the register-pair instructions deliver. |

The [maintained fork](https://github.com/vogma/VexiiRiscv/tree/rvp) is a later
revision. Its cycle counts can differ from the paper.

Each program directory has its own README with the stage structure, the data
provenance and the variant policy. Comments in the sources occasionally refer
to generators and test trees of our development repository (`pgen/`,
`ptest/`, `scripts/`). Those are not part of this artifact. Nothing here
depends on them.

## The P implementation

Specification: draft 0.21 as of commit `d9d8df2f` of
<https://github.com/riscv/riscv-p-spec> (2026-09-04). The fork decodes all 446
RV32 and all 312 RV64 mnemonics of that revision. The core is VexiiRiscv
(<https://github.com/SpinalHDL/VexiiRiscv>, MIT), with upstream `dev` merged
up to `cd2d042`.

The P-specific plugins and instruction tables live in `VexiiRiscv/src/main/scala/vexiiriscv/execute/rvp/`
(about 6200 lines of SpinalHDL):

| file | role |
|---|---|
| `RvpPluginSuite.scala` | Installs the plugins below into the execute lane. Setting `pairs` to `false` selects No pairs on RV32. It omits instructions that read or write a register pair and leaves out `RvpNarrowPlugin` and `RvpPairWritePlugin`. |
| `RvpPackedAluPlugin.scala` | Packed add/subtract, compare, min/max, average, absolute difference and saturating add on one shared segmented adder. Also owns Zbb `zext.h` when P is on. |
| `RvpPackedShiftPlugin.scala` | Packed shifts. |
| `RvpSaturatingShiftPlugin.scala` | Saturating and rounding shifts, a separate datapath. |
| `RvpMulPlugin.scala` | Packed multiply, multiply-accumulate, Q-format and widening multiplies. |
| `RvpNarrowPlugin.scala` | Narrowing instructions. On RV32 they read a register pair and produce a single-register result. The plugin also implements RV64 narrowing. |
| `RvpMiscPlugin.scala` | Load-immediate, funnel shifts, pack/unpack/permute and the remaining miscellany. |
| `RvpPairWritePlugin.scala` | Stalls the lane for one cycle to write the odd half through the single integer register-file write port. The even half uses the same port in the next cycle. Dispatch holds readers of the odd half until it is available in the register file. RV32 only. |
| `RvpDoubleWidePass.scala` | Two-pass sequencer that runs one datapath over both words of a double-wide instruction, the compute stall of the implementation section. |
| `RvpVxsatPlugin.scala` | The sticky `vxsat` CSR. |
| `RvpInventoryPlugin.scala` | Dumps the decoded inventory at elaboration when `RVP_INVENTORY_DUMP` is set. It adds no hardware. |
| `kinds/`, `ops/` | Operand shapes, element widths, readout modes and the per-family instruction tables. |

Hooks in shared files: `Param.scala` adds `--with-rvp` and `--rvp-no-pairs`,
installs the suite, and appends `Xrvp` or `XrvpNopair` to the ISA string.
The decoder and register-file hooks add the RDS read port for destination
operands. Full P on RV32 also adds RS3 for pair operands. No pairs keeps RDS.
`schedule/DispatchPlugin.scala` tracks pair hazards, and `execute/Bitmanip.scala`
selects the `zext.h` implementation. Baseline elaborates without the P suite.

## Setting up dependencies

Install a JDK, sbt, Verilator and a C++ build toolchain for simulation. See
the [VexiiRiscv tool setup](https://spinalhdl.github.io/VexiiRiscv-RTD/master/VexiiRiscv/HowToUse/index.html).
The application measurements used Java 23, sbt 1.10.0 and Verilator 5.032.

VexiiRiscv builds SpinalHDL from source and links its bare-metal programs
with a startup file from NaxSoftware. The snapshot contains no submodule
checkouts. From the repository root, clone the dependencies at the pinned
commits.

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

SpinalHDL is compiled by sbt on first use. NaxSoftware provides the
`baremetal/common/start.S` for the program builds. rvls provides Scala
sources for the testbench. The commands below disable lock-step checking,
so no native rvls or Spike build is needed.

## Building the programs

Install xPack GNU RISC-V Embedded GCC 15.2.0 and put its `bin/` directory
on `PATH`. The build also needs GNU Make, Python 3 and the pinned NaxSoftware
checkout above. From the repository root, build the RV32 application ELFs.

```sh
(
  set -e
  for app in audio jpeg kws; do
    make -C "sw/$app" TARGET=paper27 XLEN=32 IMPL=scalar CONSOLE=sim
    make -C "sw/$app" TARGET=paper27 XLEN=32 IMPL=intrinsics CONSOLE=sim
  done
)
```

`TARGET=paper27` selects the paper's ISA and ABI, `rv32imac_zba_zbb_zbs_zicsr`
with `ilp32` at `-O3` (`rv64imac_zba_zbb_zbs_zicsr` with `lp64` for
`XLEN=64`). `IMPL=scalar` and `IMPL=intrinsics` are built from the same
sources. The preprocessor define `BENCH_IMPL_SCALAR` or
`BENCH_IMPL_INTRINSICS` selects the implementation. A scalar build runs on
all three configurations. The intrinsics variants of audio, JPEG and KWS run
on Full P and No pairs. The RV32 FIR P schedules need Full P. GCC 15.2.0
uses the scalar ISA in `-march`. The P intrinsics emit `.insn` and `.word`
encodings. Build products land in `sw/<program>/build/`.

The FIR kernel has a scalar build and five P schedules. `k1` is the default
P schedule and uses the header intrinsic with one accumulator pair. The
assembly schedules in `src/fir_asm.S` are `unroll4`, `split2`, `split4` and
`tile3`. See the [kernel README](sw/dkernel/README.md) for the status of each
schedule. The paper’s Full P result uses `tile3`, which computes three
outputs at a time in three register pairs.

```sh
(
  set -e
  make -C sw/dkernel TARGET=paper27 XLEN=32 IMPL=scalar CONSOLE=sim
  for variant in k1 unroll4 split2 split4 tile3; do
    make -C sw/dkernel TARGET=paper27 XLEN=32 IMPL=intrinsics VARIANT="$variant" CONSOLE=sim
  done
)
```

The RV32 simulator ELFs built with the commands above are byte-identical to
the archived measurement binaries for those variants. For any build, pass
the same make variables to `print-elf` to get its absolute path.

## Running a program on the simulated core

The paper's host core is a single-issue VexiiRiscv with RV32IMAFC, Zba, Zbb,
Zbs, M and U modes with 8 PMP entries, a radix-4 divider, full result bypass,
8 KiB two-way instruction and data caches, and BTB, gshare and RAS
prediction. Its argument string is:

```sh
HOST="--with-mul --with-div --with-rva --with-rvf --with-rvc --with-rvZba --with-rvZbb --with-rvZbs --with-user --pmp-size 8 --div-radix 4 --allow-bypass-from 0 --with-btb --with-gshare --with-ras --with-fetch-l1 --fetch-l1-sets 64 --fetch-l1-ways 2 --with-lsu-l1 --lsu-l1-sets 64 --lsu-l1-ways 2 --with-lsu-bypass --performance-counters 0"
```

The three configurations of the paper differ only in the P flags:

| configuration | flags |
|---|---|
| Baseline | `$HOST` |
| Full P | `$HOST --with-rvp` |
| No pairs | `$HOST --with-rvp --rvp-no-pairs` |
| RV64 (Baseline / Full P) | add `--xlen 64`. There is no RV64 No pairs because register pairs are RV32-only |

Run `tile3` on Full P from the repository root, with `HOST` set as above.
The first run compiles SpinalHDL and the core. Changing the core flags
requires a new model.

```sh
ELF=$(make -s -C sw/dkernel TARGET=paper27 XLEN=32 IMPL=intrinsics VARIANT=tile3 CONSOLE=sim print-elf)
(cd VexiiRiscv && sbt "Test/runMain vexiiriscv.tester.TestBench $HOST --with-rvp --load-elf $ELF --no-rvls-check --start-symbol _start --fail-after 8000000000")
```

`--start-symbol _start` is required because the programs link above a 2 KiB
boot-stub reserve. `--fail-after` counts simulation time units, ten per
cycle. Intrinsics ELFs need a P configuration. P encodings trap on Baseline.
Main memory answers without delay, as stated in the paper.

The program prints one line per measured stage and a sentinel:

```
BENCH <stage> cycles=<n> instret=<n> iters=<n>
CHECK <stage> ok crc=<hex>
BENCH: DONE
```

The program prints `BENCH: DONE` when all checks pass and `BENCH: FAIL`
when a check fails. The simulator exits when the program reaches `pass` or
`fail`. The cycle counts are the `mcycle` difference over each stage and
exclude initialization, output checks and reporting. Speedup is the scalar
cycle count on Baseline divided by the cycle count of the variant. The RV32
totals over all stages the paper is built on:

| program | scalar on Baseline | P variant on Full P | speedup |
|---|---:|---:|---:|
| audio | 16 045 215 | 7 942 625 | 2.02x |
| jpeg | 14 356 631 | 10 257 264 | 1.40x |
| kws | 234 952 825 | 100 600 972 | 2.34x |
| dkernel `tile3` | 1 556 440 | 575 156 | 2.71x |


## Generating RTL for the FPGA evaluation

Generate the MicroSoc system (core, 64 KiB on-chip RAM, CLINT, PLIC, UART)
for one configuration from the repository root, with `HOST` set as above.

```sh
(cd VexiiRiscv && sbt "runMain vexiiriscv.soc.micro.MicroSocGen $HOST --with-rvp --jtag-tap false --system-frequency 100000000 --ram-bytes 65536")
```

Omit `--with-rvp` for Baseline and add `--rvp-no-pairs` for No pairs. The
paper implemented the three designs with Vivado 2025.2 for the Arty A7-100T
(`xc7a100tcsg324-1`) with a 10 ns clock constraint on the system clock, the
`Performance_ExplorePostRoutePhysOpt` strategy, and reports LUT, flip-flop,
DSP and block-RAM counts and the worst setup slack of the routed design.
Apply the board pin and clock constraints in your Vivado project. The command
above generates the RTL. The paper’s Vivado project and constraint files
are separate from this artifact.

## License

The repository’s original software and documentation are available under the
[MIT License](LICENSE). `VexiiRiscv/` keeps its [own MIT license](VexiiRiscv/LICENSE).
The third-party inputs below carry their own terms.

## Third-party inputs of the programs

The programs bake their inputs into `data/` as C arrays. The source files are
not included. Each `data/README.md` records where they come from, their
hashes and the exact extraction, and `host/` holds the generators.

- [KWS inputs](sw/kws/data/README.md). MLPerf Tiny DS-CNN keyword-spotting
  model (Apache-2.0) and four Google Speech Commands v0.02 clips (CC BY 4.0).
- [Audio input](sw/audio/data/README.md). A one-second mono excerpt of
  *pona o tawa kulupu* by Jan Ke Tami (CC BY 4.0).
- [JPEG input](sw/jpeg/data/README.md). A 1911 photograph by Sergei
  Prokudin-Gorsky (public domain).
