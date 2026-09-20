#!/usr/bin/env python3
"""Generate the frozen Q15 coefficient tables for the Audio benchmark.

Stdlib only. This is the ONE place the filter design lives (data/README.md):
float math is used to design the EQ sections, the polyphase resampler bank and
the limiter constants, then everything is quantized here and never touched
again. The acceptance oracle is the scalar fixed-point C, not this design.

Fixed-point contracts frozen here (mirrored by src/eq.c, resampler.c,
limiter.c and the target intrinsics — see those files):

  EQ (per section, per sample; states int16 Q15):
    term(c, s) = (c * s + 2^14) >> 15        arithmetic shift, int32 — exactly
                                             a draft-P mqracc.hXY accumulate
    acc = term(b0,x0)+term(b1,x1)+term(b2,x2)+term(na1,y1)+term(na2,y2)
    y0  = sat16(acc << post_shift)
    Coefficients are stored in Q(15 - post_shift); na1/na2 are pre-negated so
    the chain is add-only. post_shift is minimal so all five fit int16.

  Resampler (per output sample; 2:3 rational, phase A = prototype taps 0,2,..,
  phase B = 1,3,..; taps Q15):
    acc = sum_k h[k] * x[n0 - k]             int32, provably wrap-free because
                                             sum_k |h[k]| < 2^16 is asserted
    y   = sat16((acc + 2^14) >> 15)          draft-P nclipr / pnclipr.hs shape

  Limiter (per sample; env/gain int32 in [0, 32767]):
    a    = min(32767, |x|)
    env += ((a - env) * alpha + 2^14) >> 15  alpha = attack if a > env else rel
    g    = lut[env >> 10] + (((lut[(env >> 10) + 1] - lut[env >> 10])
                              * (env & 1023)) >> 10)
    gain += ((g - gain) * alpha_gain + 2^14) >> 15
    y    = (int16)((x * gain + 2^14) >> 15)  exactly pmulqr.h; in-range because
                                             0 <= gain <= 32767
"""

import argparse
import datetime
import math
import subprocess
import sys
from pathlib import Path

FS_IN = 48_000
FS_UP = 96_000            # the x2 upsampled grid the prototype FIR runs on
EQ_SECTIONS = 4
PHASES = 2
TAPS_PER_PHASE = 24
TAPS = PHASES * TAPS_PER_PHASE
LUT_SEGMENTS = 32

# --- EQ design: RBJ audio-EQ-cookbook biquads at 48 kHz ----------------------
# A conventional hearable voicing: rumble high-pass, low-mid mud cut, bass
# shelf, presence peak. Cut placed before the boosts to limit intermediate
# headroom loss; the soft limiter downstream catches what remains.

def rbj_highpass(f0, q):
    w0 = 2 * math.pi * f0 / FS_IN
    alpha = math.sin(w0) / (2 * q)
    cw = math.cos(w0)
    b = [(1 + cw) / 2, -(1 + cw), (1 + cw) / 2]
    a = [1 + alpha, -2 * cw, 1 - alpha]
    return b, a


def rbj_peaking(f0, q, gain_db):
    big_a = 10 ** (gain_db / 40)
    w0 = 2 * math.pi * f0 / FS_IN
    alpha = math.sin(w0) / (2 * q)
    cw = math.cos(w0)
    b = [1 + alpha * big_a, -2 * cw, 1 - alpha * big_a]
    a = [1 + alpha / big_a, -2 * cw, 1 - alpha / big_a]
    return b, a


def rbj_lowshelf(f0, slope, gain_db):
    big_a = 10 ** (gain_db / 40)
    w0 = 2 * math.pi * f0 / FS_IN
    cw = math.cos(w0)
    alpha = math.sin(w0) / 2 * math.sqrt((big_a + 1 / big_a) * (1 / slope - 1) + 2)
    two_sqrt_a_alpha = 2 * math.sqrt(big_a) * alpha
    b = [big_a * ((big_a + 1) - (big_a - 1) * cw + two_sqrt_a_alpha),
         2 * big_a * ((big_a - 1) - (big_a + 1) * cw),
         big_a * ((big_a + 1) - (big_a - 1) * cw - two_sqrt_a_alpha)]
    a = [(big_a + 1) + (big_a - 1) * cw + two_sqrt_a_alpha,
         -2 * ((big_a - 1) + (big_a + 1) * cw),
         (big_a + 1) + (big_a - 1) * cw - two_sqrt_a_alpha]
    return b, a


