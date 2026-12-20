#!/usr/bin/env python3
"""Run freestanding ARM64 guests checking NZCV across x18 ADR/ADRP patches."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def fixture(path, instruction, flags):
    # movz x0, #(flags << 12), lsl #16; msr nzcv,x0; ADR/ADRP;
    # mrs x1,nzcv; cmp x0,x1; b.ne fail; exit(0); fail: exit(1).
    words = [
        0xD2A00000 | (flags << 17),
        0xD51B4200,
        instruction,
        0xD53B4201,
        0xEB01001F,
        0x54000081,
        0xD2800000,
        0xD2800BA8,
        0xD4000001,
        0xD2800020,
        0xD2800BA8,
        0xD4000001,
    ]
    code = struct.pack("<12I", *words)
    # No section table: bypass the static register renamer so the JIT shadow
    # handles each x18 instruction even when --x18=rewrite is selected.
    base, text = 0x400000, 0x1000
    data = bytearray(text + len(code))
    data[:64] = struct.pack(
        "<16sHHIQQQIHHHHHH", b"\x7fELF\x02\x01\x01" + bytes(9),
        2, 183, 1, base + text, 64, 0, 0, 64, 56, 1, 0, 0, 0)
    data[64:120] = struct.pack(
        "<IIQQQQQQ", 1, 5, 0, base, base, len(data), len(data), 0x1000)
    data[text:text + len(code)] = code
    path.write_bytes(data)


def main():
    launcher = str(Path(sys.argv[1]).resolve())
    env = dict(os.environ, EOM_X18_SHADOW="1", EOM_X18_REWRITE="0")
    failures = []
    with tempfile.TemporaryDirectory(prefix="eom-shadow-flags-") as tmp:
        for name, instruction in (("adr", 0x10000012), ("adrp", 0x90000012)):
            for flags in range(16):
                path = Path(tmp) / f"{name}-{flags:x}.elf"
                fixture(path, instruction, flags)
                result = subprocess.run(
                    ["timeout", "-k", "1", "10", launcher, "--x18=rewrite", str(path)],
                    env=env, capture_output=True, text=True, timeout=15)
                if result.returncode:
                    failures.append(f"{name} NZCV={flags:x} rc={result.returncode}")
                    print(f"FAIL {failures[-1]}", flush=True)
        print(f"{32 - len(failures)}/32 ADR/ADRP NZCV cases passed")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
