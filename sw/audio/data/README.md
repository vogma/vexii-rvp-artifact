# audio/data — generated input, coefficients and goldens

The final program bakes one second of real mono 48 kHz signed-16-bit PCM into
`.rodata` (exactly 96,000 bytes). Do not hand-edit generated tables.

From `sw/audio/`, prepare the input with the source file and frame range
below. The generator also has a self-test:

```sh
python3 host/prepare_input.py --selftest
```

This creates `audio_input.{h,c}` and `audio_input.json`. The JSON and generated
comment record the source filename and SHA-256, selected frame range,
channel/downmix rule, and zlib CRC-32. Local directory paths are omitted.
The source recording itself is not copied by the generator.

## Selected recording (provenance)

- **Title:** *pona o tawa kulupu* — **Author:** Jan Ke Tami (Commons user
  Retsamys, uploaded as own work 2024-05-15; composed 2021-08-21)
- **Canonical URL:**
  `https://commons.wikimedia.org/wiki/File:Jan_Ke_Tami_-_pona_o_tawa_kulupu.wav`
  (file: `https://upload.wikimedia.org/wikipedia/commons/9/94/Jan_Ke_Tami_-_pona_o_tawa_kulupu.wav`)
- **License:** CC BY 4.0 (`https://creativecommons.org/licenses/by/4.0`)
- **Local input:** `host/cache/jan_ke_tami_pona_o_tawa_kulupu.wav`
  (gitignored); sha256
  `0e0c83a6f6226a404b4f99982b7a0c7d050b047049123a89c0a4c968916ed463`, sha1
  matches the Commons file record (`5f73bfc7e5d50c74455162a31376845a0d7e8360`).
  Native 48 kHz stereo PCM16 (verified from the RIFF header) — no sample-rate
  conversion anywhere.
- **Excerpt:** frames 2544000–2591999 (t = 53 s, the highest-RMS second of the
  song), stereo mix (L+R)/2 rounded toward zero; selected PCM CRC-32
  `76353c06`. Regenerate with:

  ```sh
  python3 host/prepare_input.py host/cache/jan_ke_tami_pona_o_tawa_kulupu.wav \
    --start-frame 2544000 --channel mix
  ```

## Generated tables

- `audio_coeffs.{h,c}` — four Q15 EQ sections, the 2×24-tap resampler bank,
  and limiter constants, from `host/gen_coeffs.py` (the one place the filter
  design and the fixed-point evaluation contracts live);
- `audio_golden.{h,c}` — incremental zlib CRC-32 values after EQ, resampling,
  and limiting (= end-to-end output), produced by `make -C host golden`, the
  host build of the same scalar fixed-point C used on target;
- provenance comments identify the generators and numerical contracts;
  local Git revisions and generation dates are omitted.

Input and every intermediate/output must be bit-exact across scalar, SWAR and
intrinsics builds. Float filter design is allowed only to generate frozen Q15
tables; it is not the acceptance oracle.
