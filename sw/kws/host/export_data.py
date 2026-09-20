#!/usr/bin/env python3
"""Generate sw/kws/data/ from the pinned MLPerf Tiny KWS reference artifacts.

Inputs (host/cache/, see data/README.md for provenance):
  kws_ref_model.tflite                     -- int8 DS-CNN-S reference model
  speech_commands_test_set_v0.02.tar.gz    -- official test set (utterances)

Outputs (../data/):
  kws_model.h     -- dims/quant constants + extern decls for all arrays
  weights.c       -- int8 weights, int32 biases, per-channel requant params
  mfcc_tables.c   -- fixed-point MFCC tables (hann, twiddles, mel, dct, ln LUT)
  utterances.c    -- 4 test-set utterances as int16 PCM + labels
plus host/cache/ref_feats.bin: float-reference int8 features for the chosen
utterances (diagnostic only; computed with a numpy port of the exact
tf.signal pipeline used by mlcommons/tiny get_dataset.py).

The MFCC feature pipeline being mirrored (get_dataset.py, feature_type=mfcc):
  audio = float(int16_pcm); audio /= reduce_max(audio)   # peak-norm, pre-pad
  pad with zeros at the end to 16000 samples
  stft: frame 480, stride 320, hann periodic, fft 512, no pad_end -> 49x257
  spec = |stft|                                          # magnitude
  mel: linear_to_mel_weight_matrix(40, 257, 16000, 20, 4000)  # HTK, DC row 0
  log_mel = ln(mel + 1e-6)
  mfcc = dct2(log_mel) * rsqrt(2*40), first 10 coefficients
  int8 feature = (int8)(mfcc / input_scale + input_zp)   # trunc cast, per
                                                         # eval_quantized_model.py
"""

import hashlib
import io
import math
import os
import struct
import sys
import tarfile
import wave

import numpy as np

from tflite_reader import Model

HERE = os.path.dirname(os.path.abspath(__file__))
CACHE = os.path.join(HERE, "cache")
DATA = os.path.normpath(os.path.join(HERE, "..", "data"))

MODEL_FILE = os.path.join(CACHE, "kws_ref_model.tflite")
TARBALL = os.path.join(CACHE, "speech_commands_test_set_v0.02.tar.gz")

TINY_COMMIT = "4addd0fa08d216e20637637874e084895f289da4"

# TFDS 'speech_commands' label order (get_dataset.py word_labels order).
LABELS = ["down", "go", "left", "no", "off", "on", "right", "stop", "up",
          "yes", "_silence_", "_unknown_"]

# Utterance selection: (class dir, index into sorted wav list of that dir).
# Index 0 unless a later pipeline check justified a documented swap.
UTTERANCE_PICKS = [("yes", 0), ("no", 0), ("stop", 0), ("go", 0)]

# MFCC pipeline constants (pinned from kws_util.py defaults + get_dataset.py)
SAMPLE_RATE = 16000
CLIP_SAMPLES = 16000
FRAME_LEN = 480          # 30 ms
FRAME_STRIDE = 320       # 20 ms
NUM_FRAMES = 49
FFT_N = 512
NUM_BINS = FFT_N // 2 + 1
MEL_BINS = 40
MEL_LOW_HZ = 20.0
MEL_HIGH_HZ = 4000.0
NUM_MFCC = 10
LOG_EPS = 1e-6


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def rnd(x):
    """Deterministic round-half-up (symmetric enough for table generation)."""
    return int(math.floor(x + 0.5))


def q15(x):
    return max(-32768, min(32767, rnd(x * 32768.0)))


# ----------------------------------------------------------------------------
# TFLite -> layer descriptors
# ----------------------------------------------------------------------------

def quantize_multiplier(double_multiplier):
    """TFLite QuantizeMultiplier: value = q * 2^shift, q in [2^30, 2^31)."""
    if double_multiplier == 0.0:
        return 0, 0
    m, shift = math.frexp(double_multiplier)
    q = rnd(m * (1 << 31))
    if q == (1 << 31):
        q //= 2
        shift += 1
    assert (1 << 30) <= q < (1 << 31)
    return q, shift


