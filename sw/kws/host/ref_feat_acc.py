#!/usr/bin/env python3
"""Float-reference features for every test-set clip -> cache/ref_testset_feats.bin.

Feeding these through the C inference (`./kws_host featacc`) separates the
two accuracy deltas: C-inference-on-float-features vs the reference
interpreter validates the requantization semantics; the fixed-point MFCC
front end accounts for the rest (acc mode vs featacc mode).

Layout (little-endian): magic b'KWSFEAT1', uint32 count, then per clip
int32 label + int8 feats[49*10]. Same clip order as testset.bin.
"""
import os
import struct
import sys

import numpy as np

from export_data import (CACHE, CLIP_SAMPLES, NUM_FRAMES, NUM_MFCC, MODEL_FILE,
                         ref_features_float)
from tflite_reader import Model

TESTSET = os.path.join(CACHE, "testset.bin")
OUT = os.path.join(CACHE, "ref_testset_feats.bin")


def main():
    tin_model = Model(MODEL_FILE)
    tin = tin_model.tensors[tin_model.inputs[0]]
    scale, zp = tin.scale[0], tin.zero_point[0]

    with open(TESTSET, "rb") as f:
        assert f.read(8) == b"KWSTSET1"
        (count,) = struct.unpack("<I", f.read(4))
        with open(OUT, "wb") as out:
            out.write(b"KWSFEAT1")
            out.write(struct.pack("<I", count))
            for i in range(count):
                label, n = struct.unpack("<ii", f.read(8))
                pcm = np.frombuffer(f.read(2 * CLIP_SAMPLES), dtype="<i2")
                feats = ref_features_float(pcm, n)
                q = np.clip(np.trunc(feats / scale + zp), -128, 127).astype(np.int8)
                assert q.shape == (NUM_FRAMES, NUM_MFCC)
                out.write(struct.pack("<i", label))
                out.write(q.tobytes())
                if (i + 1) % 500 == 0:
                    print("  %d/%d..." % (i + 1, count), file=sys.stderr)
    print("%s: %d clips" % (OUT, count))


if __name__ == "__main__":
    main()
