#!/usr/bin/env python3
"""Rebuild and validate the JPEG benchmark's framed .jpg output.

Two jobs, sharing the same validation tail:

  extract_jpg.py <log> --out out.jpg   rebuild the file from a captured
                                       simulation/UART log (JPEG_EMIT_JPG=1),
                                       checking every packet CRC, the packet
                                       sequence and the DONE byte count/CRC
  extract_jpg.py --check-file f.jpg    validate a file the host build wrote

The tail compares the file against data/jpeg_golden.c (CRC + byte count) when
that exists, decodes it with Pillow if Pillow is installed, and reports the
decoded dimensions plus the PSNR against the RGB888 expansion of the baked
RGB565 input (parsed straight out of data/jpeg_input.c, so no second copy of
the photograph is needed anywhere). Pillow is optional: without it the CRC,
sequencing and size checks still run and the decode is reported as skipped.
"""

import argparse
import io
import re
import sys
import zlib
from pathlib import Path

ANSI = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]")
SBT = re.compile(r"^\s*\[(?:info|warn|error|success|debug)\]\s?")
HEADER = re.compile(r"^JPEG FILE width=(\d+) height=(\d+) quality=(\d+)$")
PACKET = re.compile(
    r"^JPEG BIN seq=(\d+) bytes=(\d+) crc=([0-9a-fA-F]{8}) words=([0-9a-fA-F]*)$")
DONE = re.compile(r"^JPEG: DONE bytes=(\d+) crc=([0-9a-fA-F]{8})$")

DATA_DIR = Path(__file__).resolve().parents[1] / "data"


def undecorate(line):
    return SBT.sub("", ANSI.sub("", line)).strip()


