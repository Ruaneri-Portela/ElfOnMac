#!/usr/bin/env python3
"""Verify that the EOM FEX backend launches bounded x86-64 Linux guests."""
import os
import subprocess
import sys
from pathlib import Path


def main():
    if len(sys.argv) != 4:
        print("usage: fex_x86_64_smoke.py EOM ROOTFS FEX_LIBRARY", file=sys.stderr)
        return 2
    eom, rootfs, fex_library = map(Path, sys.argv[1:])
    busybox = rootfs / "bin/busybox"
    if not busybox.is_file():
        print(f"missing x86-64 guest fixture: {busybox}", file=sys.stderr)
        return 2

    repo = Path(__file__).resolve().parents[1]
    env = dict(os.environ, EOM_FEXCORE_PATH=str(fex_library.resolve()))
    cases = (
        (("echo", "EOM-FEX-OK"), "EOM-FEX-OK\n"),
        (("uname", "-m"), "x86_64\n"),
    )
    for args, expected in cases:
        command = [
            sys.executable,
            str(repo / "scripts/supervise.py"),
            "--wall-seconds",
            "10",
            "--",
            str(eom),
            "--backend=fex",
            "--root",
            str(rootfs),
            "/bin/busybox",
            *args,
        ]
        try:
            result = subprocess.run(
                command, env=env, text=True, capture_output=True, timeout=15
            )
        except subprocess.TimeoutExpired:
            print(
                f"FEX x86-64 guest case {args!r} exceeded its 15-second deadline",
                file=sys.stderr,
            )
            return 1
        if result.returncode != 0 or result.stdout != expected:
            output = result.stdout + result.stderr
            print(
                f"FEX x86-64 guest case {args!r} failed:\n{output}",
                file=sys.stderr,
                end="" if output.endswith("\n") else "\n",
            )
            return 1
    print("FEX x86-64 guest smoke passed (echo, uname)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
