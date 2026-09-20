# kws/data — generated input/weight/golden tables

All files here are **generated — do not edit**. Two generators:

- `host/export_data.py` (needs `host/cache/`, see below) emits
  - `kws_model.h` — dims/quant constants + extern decls for every table,
  - `weights.c` — DS-CNN-S int8 weights, int32 biases, per-channel requant
    parameters (9 conv/dw layers + per-tensor FC),
  - `mfcc_tables.c` — fixed-point MFCC tables (hann Q14, bit-reverse,
    twiddles Q15, sparse mel rows Q15, DCT rows Q15, ln LUT Q16),
  - `utterances.c` — 4 test-set clips as `int16[16000]` PCM + labels.
- `host/main_host.c` (`make -C host golden`, the host build of the same
  stage sources) emits `golden.c` — per-utterance zlib CRC-32 of feature
  map and logits plus the expected argmax. Regenerate after any `data/`
  regeneration or numeric-contract change in `src/mfcc.c` / `src/dscnn.c`.

Every generated file carries its provenance in the header comment.

## Pinned reference (re-downloadable into `host/cache/`, gitignored)

- Model: MLPerf Tiny keyword spotting (DS-CNN-S), Apache-2.0 —
  `benchmark/training/keyword_spotting/trained_models/kws_ref_model.tflite`
  from mlcommons/tiny @ `4addd0fa08d216e20637637874e084895f289da4`,
  sha256 `aeea436800704fce17b17292e4412630ad856e9d777c044c64ef748a880bd0ae`.
- Audio: Google Speech Commands v0.02 test set, CC-BY-4.0 —
  `http://download.tensorflow.org/data/speech_commands_test_set_v0.02.tar.gz`,
  sha256 `cc2a00c1147c2254e9be3fa0f779d8c17421dc349b86366567a8edfa9acd51df`.

The feature pipeline the tables encode (frame 480/stride 320, hann
periodic, |FFT512|, 40 HTK mel bins 20–4000 Hz with zeroed DC row,
ln(mel+1e-6), DCT-II × 1/√80, first 10; peak normalization over the
un-padded clip) was verified against mlcommons/tiny `get_dataset.py` +
tf.signal v2.15.0 sources at pin time; `export_data.py`'s docstring is the
formula record.
