#!/usr/bin/env python3
"""Convert a licensed photograph into the JPEG benchmark's baked RGB565 input.

Stdlib only, and deterministic by construction -- the committed C array must be
reproducible from the recorded source SHA-256 on any machine, so no resampling
library is involved anywhere:

  1. decode  losslessly: PNG (8-bit greyscale/RGB/RGBA, non-interlaced) or
             binary PPM (P6, maxval 255). A lossy source would make the
             committed array depend on the decoder's IDCT.
  2. crop    centred, to exactly SCALE * 320 x SCALE * 240 pixels. The offsets
             round down, so an odd surplus takes the extra column/row on the
             right/bottom -- pinned, not left to a library.
  3. shrink  by integer box averaging over SCALE x SCALE groups, in integers:
             (sum + n/2) // n with n = SCALE^2 (round half up, per channel).
  4. pack    RGB888 -> RGB565 by truncation: (r >> 3, g >> 2, b >> 3), stored
             little-endian as `uint16 = (r5 << 11) | (g6 << 5) | b5`.

Emits data/jpeg_input.{h,c} plus a jpeg_input.json provenance record; the zlib
CRC-32 of the packed little-endian bytes is baked in and checked on target.
The source photograph itself is never copied into the tree.
"""

import argparse
import hashlib
import json
import struct
import sys
import tempfile
import zlib
from pathlib import Path

WIDTH = 320
HEIGHT = 240


# --- lossless decoding -------------------------------------------------------

def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def decode_png(data):
    """Minimal PNG reader: 8-bit greyscale/RGB/RGBA, no interlace, no palette."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG file")
    width = height = None
    channels = 0
    idat = bytearray()
    off = 8
    while off + 8 <= len(data):
        (length,) = struct.unpack(">I", data[off:off + 4])
        ctype = data[off + 4:off + 8]
        body = data[off + 8:off + 8 + length]
        if ctype == b"IHDR":
            width, height, depth, color, comp, filt, interlace = \
                struct.unpack(">IIBBBBB", body[:13])
            if depth != 8:
                raise ValueError(f"PNG bit depth must be 8 (got {depth})")
            if color not in (0, 2, 6):
                raise ValueError(f"PNG colour type {color} unsupported "
                                 "(need greyscale, RGB or RGBA)")
            if comp != 0 or filt != 0:
                raise ValueError("unsupported PNG compression/filter method")
            if interlace != 0:
                raise ValueError("interlaced PNG unsupported")
            channels = {0: 1, 2: 3, 6: 4}[color]
        elif ctype == b"IDAT":
            idat += body
        elif ctype == b"IEND":
            break
        off += 12 + length
    if width is None:
        raise ValueError("PNG has no IHDR")

    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    if len(raw) != (stride + 1) * height:
        raise ValueError("PNG data length does not match IHDR")

    out = bytearray(stride * height)
    prev = bytearray(stride)
    pos = 0
    for y in range(height):
        ftype = raw[pos]
        pos += 1
        line = bytearray(raw[pos:pos + stride])
        pos += stride
        if ftype == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xff
        elif ftype == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xff
        elif ftype == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xff
        elif ftype == 4:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                upleft = prev[i - channels] if i >= channels else 0
                line[i] = (line[i] + _paeth(left, prev[i], upleft)) & 0xff
        elif ftype != 0:
            raise ValueError(f"bad PNG filter type {ftype} on row {y}")
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return width, height, channels, bytes(out)


def decode_ppm(data):
    """Binary PPM (P6) reader, maxval 255."""
    if data[:2] != b"P6":
        raise ValueError("not a binary PPM (P6)")
    fields = []
    pos = 2
    while len(fields) < 3:
        while pos < len(data) and data[pos:pos + 1].isspace():
            pos += 1
        if data[pos:pos + 1] == b"#":
            while pos < len(data) and data[pos] != 0x0a:
                pos += 1
            continue
        start = pos
        while pos < len(data) and not data[pos:pos + 1].isspace():
            pos += 1
        fields.append(int(data[start:pos]))
    width, height, maxval = fields
    if maxval != 255:
        raise ValueError(f"PPM maxval must be 255 (got {maxval})")
    pos += 1
    body = data[pos:pos + width * height * 3]
    if len(body) != width * height * 3:
        raise ValueError("PPM body is short")
    return width, height, 3, body


def load_rgb(path):
    data = path.read_bytes()
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        width, height, channels, pixels = decode_png(data)
        kind = "png"
    elif data[:2] == b"P6":
        width, height, channels, pixels = decode_ppm(data)
        kind = "ppm"
    else:
        raise ValueError("source must be a PNG or binary PPM (P6); a lossy "
                         "format would make the baked array decoder-dependent")
    return kind, width, height, channels, pixels


# --- crop / box average / RGB565 ---------------------------------------------

def reduce_rgb565(width, height, channels, pixels, scale):
    """Centred crop + SCALE x SCALE integer box average + RGB565 truncation."""
    crop_w, crop_h = WIDTH * scale, HEIGHT * scale
    if width < crop_w or height < crop_h:
        raise ValueError(f"source {width}x{height} is smaller than the "
                         f"{crop_w}x{crop_h} crop that --scale {scale} needs")
    x0 = (width - crop_w) // 2
    y0 = (height - crop_h) // 2
    n = scale * scale
    half = n // 2
    stride = width * channels
    grey = channels == 1

    out = bytearray(WIDTH * HEIGHT * 2)
    for by in range(HEIGHT):
        rows = [(y0 + by * scale + dy) * stride for dy in range(scale)]
        for bx in range(WIDTH):
            base = x0 + bx * scale
            sr = sg = sb = 0
            for row in rows:
                off = row + base * channels
                for _ in range(scale):
                    if grey:
                        v = pixels[off]
                        sr += v
                        sg += v
                        sb += v
                        off += 1
                    else:
                        sr += pixels[off]
                        sg += pixels[off + 1]
                        sb += pixels[off + 2]
                        off += channels
            r = (sr + half) // n
            g = (sg + half) // n
            b = (sb + half) // n
            value = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
            idx = (by * WIDTH + bx) * 2
            out[idx] = value & 0xff
            out[idx + 1] = value >> 8
    return bytes(out)


def write_preview_png(path, packed):
    """Expand the packed RGB565 back to RGB888 (the target's own bit
    replication) and write it as a PNG -- an eyeball check on the crop."""
    raw = bytearray()
    for y in range(HEIGHT):
        raw.append(0)
        for x in range(WIDTH):
            value = packed[(y * WIDTH + x) * 2] | (packed[(y * WIDTH + x) * 2 + 1] << 8)
            r5, g6, b5 = value >> 11, (value >> 5) & 0x3f, value & 0x1f
            raw += bytes(((r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4),
                          (b5 << 3) | (b5 >> 2)))

    def chunk(tag, body):
        return (struct.pack(">I", len(body)) + tag + body
                + struct.pack(">I", zlib.crc32(tag + body) & 0xffffffff))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    path.write_bytes(png)


# --- emission ----------------------------------------------------------------

def emit_header():
    return """/* GENERATED by host/prepare_input.py; do not edit. */
