#!/usr/bin/env python3
"""Extract Audio benchmark ASCII PCM packets from a log into a mono PCM16 WAV."""

import argparse
import io
import re
import sys
import wave
import zlib
from pathlib import Path

ANSI = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]")
SBT = re.compile(r"^\s*\[(?:info|warn|error|success|debug)\]\s?")
HEADER = re.compile(r"^AUDIO WAV rate=(\d+) channels=1 bits=16$")
BLOCK = re.compile(
    r"^AUDIO PCM seq=(\d+) frames=(\d+) crc=([0-9a-fA-F]{8}) words=([0-9a-fA-F]*)$")
DONE = re.compile(r"^AUDIO: DONE frames=(\d+) crc=([0-9a-fA-F]{8})$")


def undecorate(line):
    return SBT.sub("", ANSI.sub("", line)).strip()


def extract(text):
    rate = None
    pcm = bytearray()
    next_sequence = 0
    done = None
    for raw_line in text.splitlines():
        line = undecorate(raw_line)
        match = HEADER.match(line)
        if match:
            if rate is not None:
                raise ValueError("multiple AUDIO WAV headers")
            rate = int(match.group(1))
            continue
        match = BLOCK.match(line)
        if match:
            if rate is None:
                raise ValueError("AUDIO PCM block before header")
            sequence, frames = int(match.group(1)), int(match.group(2))
            if sequence != next_sequence:
                raise ValueError(f"expected AUDIO PCM seq={next_sequence}, got {sequence}")
            words = match.group(4)
            expected_digits = ((frames + 1) // 2) * 8
            if len(words) != expected_digits:
                raise ValueError(
                    f"AUDIO PCM seq={sequence}: {len(words)} hex digits, expected {expected_digits}")
            try:
                block = b"".join(int(words[i:i + 8], 16).to_bytes(4, "little")
                                 for i in range(0, len(words), 8))[:frames * 2]
            except ValueError as exc:
                raise ValueError(f"invalid word hex in AUDIO PCM seq={sequence}") from exc
            expected_crc = int(match.group(3), 16)
            actual_crc = zlib.crc32(block) & 0xffffffff
            if actual_crc != expected_crc:
                raise ValueError(
                    f"AUDIO PCM seq={sequence}: crc {actual_crc:08x} != {expected_crc:08x}")
            pcm += block
            next_sequence += 1
            continue
        match = DONE.match(line)
        if match:
            done = (int(match.group(1)), int(match.group(2), 16))

    if rate is None:
        raise ValueError("no AUDIO WAV header")
    if done is None:
        raise ValueError("no AUDIO: DONE sentinel")
    frames, expected_crc = done
    if len(pcm) != frames * 2:
        raise ValueError(f"stream has {len(pcm) // 2} frames; sentinel says {frames}")
    actual_crc = zlib.crc32(pcm) & 0xffffffff
    if actual_crc != expected_crc:
        raise ValueError(f"stream crc {actual_crc:08x} != {expected_crc:08x}")
    return rate, bytes(pcm), actual_crc


def write_wav(path, rate, pcm):
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(rate)
        wav.writeframes(pcm)


def selftest():
    blocks = [b"\x00\x80\xff\xff\x00\x00", b"\xff\x7f\x2a\x00"]
    lines = ["boot noise", "\x1b[0m[info] AUDIO WAV rate=32000 channels=1 bits=16"]
    for sequence, block in enumerate(blocks):
        padded = block + b"\0" * ((-len(block)) % 4)
        words = "".join(f"{int.from_bytes(padded[i:i + 4], 'little'):08x}"
                        for i in range(0, len(padded), 4))
        lines.append("[info] AUDIO PCM seq=%d frames=%d crc=%08x words=%s" % (
            sequence, len(block) // 2, zlib.crc32(block) & 0xffffffff, words))
    pcm = b"".join(blocks)
    lines.append("[info] AUDIO: DONE frames=%d crc=%08x" % (
        len(pcm) // 2, zlib.crc32(pcm) & 0xffffffff))
    lines.append("[info] BENCH: DONE")
    rate, got, crc = extract("\n".join(lines))
    assert rate == 32000 and got == pcm and crc == zlib.crc32(pcm) & 0xffffffff
    sink = io.BytesIO()
    with wave.open(sink, "wb") as wav:
        wav.setnchannels(1); wav.setsampwidth(2); wav.setframerate(rate); wav.writeframes(got)
    assert sink.getvalue()[0:4] == b"RIFF" and sink.getvalue()[8:12] == b"WAVE"
    print("extract_wav selftest: OK")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", type=Path,
                        help="captured UART/simulation log (default: stdin)")
    parser.add_argument("--out", type=Path, default=Path("audio-output.wav"))
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()
    try:
        text = (args.log.read_text(encoding="utf-8", errors="replace")
                if args.log else sys.stdin.read())
        rate, pcm, crc = extract(text)
        write_wav(args.out, rate, pcm)
    except (OSError, ValueError, wave.Error) as exc:
        print(f"extract_wav: {exc}", file=sys.stderr)
        return 1
    print(f"wrote {args.out}: {len(pcm) // 2} frames at {rate} Hz, crc32={crc:08x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
