# KWS — int8 keyword spotting (BENCH app 1)

Pipeline: 1 s raw audio → Q15 MFCC
(FFT + mel + DCT) → DS-CNN-S int8 inference → label. Headline metric:
**inferences/s**. This app showcases the `pm4adda` dot-product-accumulate
family, `pmax` ReLU and clip requantize; the MFCC front end exercises the
Q15 family and is where the radix-2 FFT kernel row comes from.

**Status: scalar pipeline complete (steps 1–3).** Data prep, the Q15 MFCC
front end and the int8 DS-CNN stack are implemented and bit-exact between
host and target builds; all four baked utterances classify correctly and
CRC-check against the host goldens. Next: step 4 (SWAR/intrinsics
variants).

## Layout

```
kws/
  Makefile          APP/SRCS + include ../common/app.mk (shared build fragment)
  src/
    kws.h           stage interfaces (constants come from data/kws_model.h)
    main.c          per-utterance mfcc/dscnn regions + CRC acceptance
    mfcc.c          Q15/int32 MFCC front end (numeric contract in header)
    dscnn.c         DS-CNN-S int8 inference, TFLite reference semantics
  data/             GENERATED tables: model header, weights, MFCC tables,
                    utterances, goldens (provenance: data/README.md)
  host/             export_data.py (tflite/tarball -> data/), tflite_reader.py
                    (minimal flatbuffer parser, no TF dependency),
                    main_host.c (host build of the same stage sources:
                    goldens, float-ref diagnostic, full test-set accuracy),
                    make_testset_bin.py (tarball -> cache/testset.bin)
```

Shared infrastructure lives in `sw/common/`: `bench.h`/`bench.c`
(mcycle/minstret regions, BENCH/CHECK report format — the format contract is
documented in `bench.h`), `console.c` (sim/UART putchar), `app256k.ld`
(the 256 KiB link-time budget), `app.mk` (toolchain + rules).

## Build and run

```sh
make                              # rv32, IMPL=scalar, sim console
make IMPL=intrinsics              # RVP variant
make XLEN=64 IMPL=intrinsics CONSOLE=uart
scripts/run-bench-sim.sh kws              # build + run in Verilator (scalar)
# running the ELF on the simulated core: see the top-level README.md
```

Verilator cycles are bit-identical to silicon (cacheless core, on-chip RAM),
so everything is developed and measured against the sim;
board runs confirm.

### Variant policy

- `IMPL=scalar` — portable C, `-O3`. **Must contain zero draft-P
  instructions** (it runs on the baseline bitstream, where P opcodes trap).
  Only `#ifdef BENCH_IMPL_INTRINSICS` code may touch `riscv_packed_simd.h`.
- `IMPL=swar` — scalar plus well-known 32/64-bit in-register tricks where
  honest ones exist for a stage; the faster of scalar/swar is the reported
  baseline. Falls back to the scalar code path until a trick is added.
- `IMPL=intrinsics` — RVP via `sw/include/riscv_packed_simd.h`.

All variants must be **bit-exact** (identical Q15 rounding/saturation
semantics): every stage output is CRC-checked against the host golden, and
the scalar binary must be cycle-identical on baseline and RVP bitstreams
(parity control).
