#!/usr/bin/env python3
"""Exercise native x18 selection and a sectionless ELF on Apple Silicon."""
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

# Assembled for aarch64-linux-gnu: full-width sentinel in x18, getpid,
# nanosleep, compare, w18 zero-extension, another getpid, compare, exit.
WORDS = [
    0xd28acf12, 0xf2a24692, 0xf2d81bd2, 0xf2eb4312, 0xaa1203f3,
    0xd2801588, 0xd4000001, 0xeb13025f, 0x540002e1, 0xd10043ff,
    0xd2800000, 0xd2a00021, 0xa90007e0, 0x910003e0, 0xd2800001,
    0xd2800ca8, 0xd4000001, 0x910043ff, 0xb50001a0, 0xeb13025f,
    0x54000161, 0x52886432, 0xd2886433, 0xeb13025f, 0x540000e1,
    0xd2801588, 0xd4000001, 0xeb13025f, 0x54000061, 0xd2800000,
    0x14000002, 0xd2800020, 0xd2800ba8, 0xd4000001,
]


def fixture(path):
    code = struct.pack("<" + "I" * len(WORDS), *WORDS)
    base, text = 0x400000, 0x1000
    data = bytearray(text + len(code))
    data[:64] = struct.pack(
        "<16sHHIQQQIHHHHHH", b"\x7fELF\x02\x01\x01" + bytes(9),
        2, 183, 1, base + text, 64, 0, 0, 64, 56, 1, 0, 0, 0)
    data[64:120] = struct.pack(
        "<IIQQQQQQ", 1, 5, 0, base, base, len(data), len(data), 0x1000)
    data[text:] = code
    path.write_bytes(data)


def main():
    launcher = str(Path(sys.argv[1]).resolve(strict=True))
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("EOM_X18", "EOM_NO_X18"))}
    env.update(ELFONMAC_VERBOSE="1", EOM_NO_TITLE_REEXEC="1")

    def run(mode, arg):
        return subprocess.run([launcher, "--x18=" + mode, str(arg)],
                              env=env, capture_output=True, text=True,
                              timeout=20)

    available = []
    with tempfile.TemporaryDirectory(prefix="eom-x18-") as tmp:
        guest = Path(tmp) / "x18.elf"
        fixture(guest)
        for mode in ("custom", "legacy", "rewrite"):
            probe = run(mode, "--version")
            if mode != "rewrite" and probe.returncode == 2 and (
                    "failed its startup probe" in probe.stderr):
                print(f"UNAVAILABLE {mode}: host probe rejected ABI", flush=True)
                continue
            assert probe.returncode == 0, (mode, probe.returncode, probe.stderr)
            result = run(mode, guest)
            assert result.returncode == 0, (mode, result.returncode, result.stderr)
            selected = re.findall(r"\[X18\] requested=\S+ effective=(\w+)",
                                  result.stderr)
            assert selected and selected[-1] == mode, (mode, result.stderr)
            available.append(mode)
            print(f"PASS {mode}: x18/w18 across getpid and nanosleep", flush=True)
        assert "rewrite" in available, "rewrite must be available"
        result = run("auto", guest)
        assert result.returncode == 0, (result.returncode, result.stderr)
        selected = re.findall(r"\[X18\] requested=\S+ effective=(\w+)",
                              result.stderr)
        assert selected and selected[-1] == available[0], (
            available, result.stderr)
        print(f"PASS auto: selected {selected[-1]}", flush=True)


if __name__ == "__main__":
    main()