def same_padding(in_sz, k, stride):
    out = (in_sz + stride - 1) // stride
    total = max((out - 1) * stride + k - in_sz, 0)
    return out, total // 2  # pad_before; TF puts the extra cell after


def tensor_i8(t):
    return np.frombuffer(t.data, dtype=np.int8).reshape(t.shape)


def tensor_i32(t):
    return np.frombuffer(t.data, dtype=np.int32).reshape(t.shape)


def extract_layers(model):
    """Walk the op graph, return descriptors for the C inference code."""
    layers = []
    pool = None
    fc = None
    for op in model.operators:
        if op.name in ("CONV_2D", "DEPTHWISE_CONV_2D"):
            tin = model.tensors[op.inputs[0]]
            tw = model.tensors[op.inputs[1]]
            tb = model.tensors[op.inputs[2]]
            tout = model.tensors[op.outputs[0]]
            _, in_h, in_w, in_c = tin.shape
            _, out_h, out_w, out_c = tout.shape
            if op.name == "CONV_2D":
                oc, kh, kw, ic = tw.shape
                assert tw.quantized_dimension == 0
            else:
                _, kh, kw, oc = tw.shape
                assert op.options["depth_multiplier"] == 1
                # this converter left quantized_dimension=0, but the 64 scales
                # can only be the channel dim (all other dims are 1 or 3)
                assert len(tw.scale) == oc
            assert op.options["padding"] == "SAME"
            assert op.options["activation"] == "RELU"
            sh, sw = op.options["stride_h"], op.options["stride_w"]
            oh, pad_t = same_padding(in_h, kh, sh)
            ow, pad_l = same_padding(in_w, kw, sw)
            assert (oh, ow) == (out_h, out_w)
            in_scale = tin.scale[0]
            out_scale = tout.scale[0]
            mults, shifts = [], []
            for ws in tw.scale:
                q, s = quantize_multiplier(in_scale * ws / out_scale)
                mults.append(q)
                shifts.append(s)
            out_zp = tout.zero_point[0]
            layers.append({
                "kind": "conv" if op.name == "CONV_2D" else "dw",
                "in_h": in_h, "in_w": in_w, "in_c": in_c,
                "out_h": out_h, "out_w": out_w, "out_c": out_c,
                "k_h": kh, "k_w": kw, "stride_h": sh, "stride_w": sw,
                "pad_t": pad_t, "pad_l": pad_l,
                "weights": tensor_i8(tw), "bias": tensor_i32(tb),
                "mult": mults, "shift": shifts,
                "in_zp": tin.zero_point[0], "out_zp": out_zp,
                "act_min": max(-128, out_zp), "act_max": 127,  # fused RELU
                "in_scale": in_scale, "out_scale": out_scale,
            })
        elif op.name == "AVERAGE_POOL_2D":
            tin = model.tensors[op.inputs[0]]
            tout = model.tensors[op.outputs[0]]
            assert op.options["padding"] == "VALID"
            assert op.options["activation"] == "NONE"
            assert abs(tin.scale[0] - tout.scale[0]) < 1e-9
            assert tin.zero_point[0] == tout.zero_point[0]
            pool = {
                "in_h": tin.shape[1], "in_w": tin.shape[2], "ch": tin.shape[3],
                "filter_h": op.options["filter_h"], "filter_w": op.options["filter_w"],
            }
        elif op.name == "FULLY_CONNECTED":
            tin = model.tensors[op.inputs[0]]
            tw = model.tensors[op.inputs[1]]
            tb = model.tensors[op.inputs[2]]
            tout = model.tensors[op.outputs[0]]
            assert op.options["activation"] == "NONE"
            assert len(tw.scale) == 1
            q, s = quantize_multiplier(tin.scale[0] * tw.scale[0] / tout.scale[0])
            fc = {
                "in_n": tw.shape[1], "out_n": tw.shape[0],
                "weights": tensor_i8(tw), "bias": tensor_i32(tb),
                "mult": q, "shift": s,
                "in_zp": tin.zero_point[0], "out_zp": tout.zero_point[0],
            }
        elif op.name in ("RESHAPE", "SOFTMAX"):
            pass  # reshape is a no-op on flat memory; argmax skips softmax
        else:
            raise RuntimeError("unexpected op " + op.name)
    return layers, pool, fc