# The rumble high-pass sits at 100 Hz, not lower: a 40 Hz section at 48 kHz
# puts the poles so close to z=1 that Q14 coefficient rounding pushes them
# OUTSIDE the unit circle (the selftest checks stability of the QUANTIZED
# feedback and rejected the 40 Hz design).
EQ_DESIGN = [
    ("high-pass 100 Hz Q=0.7071", rbj_highpass(100.0, math.sqrt(0.5))),
    ("peaking 400 Hz Q=0.9 -2.5 dB", rbj_peaking(400.0, 0.9, -2.5)),
    ("low-shelf 120 Hz S=0.9 +3 dB", rbj_lowshelf(120.0, 0.9, 3.0)),
    ("peaking 3 kHz Q=1.0 +3.5 dB", rbj_peaking(3000.0, 1.0, 3.5)),
]


def quantize_biquad(name, b, a):
    a0 = a[0]
    coefs = [b[0] / a0, b[1] / a0, b[2] / a0, -a[1] / a0, -a[2] / a0]
    post_shift = 0
    while max(abs(c) for c in coefs) * 2 ** (15 - post_shift) > 32767:
        post_shift += 1
    scale = 2 ** (15 - post_shift)
    q = [round(c * scale) for c in coefs]
    assert all(-32768 <= c <= 32767 for c in q), (name, q)
    assert post_shift <= 3, (name, post_shift)
    return q, post_shift


# --- Resampler design: Kaiser-windowed sinc prototype on the 96 kHz grid -----
# Upsample by 2 (gain 2 folded into the prototype), lowpass, decimate by 3.
# 48 taps split into two 24-tap phases: even output samples use prototype taps
# 0,2,4,.. (phase A), odd ones taps 1,3,5,.. (phase B) — see src/resampler.c
# for the index derivation.

KAISER_BETA = 8.0
CUTOFF_HZ = 14_700        # on the 96 kHz grid; ~ -6 dB point of the prototype


def bessel_i0(x):
    total, term, k = 1.0, 1.0, 0
    while True:
        k += 1
        term *= (x / 2) ** 2 / (k * k)
        total += term
        if term < 1e-18 * total:
            return total


def design_prototype():
    fc = CUTOFF_HZ / FS_UP
    center = (TAPS - 1) / 2
    denom = bessel_i0(KAISER_BETA)
    h = []
    for j in range(TAPS):
        t = j - center
        sinc = 2 * fc if t == 0 else math.sin(2 * math.pi * fc * t) / (math.pi * t)
        r = 2 * t / (TAPS - 1)
        window = bessel_i0(KAISER_BETA * math.sqrt(1 - r * r)) / denom
        h.append(2.0 * sinc * window)          # x2: interpolation gain L
    return h


def quantize_resampler(h):
    phases = []
    for p in range(PHASES):
        taps = [round(h[2 * k + p] * 32768) for k in range(TAPS_PER_PHASE)]
        assert all(-32768 <= t <= 32767 for t in taps), taps
        abs_sum = sum(abs(t) for t in taps)
        # Wrap-free int32 accumulation proof: |acc| <= 32768 * abs_sum < 2^31.
        assert abs_sum < 65536, abs_sum
        phases.append((taps, abs_sum, sum(taps)))
    return phases


# --- Limiter design ----------------------------------------------------------
# Envelope time constants at the 32 kHz output rate; a soft-knee gain curve
# tabulated over the Q15 envelope with 32 linear segments. Below the knee the
# gain is unity; above it the curve approaches ceiling/env (constant output
# ceiling); a smoothstep blends the two across the knee.

