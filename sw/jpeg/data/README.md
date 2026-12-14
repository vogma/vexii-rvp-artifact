# jpeg/data — generated input, tables and goldens

The program bakes one QVGA RGB565 photograph into `.rodata` (exactly
153,600 bytes). Do not hand-edit generated files. From `sw/jpeg/`, run the commands below
after placing the source PNG at the indicated path.

```sh
python3 host/prepare_input.py host/cache/prokudin_gorsky_emir_bukhara.png --scale 6
python3 host/gen_tables.py
make -C host golden
```

## Selected photograph (provenance)

- **Subject / title:** *Emir Alim Khan of Bukhara* (Commons:
  `File:Prokudin-Gorskii-19-v2.png`) — **Author:** Sergei Mikhailovich
  Prokudin-Gorsky (1863–1944), exposed **1911** as a three-colour separation.
- **Canonical URL:**
  `https://commons.wikimedia.org/wiki/File:Prokudin-Gorskii-19-v2.png`
  (file: `https://upload.wikimedia.org/wikipedia/commons/1/1f/Prokudin-Gorskii-19-v2.png`)
- **License:** **public domain** (per the Commons file record). Digitised by
  the US Library of Congress and converted from TIFF to PNG for Commons.
- **Local input:**
  `host/cache/prokudin_gorsky_emir_bukhara.png` (gitignored); sha256
  `8c2a909c6d6c4e91b0fe336d5dd959e9606ffd081a9c55bbdcbb5820ec911828`.
  3307×2859, 8-bit RGB, non-interlaced PNG — **lossless**, so the baked array
  does not depend on anyone's JPEG decoder.
- **Why this image:** it is a genuine *colour* photograph with both large
  smooth regions (plastered wall, robe fields, skin) and dense high-frequency
  texture (floral embroidery, the carved door at the right edge, the beard),
  so neither the AC Huffman work nor the chroma path degenerates. A
  monochrome source would have made the chroma blocks all-zero and the
  benchmark's chroma DCT/quant/entropy rows meaningless.
- **Excerpt:** centred crop 1920×1440 at (693, 709), then a 6×6 integer box
  average to 320×240 and RGB888→RGB565 truncation; packed CRC-32 `a404afd7`.
  Scale 6 was chosen over the whole-frame scale 10 because a 10×10 box average
  is a strong low-pass that would have thinned the AC content the benchmark is
  supposed to exercise.

The source file itself is never copied into the tree; `jpeg_input.json` and
the generated file comments record the SHA-256, geometry, crop, box factor and
CRC needed to reproduce it exactly.

## Generated files

- `jpeg_input.{h,c,json}` — the baked RGB565 array and its provenance record,
  from `host/prepare_input.py` (stdlib-only PNG/PPM decode, integer box
  averaging, pinned rounding — no resampling library anywhere);
- `jpeg_tables.{h,c}` — Q15 colour rows, the even/odd Q15 DCT basis, the
  Annex K quantisation tables at quality 85 with their exhaustively verified
  reciprocals and half-step biases, the zigzag permutation and its inverse,
  and the Annex K Huffman tables both as (code, length) encoder arrays and as
  the raw BITS/HUFFVAL the DHT segment carries — from `host/gen_tables.py`,
  the one place the fixed-point contract lives;
- `jpeg_golden.{h,c}` — incremental zlib CRC-32 after colour conversion, DCT
  and quantisation, plus the complete `.jpg` CRC and byte count, produced by
  `make -C host golden`: the host build of the same scalar fixed-point C the
  target runs.

Input, every intermediate and the output file must be bit-exact across the
scalar, SWAR and intrinsics builds and both XLENs. Float math is allowed only
inside `gen_tables.py` to derive frozen integer tables; it is never the
acceptance oracle.