# ----------------------------------------------------------------------------
# Float-reference MFCC (numpy port of tf.signal, see module docstring)
# ----------------------------------------------------------------------------

def hann_periodic(n):
    return 0.5 - 0.5 * np.cos(2.0 * np.pi * np.arange(n) / n)


def hertz_to_mel(f):
    return 1127.0 * np.log(1.0 + np.asarray(f, dtype=np.float64) / 700.0)


def mel_weight_matrix():
    """tf.signal.linear_to_mel_weight_matrix(40, 257, 16000, 20, 4000)."""
    linear_freqs = np.linspace(0.0, SAMPLE_RATE / 2.0, NUM_BINS)[1:]  # DC dropped
    spec_mel = hertz_to_mel(linear_freqs)[:, np.newaxis]
    edges = np.linspace(hertz_to_mel(MEL_LOW_HZ), hertz_to_mel(MEL_HIGH_HZ),
                        MEL_BINS + 2)
    lower, center, upper = edges[:-2], edges[1:-1], edges[2:]
    lower_slopes = (spec_mel - lower) / (center - lower)
    upper_slopes = (upper - spec_mel) / (upper - center)
    w = np.maximum(0.0, np.minimum(lower_slopes, upper_slopes))
    return np.vstack([np.zeros((1, MEL_BINS)), w])  # [257, 40]


def dct_matrix_exact():
    """Rows k=0..9 of: dct2 (unnormalized, scipy convention) * rsqrt(2*40)."""
    n = np.arange(MEL_BINS)
    k = np.arange(NUM_MFCC)[:, np.newaxis]
    dct2 = 2.0 * np.cos(np.pi * k * (2 * n + 1) / (2.0 * MEL_BINS))
    return dct2 / math.sqrt(2.0 * MEL_BINS)  # [10, 40]


def ref_features_float(pcm_i16, n_samples):
    """Float MFCC features [49][10] for one utterance (numpy, float64)."""
    x = pcm_i16.astype(np.float64)
    m = np.max(x[:n_samples])
    x = x / m
    win = hann_periodic(FRAME_LEN)
    melw = mel_weight_matrix()
    dctm = dct_matrix_exact()
    feats = np.zeros((NUM_FRAMES, NUM_MFCC))
    for f in range(NUM_FRAMES):
        frame = x[f * FRAME_STRIDE : f * FRAME_STRIDE + FRAME_LEN] * win
        spec = np.abs(np.fft.rfft(frame, FFT_N))
        mel = spec @ melw
        logmel = np.log(mel + LOG_EPS)
        feats[f] = dctm @ logmel
    return feats


# ----------------------------------------------------------------------------
# C emission helpers
# ----------------------------------------------------------------------------

def c_array(rows, per_line=12):
    vals = [str(v) for v in rows]
    lines = []
    for i in range(0, len(vals), per_line):
        lines.append("    " + ", ".join(vals[i : i + per_line]) + ",")
    return "\n".join(lines)


def gen_header(fname, extra=""):
    return (
        "/* %s — GENERATED by host/export_data.py; do not edit.\n"
        " *\n"
        " * Source: mlcommons/tiny @ %s\n"
        " *   kws_ref_model.tflite sha256 %s\n"
        " *   speech_commands_test_set_v0.02.tar.gz sha256 %s\n"
        " *%s Regenerate: host/.venv/bin/python host/export_data.py\n"
        " */\n"
    ) % (fname, TINY_COMMIT, sha256(MODEL_FILE),
         sha256(TARBALL) if os.path.exists(TARBALL) else "(absent)",
         extra + "\n *" if extra else "")


# ----------------------------------------------------------------------------
# Utterances
# ----------------------------------------------------------------------------

