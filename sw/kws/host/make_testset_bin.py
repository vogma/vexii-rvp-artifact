#!/usr/bin/env python3
"""Flatten the pinned Speech Commands test-set tarball into cache/testset.bin
for main_host's accuracy mode (so the C side needs no gzip/WAV parsing).

Layout (little-endian): magic b'KWSTSET1', uint32 count, then per clip
int32 label, int32 n_samples, int16 pcm[16000] zero-padded at the end (the
same padding get_dataset.py applies). Clip order is the sorted tarball name
list — deterministic.
"""
import io
import os
import struct
import tarfile
import wave

from export_data import CACHE, CLIP_SAMPLES, LABELS, SAMPLE_RATE, TARBALL

OUT = os.path.join(CACHE, "testset.bin")


def main():
    clips = []
    # Stream in archive order (random access into a .tar.gz re-gunzips from
    # the start per seek), sort by name afterwards for determinism.
    with tarfile.open(TARBALL, "r|gz") as tar:
        for member in tar:
            if not member.name.endswith(".wav"):
                continue
            label = LABELS.index(member.name.split("/")[1])
            raw = tar.extractfile(member).read()
            with wave.open(io.BytesIO(raw)) as w:
                assert w.getnchannels() == 1 and w.getsampwidth() == 2
                assert w.getframerate() == SAMPLE_RATE
                n = w.getnframes()
                pcm = w.readframes(n)
            assert n <= CLIP_SAMPLES, member.name
            pcm += b"\0\0" * (CLIP_SAMPLES - n)
            clips.append((member.name, label, n, pcm))
    clips.sort(key=lambda c: c[0])
    clips = [(label, n, pcm) for _, label, n, pcm in clips]
    with open(OUT, "wb") as f:
        f.write(b"KWSTSET1")
        f.write(struct.pack("<I", len(clips)))
        for label, n, pcm in clips:
            f.write(struct.pack("<ii", label, n))
            f.write(pcm)
    print("%s: %d clips" % (OUT, len(clips)))


if __name__ == "__main__":
    main()
