#!/usr/bin/env python3
"""Manifest-driven draft-P instruction encoder for hand-written kernels.

Hand-written inline assembly and `.S` kernels cannot use P mnemonics: the
benchmark `-march` never contains `p`, so every P
operation is a raw `.word`. Typing those words by hand is error-prone. This module builds them from
`pgen/generated/instruction_manifest.yaml` instead and proves each one decodes
uniquely to the intended mnemonic against `pgen/generated/rvp_decode_rv32.tsv`.

Shared by the hand-written pair-destination kernels (`sw/dkernel`), so they
get the same encodings and the same checks from one place.

    from rvp_encode import Encoder
    enc = Encoder()
    enc.word("wmacc", rd_p=5, rs1="a6", rs2="a7")   -> 0x2b18259b

Registers may be given as ABI names or numbers; pair fields (`*_p`) take the
pair index p, meaning the register pair x[2p]:x[2p+1].
"""
import re
from pathlib import Path

import yaml

REPO = Path(__file__).resolve().parents[2]
MANIFEST = REPO / "pgen" / "generated" / "instruction_manifest.yaml"
DECODE = REPO / "pgen" / "generated" / "rvp_decode_rv32.tsv"

FIELD_RE = re.compile(r"^(\w+)\[(\d+):(\d+)\]$")

ABI = ("zero ra sp gp tp t0 t1 t2 s0 s1 a0 a1 a2 a3 a4 a5 a6 a7 "
       "s2 s3 s4 s5 s6 s7 s8 s9 s10 s11 t3 t4 t5 t6").split()
NUM = {name: i for i, name in enumerate(ABI)}
NUM["fp"] = 8

# Pairs a hand-written RV32 kernel may use as a destination: even-aligned and
# holding neither zero/ra/sp/gp/tp. p0 x0:x1, p1 x2:x3
# and p2 x4:x5 are excluded; p2's odd half t0 is still fine as a scalar.
USABLE_PAIRS = {3: "t1:t2", 4: "s0:s1", 5: "a0:a1", 6: "a2:a3", 7: "a4:a5",
                8: "a6:a7", 9: "s2:s3", 10: "s4:s5", 11: "s6:s7", 12: "s8:s9",
                13: "s10:s11", 14: "t3:t4", 15: "t5:t6"}


def reg(v):
    """ABI name or number -> register number."""
    if isinstance(v, str):
        if v not in NUM:
            raise KeyError(f"unknown register {v!r}")
        return NUM[v]
    if not 0 <= v < 32:
        raise ValueError(f"register out of range: {v}")
    return v


class Encoder:
    def __init__(self):
        ins = yaml.safe_load(MANIFEST.read_text())["instructions"]
        self.ops = {o["mnemonic"]: o for o in ins}
        self.decode = []
        for line in DECODE.read_text().splitlines():
            if not line or line.startswith(("#", "symbol\t")):
                continue
            f = line.split("\t")
            self.decode.append((f[1], int(f[4], 16), int(f[5], 16)))

    def word(self, mnemonic, **operands):
        """Encode one RV32 draft-P instruction; assert a unique decode."""
        op = self.ops[mnemonic]
        assert op["rv32"], f"{mnemonic} is not an RV32 instruction"
        enc = op["encodings"][0]
        fields = [f.strip() for f in enc["fields"].split(",")]
        names = {FIELD_RE.fullmatch(f).group(1) for f in fields}
        assert names == set(operands), \
            f"{mnemonic} takes {sorted(names)}, got {sorted(operands)}"

        word = enc["match"]
        for f in fields:
            name, hi, lo = FIELD_RE.fullmatch(f).groups()
            hi, lo = int(hi), int(lo)
            val = operands[name]
            if name.endswith("_p"):
                assert val in USABLE_PAIRS, f"pair p{val} is not usable by hand"
            else:
                val = reg(val)
            assert 0 <= val < (1 << (hi - lo + 1)), (mnemonic, name, val)
            assert (val << lo) & enc["mask"] == 0, (mnemonic, name)
            word |= val << lo
            # Read the field straight back out of the emitted word.
            assert (word >> lo) & ((1 << (hi - lo + 1)) - 1) == val

        assert word & enc["mask"] == enc["match"]
        hits = [m for m, mask, match in self.decode if word & mask == match]
        assert hits == [mnemonic], (mnemonic, hex(word), hits)
        return word

    @staticmethod
    def pair_regs(p):
        """The two register numbers of pair p."""
        assert p in USABLE_PAIRS, p
        return 2 * p, 2 * p + 1