def load_utterances():
    """Extract the picked wavs from the tarball -> list of dicts."""
    utts = []
    with tarfile.open(TARBALL, "r:gz") as tar:
        names = tar.getnames()
        for cls, idx in UTTERANCE_PICKS:
            prefix = "./%s/" % cls
            wavs = sorted(n for n in names if n.startswith(prefix) and n.endswith(".wav"))
            name = wavs[idx]
            raw = tar.extractfile(name).read()
            with wave.open(io.BytesIO(raw)) as w:
                assert w.getnchannels() == 1 and w.getsampwidth() == 2
                assert w.getframerate() == SAMPLE_RATE
                n = w.getnframes()
                pcm = np.frombuffer(w.readframes(n), dtype=np.int16)
            assert n <= CLIP_SAMPLES
            assert int(pcm.max()) > 0, "peak-normalization needs a positive peak"
            padded = np.zeros(CLIP_SAMPLES, dtype=np.int16)
            padded[:n] = pcm
            utts.append({
                "cls": cls, "label": LABELS.index(cls), "file": name[2:],
                "n_samples": n, "pcm": padded,
                "sha256": hashlib.sha256(raw).hexdigest(),
            })
    return utts


# ----------------------------------------------------------------------------
# Emitters
# ----------------------------------------------------------------------------