ATTACK_MS = 1.0
RELEASE_MS = 80.0
GAIN_SMOOTH_MS = 0.5
FS_OUT = 32_000
# Knee/ceiling are tuned to the baked program material (input peak -7.9 dBFS,
# EQ output peak -6.8 dBFS): the envelope of the loud sections must cross the
# knee or the stage degenerates to a bit-exact pass-through (host stats mode
# showed exactly that for a 0.55/0.80/0.71 tuning).
KNEE_LO = 0.25            # envelope, full scale = 1.0
KNEE_HI = 0.38
CEILING = 0.33            # ~ -9.9 dBFS output ceiling in the hard region


def one_pole_alpha(ms):
    a = 1.0 - math.exp(-1.0 / (FS_OUT * ms / 1000.0))
    q = round(a * 32768)
    assert 1 <= q <= 32767, q
    return q


def limiter_gain(env):
    if env <= KNEE_LO:
        return 1.0
    hard = CEILING / env
    if env >= KNEE_HI:
        return min(1.0, hard)
    t = (env - KNEE_LO) / (KNEE_HI - KNEE_LO)
    blend = t * t * (3 - 2 * t)               # smoothstep
    return (1 - blend) * 1.0 + blend * min(1.0, CEILING / KNEE_HI)


def build_lut():
    lut = []
    for i in range(LUT_SEGMENTS + 1):
        env = i * 1024 / 32768.0
        g = min(32767, round(limiter_gain(env) * 32768))
        lut.append(g)
    assert all(lut[i + 1] <= lut[i] for i in range(LUT_SEGMENTS)), lut
    assert lut[0] == 32767 and lut[-1] > 0, lut
    return lut


# --- emission ----------------------------------------------------------------

def git_state(repo):
    try:
        rev = subprocess.run(["git", "-C", str(repo), "rev-parse", "--short", "HEAD"],
                             capture_output=True, text=True, check=True).stdout.strip()
        dirty = subprocess.run(["git", "-C", str(repo), "status", "--porcelain"],
                               capture_output=True, text=True, check=True).stdout
        return rev + ("+dirty" if dirty.strip() else "")
    except Exception:
        return "unknown"


def fmt_rows(values, per_row=12):
    rows = []
    for off in range(0, len(values), per_row):
        rows.append("    " + ", ".join(str(v) for v in values[off:off + per_row]) + ",")
    return "\n".join(rows)


def emit(out_dir, repo):
    eq = [(name, *quantize_biquad(name, b, a)) for name, (b, a) in EQ_DESIGN]
    proto = design_prototype()
    phases = quantize_resampler(proto)
    lut = build_lut()
    alphas = (one_pole_alpha(ATTACK_MS), one_pole_alpha(RELEASE_MS),
              one_pole_alpha(GAIN_SMOOTH_MS))

    stamp = (f"generator: host/gen_coeffs.py @ {git_state(repo)}, "
             f"{datetime.date.today().isoformat()}")

    header = f"""/* GENERATED by host/gen_coeffs.py; do not edit.
 * {stamp}
 */
#ifndef RVP_AUDIO_COEFFS_H
#define RVP_AUDIO_COEFFS_H

#include "audio.h"

extern const audio_biquad_coeff_t audio_eq_coeff[AUDIO_EQ_SECTIONS];
extern const int16_t audio_resamp_coeff[AUDIO_RESAMP_PHASES]
                                       [AUDIO_RESAMP_TAPS_PER_PHASE];
extern const audio_limiter_coeff_t audio_limiter_coeff;

#endif /* RVP_AUDIO_COEFFS_H */
"""

    eq_rows = []
    for name, q, ps in eq:
        eq_rows.append(f"    /* {name}; coeffs Q{15 - ps} */")
        eq_rows.append(f"    {{ {q[0]}, {q[1]}, {q[2]}, {q[3]}, {q[4]}, {ps}, 0 }},")
    phase_rows = []
    for p, (taps, abs_sum, dc) in enumerate(phases):
        phase_rows.append(f"    /* phase {'AB'[p]}: sum|h|={abs_sum} (<65536: "
                          f"int32 acc is wrap-free), DC={dc}/32768 */")
        phase_rows.append("    {\n" + fmt_rows(taps, 8) + "\n    },")

    source = f"""/* GENERATED by host/gen_coeffs.py; do not edit.
 * {stamp}
 * EQ: RBJ cookbook at 48 kHz — {"; ".join(name for name, _, _ in eq)}.
 * Resampler: 48-tap Kaiser(beta={KAISER_BETA}) sinc prototype, cutoff
 * {CUTOFF_HZ} Hz on the 96 kHz upsampled grid, interpolation gain 2 folded in.
 * Limiter: attack {ATTACK_MS} ms / release {RELEASE_MS} ms / gain smoothing
 * {GAIN_SMOOTH_MS} ms at 32 kHz; soft knee {KNEE_LO}..{KNEE_HI}, output
 * ceiling {CEILING} of full scale.
 * The fixed-point evaluation contracts these tables assume are documented in
 * the generator docstring and mirrored in src/eq.c, resampler.c, limiter.c.
 */
#include "audio_coeffs.h"

const audio_biquad_coeff_t audio_eq_coeff[AUDIO_EQ_SECTIONS] = {{
{chr(10).join(eq_rows)}
}};

const int16_t audio_resamp_coeff[AUDIO_RESAMP_PHASES]
                                [AUDIO_RESAMP_TAPS_PER_PHASE]
    __attribute__((aligned(8))) = {{
{chr(10).join(phase_rows)}
}};

const audio_limiter_coeff_t audio_limiter_coeff = {{
    {alphas[0]}, {alphas[1]}, {alphas[2]}, 0,
    {{
{fmt_rows(lut, 8)}
    }},
}};
"""

    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "audio_coeffs.h").write_text(header, encoding="utf-8")
    (out_dir / "audio_coeffs.c").write_text(source, encoding="utf-8")
    return eq, phases, lut, alphas


