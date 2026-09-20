#!/usr/bin/env python3
"""Content-based benchmark build identity and linked ISA/ABI validation."""
import argparse
import hashlib
import json
import re
import shlex
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def output(args):
    return subprocess.check_output(args, text=True).strip()


def identity(args):
    cc = shutil.which(args.cc)
    if not cc:
        raise ValueError(f"Compiler not found: {args.cc}")
    flags = shlex.split(args.cflags)
    libgcc = output([cc, *flags, *shlex.split(args.ldflags), "-print-libgcc-file-name"])
    return dict(target=args.target, cc=str(Path(cc).resolve()),
                compiler_version=output([cc, "--version"]), compiler_sha256=sha(cc),
                libgcc=libgcc, libgcc_sha256=sha(libgcc),
                cflags=args.cflags, ldflags=args.ldflags,
                sources=shlex.split(args.sources),
                configuration_files={p: sha(p) for p in shlex.split(args.files)})


def architecture(readelf, path):
    attrs = output([readelf, "-A", str(path)])
    match = re.search(r'Tag_RISCV_arch: "([^"]+)"', attrs)
    if not match:
        raise ValueError(f"Missing RISC-V architecture attributes: {path}")
    arch = match[1]
    # Canonical binutils attributes expand m/a/c and their implied extensions.
    extensions = {re.sub(r"\d+p\d+(?:p\d+)?$", "", x) for x in arch.split("_")}
    data = Path(path).read_bytes()
    if data[:4] != b"\x7fELF" or data[5] != 1:
        raise ValueError(f"Expected little-endian ELF: {path}")
    flags = struct.unpack_from("<I", data, 36 if data[4] == 1 else 48)[0]
    return attrs, extensions, (data[4], flags & 0xE)  # class, float ABI/RVE


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=["identity", "validate"])
    for name in ("cc", "target", "cflags", "ldflags", "sources", "files"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--readelf")
    parser.add_argument("--elf", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    info = identity(args)
    key = hashlib.sha256(json.dumps(info, sort_keys=True).encode()).hexdigest()[:20]
    if args.mode == "identity":
        print(key)
        return
    if not all((args.readelf, args.elf, args.output)):
        parser.error("validate requires --readelf, --elf and --output")
    with tempfile.TemporaryDirectory(prefix="rvp-app-isa-") as tmp:
        probe = Path(tmp) / "target.o"
        subprocess.run([args.cc, *shlex.split(args.cflags), "-x", "c", "-c",
                        "-o", str(probe), "-"], input="", text=True, check=True)
        _, allowed, expected_abi = architecture(args.readelf, probe)
    attrs, required, actual_abi = architecture(args.readelf, args.elf)
    extra = required - allowed
    if extra or actual_abi != expected_abi:
        raise ValueError(f"{args.elf}: linked ISA/ABI exceeds selected target; "
                         f"extra extensions={sorted(extra)}, ABI={actual_abi}, "
                         f"expected={expected_abi}. Check linked libraries.")
    info.update(build_key=key, elf_sha256=sha(args.elf), elf_attributes=attrs,
                source_sha256={p: sha(p) for p in info["sources"]})
    args.output.write_text(json.dumps(info, indent=2, sort_keys=True) + "\n")
    print(f"Validated {args.target} ELF ISA/ABI; build {key}")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f"app build: {exc}")
