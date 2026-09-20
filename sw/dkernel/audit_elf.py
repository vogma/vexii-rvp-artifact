#!/usr/bin/env python3
"""Audit a built dkernel ELF against the manifest and the variant's contract.

Required for a hand-written pair-destination kernel:
distinct pair destinations generated from the manifest, a whole-ELF inventory
showing the intended mnemonic counts and no other pair encodings, and a
disassembly inspected for spills and residual `mv`s. This does all of it and
prints the per-variant tap-loop shape that the cycle numbers are read against.

    python3 sw/dkernel/audit_elf.py --variant split4 --elf <built ELF>
"""
import argparse
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "sw" / "common"))

from rvp_encode import Encoder, FIELD_RE, ABI  # noqa: E402

# variant -> (accumulator pairs in issue order, static wmacc count in fir_q31)
CONTRACT = {
    "k1":      ([5], 1),
    "unroll4": ([5, 5, 5, 5], 4),
    "split2":  ([5, 6, 5, 6], 4),
    "split4":  ([5, 6, 7, 8], 4),
    "tile3":   ([5, 6, 7] * 5, 15),
}


def disassemble(elf, objdump):
    out = subprocess.run([objdump, "-d", str(elf)], check=True,
                         capture_output=True, text=True).stdout
    insns, func = [], None
    for line in out.splitlines():
        m = re.match(r"^([0-9a-f]+) <(\S+)>:", line)
        if m:
            func = m.group(2)
            continue
        m = re.match(r"\s*([0-9a-f]+):\s+([0-9a-f]{4,8})\s+(.+)", line)
        if m:
            insns.append((int(m[1], 16), int(m[2], 16), m[3].split("#")[0].strip(), func))
    return insns


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--variant", required=True, choices=sorted(CONTRACT))
    ap.add_argument("--elf", required=True, type=Path)
    ap.add_argument("--objdump", default="riscv-none-elf-objdump")
    args = ap.parse_args()

    enc = Encoder()
    pairs_expected, n_expected = CONTRACT[args.variant]
    insns = disassemble(args.elf, args.objdump)

    # 1. Whole-ELF P inventory: every draft-P word, wherever it sits.
    inventory, pwords = Counter(), []
    for addr, word, text, func in insns:
        hits = [mn for mn, mask, match in enc.decode if word & mask == match]
        assert len(hits) <= 1, (hex(word), hits)
        if hits:
            inventory[hits[0]] += 1
            pwords.append((addr, word, hits[0], func))
    assert set(inventory) == {"wmacc"}, f"unexpected P mnemonics: {sorted(inventory)}"
    assert inventory["wmacc"] == n_expected, \
        f"expected {n_expected} wmacc in the image, found {inventory['wmacc']}"
    assert {f for _, _, _, f in pwords} == {"fir_q31"}, \
        "P words outside fir_q31: " + str({f for _, _, _, f in pwords})
    print(f"PASS whole-ELF inventory: {inventory['wmacc']} wmacc, no other P encodings")

    # 2. Every word re-encodes from the manifest with the operands it claims.
    fields = enc.ops["wmacc"]["encodings"][0]["fields"]
    seen_pairs = []
    for addr, word, _, _ in pwords:
        vals = {}
        for f in fields.split(","):
            m = FIELD_RE.fullmatch(f.strip())
            name, hi, lo = m.group(1), int(m.group(2)), int(m.group(3))
            vals[name] = (word >> lo) & ((1 << (hi - lo + 1)) - 1)
        assert enc.word("wmacc", **vals) == word, hex(word)
        rd_p, rs1, rs2 = vals["rd_p"], vals["rs1"], vals["rs2"]
        # A scalar source must never alias either half of its own destination.
        assert rs1 not in (2 * rd_p, 2 * rd_p + 1), (hex(addr), "rs1 aliases rd_p")
        assert rs2 not in (2 * rd_p, 2 * rd_p + 1), (hex(addr), "rs2 aliases rd_p")
        seen_pairs.append(rd_p)
        print(f"  {addr:#010x}  {word:#010x}  wmacc p{rd_p} "
              f"({ABI[2 * rd_p]}:{ABI[2 * rd_p + 1]}), {ABI[rs1]}, {ABI[rs2]}")
    assert seen_pairs == pairs_expected, \
        f"destination order {seen_pairs} != contract {pairs_expected}"
    print(f"PASS destination rotation: {len(set(seen_pairs))} distinct pair(s), "
          f"order {['p%d' % p for p in seen_pairs]}")

    # 3. The tap loop itself -- the innermost backward branch in fir_q31 --
    #    must hold no spill traffic and no register moves. Report its exact
    #    instruction mix: that is what the cycle numbers are divided by.
    body = [i for i in insns if i[3] == "fir_q31"]
    back = []
    for addr, _, text, _ in body:
        m = re.search(r"\b(b\w+)\s+.*?,\s*([0-9a-f]+)\s*<", text)
        if m and int(m.group(2), 16) < addr:
            back.append((int(m.group(2), 16), addr))
    assert back, "no backward branch in fir_q31"
    lo, hi = min(back, key=lambda s: s[1] - s[0])          # innermost loop
    assert lo <= min(a for a, _, _, _ in pwords) or args.variant == "tile3"
    hot = [(a, w, t) for a, w, t, _ in body if lo <= a <= hi]
    stack = [t for _, _, t in hot if re.match(r"^(c\.)?(lw|sw)\s+\S+,\s*-?\d+\(sp\)", t)]
    moves = [t for _, _, t in hot if re.match(r"^(c\.)?mv\s", t)]
    assert not stack, f"spill traffic inside the kernel loops: {stack}"
    assert not moves, f"register moves inside the kernel loops: {moves}"
    kinds = Counter(t.split()[0] for _, _, t in hot)
    taps = sum(1 for _, _, t in hot if t.startswith(".word"))
    print(f"PASS tap loop {lo:#x}..{hi:#x} has no spills and no moves: "
          f"{len(hot)} instructions for {taps} taps "
          f"({len(hot) / taps:.2f} per tap)")
    print("  loop mix: " + ", ".join(f"{k}={v}" for k, v in sorted(kinds.items())))
    print(f"  fir_q31: {len(body)} instructions, "
          f"{body[-1][0] + 4 - body[0][0]} bytes")


if __name__ == "__main__":
    main()