def emit_model_header(model, layers, pool, fc, out):
    tin = model.tensors[model.inputs[0]]
    in_scale = tin.scale[0]
    in_zp = tin.zero_point[0]

    inv_scale_q16 = rnd((1 << 16) / in_scale)
    lines = [gen_header("kws_model.h")]
    lines.append("#ifndef KWS_MODEL_H")
    lines.append("#define KWS_MODEL_H")
    lines.append("")
    lines.append("#include <stdint.h>")
    lines.append('#include "../src/dscnn.h"')
    lines.append("")
    lines.append("/* ---- MFCC pipeline (get_dataset.py, feature_type=mfcc) ---- */")
    lines.append("#define KWS_SAMPLE_RATE_HZ %d" % SAMPLE_RATE)
    lines.append("#define KWS_AUDIO_SAMPLES  %d" % CLIP_SAMPLES)
    lines.append("#define KWS_FRAME_LEN      %d   /* 30 ms */" % FRAME_LEN)
    lines.append("#define KWS_FRAME_STRIDE   %d   /* 20 ms */" % FRAME_STRIDE)
    lines.append("#define KWS_NUM_FRAMES     %d" % NUM_FRAMES)
    lines.append("#define KWS_FFT_N          %d" % FFT_N)
    lines.append("#define KWS_FFT_LOG2N      %d" % int(math.log2(FFT_N)))
    lines.append("#define KWS_NUM_BINS       %d" % NUM_BINS)
    lines.append("#define KWS_MEL_BINS       %d" % MEL_BINS)
    lines.append("#define KWS_NUM_MFCC       %d" % NUM_MFCC)
    lines.append("")
    lines.append("/* ln(2) in Q16 */")
    lines.append("#define KWS_LN2_Q16        %d" % rnd(math.log(2.0) * 65536))
    lines.append("/* mel-domain epsilon: ofs_int = (peak * KWS_MEL_EPS_Q24) >> 24")
    lines.append(" * = peak * 1e-6 * 2^14  (mel_int units are 2^14 * TF units) */")
    lines.append("#define KWS_MEL_EPS_Q24    %d" % rnd(LOG_EPS * (1 << 14) * (1 << 24)))
    lines.append("/* log2(mel_int / mel_tf) = 14: subtract 14*ln2 from ln(mel_int) */")
    lines.append("#define KWS_MEL_INT_LOG2   14")
    lines.append("/* ln(1e-6) in Q16 (log-mel value of an all-zero mel bin) */")
    lines.append("#define KWS_LOG_EPS_Q16    (%d)" % rnd(math.log(LOG_EPS) * 65536))
    lines.append("")
    lines.append("/* ---- model input quantization: q = trunc(mfcc/scale) + zp ---- */")
    lines.append("/* input tensor: scale %.9g, zero_point %d */" % (in_scale, in_zp))
    lines.append("#define KWS_FEAT_INV_SCALE_Q16 %d" % inv_scale_q16)
    lines.append("#define KWS_FEAT_ZP        %d" % in_zp)
    lines.append("")
    lines.append("/* ---- DS-CNN layer stack ---- */")
    lines.append("#define KWS_NUM_CONV_LAYERS %d" % len(layers))
    lines.append("#define KWS_NUM_CLASSES    %d" % fc["out_n"])
    lines.append("#define KWS_ACT_H          %d" % layers[0]["out_h"])
    lines.append("#define KWS_ACT_W          %d" % layers[0]["out_w"])
    lines.append("#define KWS_ACT_C          %d" % layers[0]["out_c"])
    lines.append("#define KWS_POOL_H         %d" % pool["filter_h"])
    lines.append("#define KWS_POOL_W         %d" % pool["filter_w"])
    lines.append("#define KWS_POOL_DIV       %d" % (pool["filter_h"] * pool["filter_w"]))
    lines.append("#define KWS_FC_IN          %d" % fc["in_n"])
    lines.append("")
    lines.append("extern const kws_conv_layer_t kws_conv_layers[KWS_NUM_CONV_LAYERS];")
    lines.append("extern const kws_fc_layer_t kws_fc_layer;")
    lines.append("")
    lines.append("/* ---- MFCC fixed-point tables (mfcc_tables.c) ---- */")
    lines.append("extern const int16_t kws_hann_q14[KWS_FRAME_LEN];")
    lines.append("extern const uint16_t kws_bitrev[KWS_FFT_N];")
    lines.append("extern const int16_t kws_twid_cos_q15[KWS_FFT_N / 2];")
    lines.append("extern const int16_t kws_twid_sin_q15[KWS_FFT_N / 2];")
    lines.append("extern const uint16_t kws_mel_first[KWS_MEL_BINS];")
    lines.append("extern const uint16_t kws_mel_len[KWS_MEL_BINS];")
    lines.append("extern const uint16_t kws_mel_off[KWS_MEL_BINS];")
    lines.append("extern const int16_t kws_mel_w_q15[];")
    lines.append("extern const int16_t kws_dct_q15[KWS_NUM_MFCC][KWS_MEL_BINS];")
    lines.append("extern const int32_t kws_lnlut_q16[257];")
    lines.append("")
    lines.append("/* ---- utterances (utterances.c) ---- */")
    lines.append("#define KWS_NUM_UTTERANCES %d" % len(UTTERANCE_PICKS))
    lines.append("typedef struct {")
    lines.append("    const int16_t *pcm;      /* KWS_AUDIO_SAMPLES, zero-padded */")
    lines.append("    int32_t n_samples;       /* original length (peak-norm range) */")
    lines.append("    int32_t label;           /* TFDS speech_commands label index */")
    lines.append("    const char *name;")
    lines.append("} kws_utterance_t;")
    lines.append("extern const kws_utterance_t kws_utterances[KWS_NUM_UTTERANCES];")
    lines.append("")
    lines.append("#endif /* KWS_MODEL_H */")
    with open(out, "w") as f:
        f.write("\n".join(lines) + "\n")