def selftest():
    # EQ: quantized coefficients must reproduce the float design closely and
    # every section must be stable (|poles| < 1 after quantization).
    for name, (b, a) in EQ_DESIGN:
        q, ps = quantize_biquad(name, b, a)
        scale = 2 ** (15 - ps)
        na1, na2 = q[3] / scale, q[4] / scale
        # poles of z^2 - na1 z - na2
        disc = complex(na1 * na1 + 4 * na2)
        r = max(abs((na1 + disc ** 0.5) / 2), abs((na1 - disc ** 0.5) / 2))
        assert r < 0.9995, (name, r)   # quantized poles need real margin
        for c_float, c_q in zip([b[0] / a[0], b[1] / a[0], b[2] / a[0],
                                 -a[1] / a[0], -a[2] / a[0]], q):
            assert abs(c_float - c_q / scale) <= 0.5 / scale + 1e-12, (name, c_float)
    # Resampler: phase DC gains near unity, stopband bound sane.
    proto = design_prototype()
    phases = quantize_resampler(proto)
    for taps, _, dc in phases:
        assert abs(dc - 32768) < 32768 * 0.02, dc
    # Prototype magnitude at 20 kHz on the 96 kHz grid (alias band) is small.
    w = 2 * math.pi * 20000 / FS_UP
    mag = abs(sum(h * complex(math.cos(-w * j), math.sin(-w * j))
                  for j, h in enumerate(proto))) / 2
    assert mag < 0.01, mag                     # < -40 dB
    # Limiter LUT: monotone, unity below the knee, ceiling shape above it.
    lut = build_lut()
    assert lut[int(KNEE_LO * 32)] == 32767     # last index still below the knee
    assert lut[32] == round(CEILING / 1.0 * 32768)
    print("gen_coeffs selftest: OK")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", type=Path,
                        default=Path(__file__).resolve().parents[1] / "data")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()
    repo = Path(__file__).resolve().parents[3]
    eq, phases, lut, alphas = emit(args.out_dir, repo)
    for name, q, ps in eq:
        print(f"eq: {name}: post_shift={ps} coeffs={q}")
    for p, (_, abs_sum, dc) in enumerate(phases):
        print(f"resamp phase {'AB'[p]}: sum|h|={abs_sum} dc={dc}")
    print(f"limiter: alphas={alphas} lut[0]={lut[0]} lut[32]={lut[32]}")
    print(f"wrote {args.out_dir}/audio_coeffs.{{h,c}}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
