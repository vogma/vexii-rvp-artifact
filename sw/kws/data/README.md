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

## MLPerf Tiny model

The [MLPerf Tiny DS-CNN-S reference model][model] comes from MLCommons Tiny
at `4addd0fa08d216e20637637874e084895f289da4`. Its SHA-256 is
`aeea436800704fce17b17292e4412630ad856e9d777c044c64ef748a880bd0ae`.
The model is licensed under [Apache-2.0](LICENSE-APACHE-2.0.txt). The pinned
upstream tree has no NOTICE file. `host/export_data.py` extracts the int8
weights, biases and quantization parameters into C tables for this inference
implementation.

[model]: https://github.com/mlcommons/tiny/blob/4addd0fa08d216e20637637874e084895f289da4/benchmark/training/keyword_spotting/trained_models/kws_ref_model.tflite

## Google Speech Commands clips

The four recordings below come from [Google Speech Commands v0.02][dataset],
a dataset released by Pete Warden at Google with recordings from volunteer
contributors. The archive identifies the individual speakers only by the
IDs in the filenames. The [test-set archive][archive] is licensed under
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Its SHA-256 is
`cc2a00c1147c2254e9be3fa0f779d8c17421dc349b86366567a8edfa9acd51df`.
`host/export_data.py` copies the mono 16 kHz PCM samples into C arrays and
zero-pads them to one second where needed.

| Clip in the archive | WAV SHA-256 |
|---|---|
| `yes/022cd682_nohash_0.wav` | `b2a08b7b932afa26b95002c80ed940cc348f4a604162fa4553a35397c2983c9d` |
| `no/03401e93_nohash_0.wav` | `b3da9ec4a4b6f28e08ac5720fa56066a06a5acb1daf61a9b99c8abc5c8ce4629` |
| `stop/022cd682_nohash_0.wav` | `c11075ea61364ab19054ebcb70b2e8c214febde3cf1578f6662cdca119986fbd` |
| `go/022cd682_nohash_0.wav` | `b8434db0824e4ad1a0c43e963b5c5d84161433bb1da61194136e26c3ba14addd` |

[dataset]: https://arxiv.org/abs/1804.03209
[archive]: https://storage.googleapis.com/download.tensorflow.org/data/speech_commands_test_set_v0.02.tar.gz

Place the model and archive in `host/cache/` to regenerate the tables.

The feature pipeline the tables encode (frame 480/stride 320, hann
periodic, |FFT512|, 40 HTK mel bins 20–4000 Hz with zeroed DC row,
ln(mel+1e-6), DCT-II × 1/√80, first 10; peak normalization over the
un-padded clip) was verified against mlcommons/tiny `get_dataset.py` +
tf.signal v2.15.0 sources at pin time; `export_data.py`'s docstring is the
formula record.
