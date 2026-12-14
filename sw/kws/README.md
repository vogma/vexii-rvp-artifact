# KWS — int8 keyword spotting (BENCH app 1)

The program computes Q15 MFCC features from one second of audio and classifies
four utterances with the int8 DS-CNN-S model. The packed inference path uses
`pm4adda.b` for convolution. In the MFCC front end, the intrinsics build uses
packed instructions for windowing. The FFT, mel sums and DCT stay scalar.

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

### Variant policy

`IMPL=scalar` uses portable C at `-O3` and runs on Baseline, Full P and No
pairs. `IMPL=intrinsics` uses `sw/include/riscv_packed_simd.h` and runs on
Full P and No pairs. `IMPL=swar` selects the scalar code path. The paper
uses the scalar build on Baseline as its reference.

The program checks each utterance’s feature and logit CRCs and predicted
label against the host goldens. The paper reports cycles measured in
Verilator on the cached host described in the top-level README.