#ifndef RVP_JPEG_INPUT_H
#define RVP_JPEG_INPUT_H

#include <stdint.h>
#include "jpeg.h"

/* Row-major RGB565, little-endian uint16, JPEG_WIDTH x JPEG_HEIGHT. */
extern const uint16_t jpeg_input_rgb565[JPEG_PIXELS];
extern const uint32_t jpeg_input_crc32;

#endif /* RVP_JPEG_INPUT_H */
"""


def emit_source(packed, provenance):
    words = struct.unpack("<" + "H" * (WIDTH * HEIGHT), packed)
    lines = []
    for off in range(0, len(words), 12):
        lines.append("    " + ", ".join("0x%04x" % w for w in words[off:off + 12]) + ",")
    return """/* GENERATED by host/prepare_input.py; do not edit.
 * source: {source_name}
 * source sha256: {source_sha256}
 * source geometry: {source_width}x{source_height}, {source_channels} channel(s), {source_kind}
 * centred crop: {crop_width}x{crop_height} at ({crop_x}, {crop_y}), box average {scale}x{scale}
 * packed RGB565 crc32: {crc32:08x}
 */
#include "jpeg_input.h"

const uint32_t jpeg_input_crc32 = 0x{crc32:08x}u;

const uint16_t jpeg_input_rgb565[JPEG_PIXELS]
    __attribute__((aligned(8))) = {{
{body}
}};
""".format(body="\n".join(lines), **provenance)


def generate(source, out_dir, scale, preview=None):
    source = source.resolve()
    kind, width, height, channels, pixels = load_rgb(source)
    packed = reduce_rgb565(width, height, channels, pixels, scale)
    provenance = {
        "source_name": source.name,
        "source_path": str(source),
        "source_sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
        "source_kind": kind,
        "source_width": width,
        "source_height": height,
        "source_channels": channels,
        "scale": scale,
        "crop_width": WIDTH * scale,
        "crop_height": HEIGHT * scale,
        "crop_x": (width - WIDTH * scale) // 2,
        "crop_y": (height - HEIGHT * scale) // 2,
        "width": WIDTH,
        "height": HEIGHT,
        "format": "rgb565-le",
        "bytes": len(packed),
        "crc32": zlib.crc32(packed) & 0xffffffff,
    }
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "jpeg_input.h").write_text(emit_header(), encoding="utf-8")
    (out_dir / "jpeg_input.c").write_text(emit_source(packed, provenance),
                                          encoding="utf-8")
    record = dict(provenance)
    record.pop("source_path")
    (out_dir / "jpeg_input.json").write_text(
        json.dumps(record, indent=2) + "\n", encoding="utf-8")
    if preview is not None:
        write_preview_png(preview, packed)
    return provenance


# --- selftest ----------------------------------------------------------------

def _png_filter(line, prev, channels, ftype):
    """Apply PNG filter `ftype` to one raw scanline (the encoder side of the
    decoder above -- used only to build selftest fixtures)."""
    out = bytearray(len(line))
    for i, value in enumerate(line):
        left = line[i - channels] if i >= channels else 0
        up = prev[i]
        upleft = prev[i - channels] if i >= channels else 0
        if ftype == 0:
            pred = 0
        elif ftype == 1:
            pred = left
        elif ftype == 2:
            pred = up
        elif ftype == 3:
            pred = (left + up) >> 1
        else:
            pred = _paeth(left, up, upleft)
        out[i] = (value - pred) & 0xff
    return out


def _png_bytes(width, height, channels, rows, filters=None):
    color = {1: 0, 3: 2, 4: 6}[channels]
    raw = bytearray()
    prev = bytearray(width * channels)
    for y, row in enumerate(rows):
        ftype = 0 if filters is None else filters[y]
        raw.append(ftype)
        raw += _png_filter(bytes(row), prev, channels, ftype)
        prev = bytearray(row)

    def chunk(tag, body):
        return (struct.pack(">I", len(body)) + tag + body
                + struct.pack(">I", zlib.crc32(tag + body) & 0xffffffff))

    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, color, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
            + chunk(b"IEND", b""))


def selftest():
    # 1. PNG round-trip through every filter type, on RGB, RGBA and greyscale.
    for channels in (1, 3, 4):
        width, height = 9, 5
        rows = [[(x * 7 + y * 13 + c * 31) & 0xff for x in range(width)
                 for c in range(channels)] for y in range(height)]
        flat = bytes(v for row in rows for v in row)
        for ftype in range(5):
            got = decode_png(_png_bytes(width, height, channels, rows,
                                        [ftype] * height))
            assert got[:3] == (width, height, channels), (channels, ftype)
            assert got[3] == flat, (channels, ftype)
        # Mixed per-row filters, the shape a real encoder emits.
        mixed = decode_png(_png_bytes(width, height, channels, rows,
                                      [y % 5 for y in range(height)]))
        assert mixed[3] == flat, channels
    plain = (width, height, 3, bytes(v for row in
             [[(x * 7 + y * 13 + c * 31) & 0xff for x in range(width)
               for c in range(3)] for y in range(height)] for v in row))

    # 2. PPM parity with PNG on the same pixels.
    ppm = b"P6\n%d %d\n255\n" % (width, height) + plain[3]
    assert decode_ppm(ppm)[3] == plain[3]

    # 3. Box average + RGB565 on a synthetic ramp: scale 1 is pure truncation,
    #    scale 2 must be the rounded mean of each 2x2 group.
    big_w, big_h = WIDTH * 2, HEIGHT * 2
    px = bytearray(big_w * big_h * 3)
    for y in range(big_h):
        for x in range(big_w):
            off = (y * big_w + x) * 3
            px[off] = (x * 3) & 0xff
            px[off + 1] = (y * 5) & 0xff
            px[off + 2] = (x + y) & 0xff
    packed = reduce_rgb565(big_w, big_h, 3, bytes(px), 2)
    for by, bx in ((0, 0), (7, 11), (HEIGHT - 1, WIDTH - 1)):
        acc = [0, 0, 0]
        for dy in range(2):
            for dx in range(2):
                off = ((by * 2 + dy) * big_w + bx * 2 + dx) * 3
                for c in range(3):
                    acc[c] += px[off + c]
        r, g, b = [(v + 2) // 4 for v in acc]
        want = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        idx = (by * WIDTH + bx) * 2
        assert packed[idx] | (packed[idx + 1] << 8) == want, (by, bx)
    assert len(packed) == WIDTH * HEIGHT * 2

    # 4. Centred crop offsets round DOWN: with one surplus column and row the
    #    extra one is taken off the right/bottom, so those must be excluded
    #    and the leftmost/topmost kept.
    off_w, off_h = WIDTH + 1, HEIGHT + 1
    px = bytearray(off_w * off_h * 3)
    for y in range(off_h):
        for x in range(off_w):
            mark = 0xff if (x == off_w - 1 or y == off_h - 1) else 0x00
            px[(y * off_w + x) * 3] = mark
    packed = reduce_rgb565(off_w, off_h, 3, bytes(px), 1)
    assert all(packed[i] | (packed[i + 1] << 8) == 0
               for i in range(0, len(packed), 2))
    #    ... and with two surplus columns/rows the crop is truly centred.
    off_w, off_h = WIDTH + 2, HEIGHT + 2
    px = bytearray(off_w * off_h * 3)
    for y in range(off_h):
        for x in range(off_w):
            edge = x in (0, off_w - 1) or y in (0, off_h - 1)
            px[(y * off_w + x) * 3] = 0xff if edge else 0x00
    packed = reduce_rgb565(off_w, off_h, 3, bytes(px), 1)
    assert all(packed[i] | (packed[i + 1] << 8) == 0
               for i in range(0, len(packed), 2))

    # 5. Greyscale sources expand to all three channels.
    grey = bytes([0x2a] * (WIDTH * HEIGHT))
    packed = reduce_rgb565(WIDTH, HEIGHT, 1, grey, 1)
    want = ((0x2a >> 3) << 11) | ((0x2a >> 2) << 5) | (0x2a >> 3)
    assert packed[0] | (packed[1] << 8) == want

    # 6. End-to-end emission from a PNG source.
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src = tmp / "src.png"
        rows = [[(x + y) & 0xff for x in range(WIDTH) for _ in range(3)]
                for y in range(HEIGHT)]
        src.write_bytes(_png_bytes(WIDTH, HEIGHT, 3, rows))
        meta = generate(src, tmp / "out", 1, preview=tmp / "preview.png")
        text = (tmp / "out/jpeg_input.c").read_text()
        assert "jpeg_input_rgb565" in text
        assert "0x%08x" % meta["crc32"] in text
        assert json.loads((tmp / "out/jpeg_input.json").read_text())["bytes"] \
            == WIDTH * HEIGHT * 2
        assert decode_png((tmp / "preview.png").read_bytes())[:3] == \
            (WIDTH, HEIGHT, 3)

    print("prepare_input selftest: OK")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", nargs="?", type=Path,
                        help="lossless photograph (PNG or binary PPM)")
    parser.add_argument("--scale", type=int, default=6,
                        help="integer box-average factor; the centred crop is "
                             "SCALE*320 x SCALE*240 (default 6)")
    parser.add_argument("--out-dir", type=Path,
                        default=Path(__file__).resolve().parents[1] / "data")
    parser.add_argument("--preview", type=Path,
                        help="also write the packed result back out as a PNG")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()
    if args.source is None:
        parser.error("source is required unless --selftest is used")
    if args.scale < 1:
        parser.error("--scale must be >= 1")
    try:
        meta = generate(args.source, args.out_dir, args.scale, args.preview)
    except (OSError, ValueError, zlib.error) as exc:
        print(f"prepare_input: {exc}", file=sys.stderr)
        return 1
    print(f"wrote {args.out_dir}: {meta['width']}x{meta['height']} RGB565, "
          f"{meta['bytes']} B, crc32={meta['crc32']:08x} "
          f"(crop {meta['crop_width']}x{meta['crop_height']} at "
          f"({meta['crop_x']}, {meta['crop_y']}), box {meta['scale']})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