def extract(text):
    """Packet log -> (geometry, bytes). Raises ValueError on any mismatch."""
    geometry = None
    data = bytearray()
    next_sequence = 0
    done = None
    for raw_line in text.splitlines():
        line = undecorate(raw_line)
        match = HEADER.match(line)
        if match:
            if geometry is not None:
                raise ValueError("multiple JPEG FILE headers")
            geometry = tuple(int(g) for g in match.groups())
            continue
        match = PACKET.match(line)
        if match:
            if geometry is None:
                raise ValueError("JPEG BIN packet before the JPEG FILE header")
            sequence, count = int(match.group(1)), int(match.group(2))
            if sequence != next_sequence:
                raise ValueError(
                    f"expected JPEG BIN seq={next_sequence}, got {sequence}")
            words = match.group(4)
            expected = ((count + 3) // 4) * 8
            if len(words) != expected:
                raise ValueError(f"JPEG BIN seq={sequence}: {len(words)} hex "
                                 f"digits, expected {expected}")
            try:
                block = b"".join(int(words[i:i + 8], 16).to_bytes(4, "little")
                                 for i in range(0, len(words), 8))[:count]
            except ValueError as exc:
                raise ValueError(f"invalid word hex in JPEG BIN "
                                 f"seq={sequence}") from exc
            actual = zlib.crc32(block) & 0xffffffff
            if actual != int(match.group(3), 16):
                raise ValueError(f"JPEG BIN seq={sequence}: crc {actual:08x} "
                                 f"!= {match.group(3)}")
            data += block
            next_sequence += 1
            continue
        match = DONE.match(line)
        if match:
            done = (int(match.group(1)), int(match.group(2), 16))

    if geometry is None:
        raise ValueError("no JPEG FILE header")
    if done is None:
        raise ValueError("no JPEG: DONE sentinel")
    count, expected_crc = done
    if len(data) != count:
        raise ValueError(f"stream has {len(data)} bytes; sentinel says {count}")
    actual = zlib.crc32(data) & 0xffffffff
    if actual != expected_crc:
        raise ValueError(f"stream crc {actual:08x} != {expected_crc:08x}")
    return geometry, bytes(data)


# --- validation tail ---------------------------------------------------------

def parse_c_array(path, name, base=16):
    """Pull the integer initialiser list of `name` out of a generated .c file."""
    text = path.read_text(encoding="utf-8")
    start = text.index(name)
    start = text.index("{", start)
    end = text.index("};", start)
    return [int(tok, 0) for tok in re.findall(r"0x[0-9a-fA-F]+|\d+",
                                              text[start + 1:end])]


def parse_c_defines(path, names):
    text = path.read_text(encoding="utf-8")
    out = {}
    for name in names:
        match = re.search(name + r"\s*=\s*(0x[0-9a-fA-F]+|\d+)", text)
        if match:
            out[name] = int(match.group(1), 0)
    return out


def reference_rgb(data_dir):
    """RGB888 expansion of the baked RGB565 input, the target's own rule."""
    words = parse_c_array(data_dir / "jpeg_input.c", "jpeg_input_rgb565")
    out = bytearray(len(words) * 3)
    for i, value in enumerate(words):
        r5, g6, b5 = value >> 11, (value >> 5) & 0x3f, value & 0x1f
        out[3 * i] = (r5 << 3) | (r5 >> 2)
        out[3 * i + 1] = (g6 << 2) | (g6 >> 4)
        out[3 * i + 2] = (b5 << 3) | (b5 >> 2)
    return bytes(out)


def psnr(a, b):
    if len(a) != len(b):
        raise ValueError(f"PSNR operands differ in size: {len(a)} vs {len(b)}")
    err = 0
    for x, y in zip(a, b):
        d = x - y
        err += d * d
    if err == 0:
        return float("inf")
    import math
    return 10.0 * math.log10(255.0 * 255.0 * len(a) / err)


def validate(data, data_dir, geometry=None, quiet=False):
    """Returns 0 on success. Prints one line per check."""
    rc = 0
    crc = zlib.crc32(data) & 0xffffffff
    say = (lambda *a: None) if quiet else print
    say(f"file: {len(data)} bytes, crc32={crc:08x}, "
        f"{8.0 * len(data) / (320 * 240):.2f} bits/pixel")

    if data[:2] != b"\xff\xd8" or data[-2:] != b"\xff\xd9":
        print("FAIL: file is not framed by SOI .. EOI", file=sys.stderr)
        rc = 1

    golden = data_dir / "jpeg_golden.c"
    if golden.exists():
        want = parse_c_defines(golden, ["jpeg_golden_file_crc",
                                        "jpeg_golden_file_bytes"])
        ok = (want.get("jpeg_golden_file_crc") == crc
              and want.get("jpeg_golden_file_bytes") == len(data))
        say(f"golden: crc={want.get('jpeg_golden_file_crc', 0):08x} "
            f"bytes={want.get('jpeg_golden_file_bytes')} -> "
            f"{'match' if ok else 'MISMATCH'}")
        if not ok:
            rc = 1
    else:
        say("golden: data/jpeg_golden.c absent, skipped")

    try:
        from PIL import Image
    except ImportError:
        say("decode: Pillow not installed, skipped "
            "(python3 -m venv .venv && .venv/bin/pip install Pillow)")
        return rc

    image = Image.open(io.BytesIO(data))
    size = image.size
    say(f"decode: {image.format} {size[0]}x{size[1]} {image.mode}")
    if image.format != "JPEG":
        print(f"FAIL: decoded as {image.format}, not JPEG", file=sys.stderr)
        rc = 1
    if geometry is not None and size != (geometry[0], geometry[1]):
        print(f"FAIL: {size} does not match the stream header {geometry[:2]}",
              file=sys.stderr)
        rc = 1
    if (data_dir / "jpeg_input.c").exists():
        reference = reference_rgb(data_dir)
        if size[0] * size[1] * 3 != len(reference):
            print(f"FAIL: decoded {size} does not match the baked input",
                  file=sys.stderr)
            return 1
        value = psnr(image.convert("RGB").tobytes(), reference)
        say(f"psnr: {value:.2f} dB vs the RGB888-expanded input")
    return rc


# --- selftest ----------------------------------------------------------------

def selftest():
    payload = bytes(range(256)) * 3 + b"\xff\xd9"
    payload = b"\xff\xd8" + payload
    lines = ["boot noise", "\x1b[0m[info] JPEG FILE width=320 height=240 quality=85"]
    chunks = [payload[:100], payload[100:203], payload[203:]]
    for sequence, chunk in enumerate(chunks):
        padded = chunk + b"\0" * ((-len(chunk)) % 4)
        words = "".join(f"{int.from_bytes(padded[i:i + 4], 'little'):08x}"
                        for i in range(0, len(padded), 4))
        lines.append("[info] JPEG BIN seq=%d bytes=%d crc=%08x words=%s"
                     % (sequence, len(chunk), zlib.crc32(chunk) & 0xffffffff, words))
    lines.append("[info] JPEG: DONE bytes=%d crc=%08x"
                 % (len(payload), zlib.crc32(payload) & 0xffffffff))
    lines.append("[info] BENCH: DONE")
    geometry, got = extract("\n".join(lines))
    assert geometry == (320, 240, 85), geometry
    assert got == payload, (len(got), len(payload))

    def expect_failure(text, needle):
        try:
            extract(text)
        except ValueError as exc:
            assert needle in str(exc), (needle, exc)
            return
        raise AssertionError(f"expected a failure mentioning {needle!r}")

    expect_failure("\n".join(lines[:1] + lines[2:]), "before the JPEG FILE header")
    expect_failure("\n".join(lines[:2] + lines[3:]), "seq=0")
    corrupt = list(lines)
    corrupt[2] = corrupt[2].replace("crc=", "crc=", 1)[:-8] + "deadbeef"
    expect_failure("\n".join(corrupt), "crc")
    expect_failure("\n".join(lines[:-2]), "DONE sentinel")
    truncated = list(lines)
    truncated[-2] = "[info] JPEG: DONE bytes=%d crc=%08x" % (
        len(payload) + 1, zlib.crc32(payload) & 0xffffffff)
    expect_failure("\n".join(truncated), "sentinel says")

    # The C-array reader must survive the generated formatting.
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "jpeg_input.c").write_text(
            "/* GENERATED */\n#include \"jpeg_input.h\"\n\n"
            "const uint32_t jpeg_input_crc32 = 0xdeadbeefu;\n\n"
            "const uint16_t jpeg_input_rgb565[JPEG_PIXELS] = {\n"
            "    0xf800, 0x07e0, 0x001f, 0xffff,\n};\n")
        assert parse_c_array(tmp / "jpeg_input.c", "jpeg_input_rgb565") == \
            [0xf800, 0x07e0, 0x001f, 0xffff]
        assert reference_rgb(tmp)[:12] == bytes(
            (255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255))
        (tmp / "jpeg_golden.c").write_text(
            "const uint32_t jpeg_golden_file_crc   = 0x12345678u;\n"
            "const uint32_t jpeg_golden_file_bytes = 4711u;\n")
        assert parse_c_defines(tmp / "jpeg_golden.c",
                               ["jpeg_golden_file_crc",
                                "jpeg_golden_file_bytes"]) == \
            {"jpeg_golden_file_crc": 0x12345678,
             "jpeg_golden_file_bytes": 4711}

    assert psnr(b"\x00\x10", b"\x00\x10") == float("inf")
    assert abs(psnr(b"\x00", b"\x01") - 48.13) < 0.01

    print("extract_jpg selftest: OK")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", type=Path,
                        help="captured UART/simulation log (default: stdin)")
    parser.add_argument("--out", type=Path, default=Path("jpeg-output.jpg"),
                        help="where to write the rebuilt file")
    parser.add_argument("--check-file", type=Path,
                        help="validate an existing .jpg instead of a log")
    parser.add_argument("--data-dir", type=Path, default=DATA_DIR)
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()

    try:
        if args.check_file is not None:
            return validate(args.check_file.read_bytes(), args.data_dir)
        text = (args.log.read_text(encoding="utf-8", errors="replace")
                if args.log else sys.stdin.read())
        geometry, data = extract(text)
        args.out.write_bytes(data)
        print(f"wrote {args.out}")
        return validate(data, args.data_dir, geometry)
    except (OSError, ValueError) as exc:
        print(f"extract_jpg: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
