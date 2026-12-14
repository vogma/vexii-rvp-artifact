#!/usr/bin/env python3
"""Check the FIR ELF against the draft 0.21 decode table and schedule.

Check the P instructions and their destination order, then inspect the
inner loop for spills and moves. For mhacc_tile3 also verify that no P
instruction uses a register pair.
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

# variant -> (mnemonic, destinations in issue order, static count in fir_q31).
# wmacc destinations are pair numbers, mhacc destinations register numbers.
CONTRACT = {
    "k1":          ("wmacc", [5], 1),
    "unroll4":     ("wmacc", [5, 5, 5, 5], 4),
    "split2":      ("wmacc", [5, 6, 5, 6], 4),
    "split4":      ("wmacc", [5, 6, 7, 8], 4),
    "tile3":       ("wmacc", [5, 6, 7] * 5, 15),
    "mhacc_tile3": ("mhacc", [11, 13, 15] * 5, 15),   # a1, a3, a5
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
    mnem, dests_expected, n_expected = CONTRACT[args.variant]
    insns = disassemble(args.elf, args.objdump)

    # 1. Whole-ELF P inventory: every draft-P word, wherever it sits.
    inventory, pwords = Counter(), []
    for addr, word, text, func in insns:
        hits = [mn for mn, mask, match in enc.decode if word & mask == match]
        assert len(hits) <= 1, (hex(word), hits)
        if hits:
            inventory[hits[0]] += 1
            pwords.append((addr, word, hits[0], func))
    assert set(inventory) == {mnem}, f"unexpected P mnemonics: {sorted(inventory)}"
    assert inventory[mnem] == n_expected, \
        f"expected {n_expected} {mnem} in the image, found {inventory[mnem]}"
    assert {f for _, _, _, f in pwords} == {"fir_q31"}, \
        "P words outside fir_q31: " + str({f for _, _, _, f in pwords})
    print(f"PASS whole-ELF inventory: {inventory[mnem]} {mnem}, no other P encodings")
    if mnem == "mhacc":
        for mn in inventory:
            op = enc.ops[mn]
            assert not (op["pair_source"] or op["pair_dest"] or op["reads_rd_pair"]), \
                f"{mn} touches a register pair"
        print("PASS pair-free: no word reads or writes a register pair")

    # 2. Every word re-encodes from the manifest with the operands it claims.
    fields = enc.ops[mnem]["encodings"][0]["fields"]
    seen = []
    for addr, word, _, _ in pwords:
        vals = {}
        for f in fields.split(","):
            m = FIELD_RE.fullmatch(f.strip())
            name, hi, lo = m.group(1), int(m.group(2)), int(m.group(3))
            vals[name] = (word >> lo) & ((1 << (hi - lo + 1)) - 1)
        assert enc.word(mnem, **vals) == word, hex(word)
        rs1, rs2 = vals["rs1"], vals["rs2"]
        if mnem == "wmacc":
            rd_p = vals["rd_p"]
            dregs = (2 * rd_p, 2 * rd_p + 1)
            seen.append(rd_p)
            dtext = f"p{rd_p} ({ABI[2 * rd_p]}:{ABI[2 * rd_p + 1]})"
        else:
            dregs = (vals["rd"],)
            seen.append(vals["rd"])
            dtext = ABI[vals["rd"]]
        # A scalar source must never alias its own destination.
        assert rs1 not in dregs, (hex(addr), "rs1 aliases rd")
        assert rs2 not in dregs, (hex(addr), "rs2 aliases rd")
        print(f"  {addr:#010x}  {word:#010x}  {mnem} {dtext}, {ABI[rs1]}, {ABI[rs2]}")
    assert seen == dests_expected, \
        f"destination order {seen} != contract {dests_expected}"
    name = (lambda d: "p%d" % d) if mnem == "wmacc" else (lambda d: ABI[d])
    print(f"PASS destination rotation: {len(set(seen))} distinct destination(s), "
          f"order {[name(d) for d in seen]}")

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
    assert lo <= min(a for a, _, _, _ in pwords) or args.variant.endswith("tile3")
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