def emit_weights(layers, fc, out):
    parts = [gen_header("weights.c")]
    parts.append('#include "kws_model.h"\n')
    descs = []
    for i, L in enumerate(layers):
        tag = "l%d_%s" % (i, L["kind"])
        parts.append("static const int8_t %s_w[%d] __attribute__((aligned(8))) = {\n%s\n};\n"
                     % (tag, L["weights"].size, c_array(L["weights"].flatten(), 16)))
        parts.append("static const int32_t %s_b[%d] = {\n%s\n};\n"
                     % (tag, L["bias"].size, c_array(L["bias"], 8)))
        parts.append("static const int32_t %s_m[%d] = {\n%s\n};\n"
                     % (tag, len(L["mult"]), c_array(L["mult"], 8)))
        parts.append("static const int8_t %s_s[%d] = {\n%s\n};\n"
                     % (tag, len(L["shift"]), c_array(L["shift"], 16)))
        descs.append(
            "    { %d, /* %s */\n"
            "      %d, %d, %d, %d, %d, %d,\n"
            "      %d, %d, %d, %d, %d, %d,\n"
            "      %s_w, %s_b, %s_m, %s_s,\n"
            "      %d, %d, %d, %d },"
            % (1 if L["kind"] == "dw" else 0, tag,
               L["in_h"], L["in_w"], L["in_c"], L["out_h"], L["out_w"], L["out_c"],
               L["k_h"], L["k_w"], L["stride_h"], L["stride_w"], L["pad_t"], L["pad_l"],
               tag, tag, tag, tag,
               L["in_zp"], L["out_zp"], L["act_min"], L["act_max"]))
    parts.append("const kws_conv_layer_t kws_conv_layers[KWS_NUM_CONV_LAYERS] = {\n"
                 + "\n".join(descs) + "\n};\n")
    parts.append("static const int8_t fc_w[%d] __attribute__((aligned(8))) = {\n%s\n};\n"
                 % (fc["weights"].size, c_array(fc["weights"].flatten(), 16)))
    parts.append("static const int32_t fc_b[%d] = {\n%s\n};\n"
                 % (fc["bias"].size, c_array(fc["bias"], 8)))
    parts.append("const kws_fc_layer_t kws_fc_layer = {\n"
                 "    fc_w, fc_b, %d, %d, %d, %d\n};\n"
                 % (fc["mult"], fc["shift"], fc["in_zp"], fc["out_zp"]))
    with open(out, "w") as f:
        f.write("\n".join(parts))


def emit_mfcc_tables(out):
    win = hann_periodic(FRAME_LEN)
    hann_q14 = [rnd(w * (1 << 14)) for w in win]

    bitrev = []
    log2n = int(math.log2(FFT_N))
    for i in range(FFT_N):
        r = 0
        for b in range(log2n):
            r |= ((i >> b) & 1) << (log2n - 1 - b)
        bitrev.append(r)

    tw_cos = [q15(math.cos(2.0 * math.pi * k / FFT_N)) for k in range(FFT_N // 2)]
    tw_sin = [q15(math.sin(2.0 * math.pi * k / FFT_N)) for k in range(FFT_N // 2)]

    melw = mel_weight_matrix()  # [257, 40]
    first, length, off, flat = [], [], [], []
    for b in range(MEL_BINS):
        col = melw[:, b]
        nz = np.nonzero(col)[0]
        assert len(nz) > 0 and nz[-1] - nz[0] + 1 == len(nz), "mel col not contiguous"
        first.append(int(nz[0]))
        length.append(len(nz))
        off.append(len(flat))
        flat.extend(q15(v) for v in col[nz])

    dctm = dct_matrix_exact()
    dct_rows = []
    for k in range(NUM_MFCC):
        dct_rows.append("    {\n    %s\n    }," % c_array([q15(v) for v in dctm[k]], 10))

    lnlut = [rnd(math.log(1.0 + i / 256.0) * 65536) for i in range(257)]

    parts = [gen_header("mfcc_tables.c")]
    parts.append('#include "kws_model.h"\n')
    parts.append("/* hann periodic window, Q14 */")
    parts.append("const int16_t kws_hann_q14[KWS_FRAME_LEN] __attribute__((aligned(8))) = {\n%s\n};\n" % c_array(hann_q14))
    parts.append("const uint16_t kws_bitrev[KWS_FFT_N] = {\n%s\n};\n" % c_array(bitrev, 16))
    parts.append("/* twiddles W_N^k = cos - i*sin, Q15 */")
    parts.append("const int16_t kws_twid_cos_q15[KWS_FFT_N / 2] __attribute__((aligned(8))) = {\n%s\n};\n" % c_array(tw_cos))
    parts.append("const int16_t kws_twid_sin_q15[KWS_FFT_N / 2] __attribute__((aligned(8))) = {\n%s\n};\n" % c_array(tw_sin))
    parts.append("/* mel filterbank: per bin a contiguous run of Q15 weights over fft bins */")
    parts.append("const uint16_t kws_mel_first[KWS_MEL_BINS] = {\n%s\n};\n" % c_array(first))
    parts.append("const uint16_t kws_mel_len[KWS_MEL_BINS] = {\n%s\n};\n" % c_array(length))
    parts.append("const uint16_t kws_mel_off[KWS_MEL_BINS] = {\n%s\n};\n" % c_array(off))
    parts.append("const int16_t kws_mel_w_q15[%d] __attribute__((aligned(8))) = {\n%s\n};\n" % (len(flat), c_array(flat)))
    parts.append("/* rows k=0..9 of dct2 * rsqrt(2*40), Q15 */")
    parts.append("const int16_t kws_dct_q15[KWS_NUM_MFCC][KWS_MEL_BINS] __attribute__((aligned(8))) = {\n%s\n};\n"
                 % "\n".join(dct_rows))
    parts.append("/* ln(1 + i/256) in Q16, 257 entries (interp LUT) */")
    parts.append("const int32_t kws_lnlut_q16[257] = {\n%s\n};\n" % c_array(lnlut, 8))
    with open(out, "w") as f:
        f.write("\n".join(parts))


def emit_utterances(utts, out):
    extra = "".join("\n *   %s sha256 %s" % (u["file"], u["sha256"]) for u in utts)
    parts = [gen_header("utterances.c", extra=extra)]
    parts.append('#include "kws_model.h"\n')
    refs = []
    for i, u in enumerate(utts):
        parts.append("/* %s: %d samples, label %d (%s) */" % (u["file"], u["n_samples"],
                                                              u["label"], u["cls"]))
        parts.append("static const int16_t u%d_pcm[KWS_AUDIO_SAMPLES] __attribute__((aligned(8))) = {\n%s\n};\n"
                     % (i, c_array(u["pcm"], 16)))
        refs.append('    { u%d_pcm, %d, %d, "%s" },' % (i, u["n_samples"], u["label"], u["file"]))
    parts.append("const kws_utterance_t kws_utterances[KWS_NUM_UTTERANCES] = {\n"
                 + "\n".join(refs) + "\n};\n")
    with open(out, "w") as f:
        f.write("\n".join(parts))


def emit_ref_feats(model, utts, out):
    """Diagnostic: int8 features from the float reference pipeline."""
    tin = model.tensors[model.inputs[0]]
    scale, zp = tin.scale[0], tin.zero_point[0]
    blobs = []
    for u in utts:
        f = ref_features_float(u["pcm"], u["n_samples"])
        q = f / scale + zp
        if q.min() < -128.5 or q.max() > 127.5:
            print("WARNING: %s: float-ref features leave int8 range (%.2f..%.2f)"
                  % (u["file"], q.min(), q.max()))
        qi = np.clip(np.trunc(q), -128, 127).astype(np.int8)
        blobs.append(qi.tobytes())
    with open(out, "wb") as f:
        for b in blobs:
            f.write(b)
    print("float-ref int8 features -> %s (%d x %d bytes)"
          % (out, len(blobs), len(blobs[0])))


def main():
    model = Model(MODEL_FILE)
    layers, pool, fc = extract_layers(model)
    print("layers: %s + pool %dx%d + fc %d->%d"
          % (", ".join("%s %dx%dx%d" % (L["kind"], L["out_h"], L["out_w"], L["out_c"])
                       for L in layers),
             pool["filter_h"], pool["filter_w"], fc["in_n"], fc["out_n"]))
    utts = load_utterances()
    for u in utts:
        print("utterance: %-24s n=%5d label=%d (%s)" % (u["file"], u["n_samples"],
                                                        u["label"], u["cls"]))
    os.makedirs(DATA, exist_ok=True)
    emit_model_header(model, layers, pool, fc, os.path.join(DATA, "kws_model.h"))
    emit_weights(layers, fc, os.path.join(DATA, "weights.c"))
    emit_mfcc_tables(os.path.join(DATA, "mfcc_tables.c"))
    emit_utterances(utts, os.path.join(DATA, "utterances.c"))
    emit_ref_feats(model, utts, os.path.join(CACHE, "ref_feats.bin"))
    print("data/ regenerated.")


if __name__ == "__main__":
    main()
