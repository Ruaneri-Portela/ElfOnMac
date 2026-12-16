#!/usr/bin/env python3
"""Verify bind path I/O and /proc/mounts translation without --root."""
import os
from pathlib import Path
import subprocess
import tempfile
import sys


def guest(loader, busybox, source, *args):
    return subprocess.run(
        ["timeout", "-k", "1", "8", str(loader), "--bind",
         f"{source}:/mnt/eom-bind-no-root", str(busybox), *args],
        text=True, capture_output=True, timeout=12,
    )


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} LOADER BUSYBOX.ELF")
    loader, busybox = (Path(arg).resolve(strict=True) for arg in sys.argv[1:])
    tmpdir = os.environ.get("TMPDIR")
    with tempfile.TemporaryDirectory(prefix="eom-bind-no-root-", dir=tmpdir) as tmp:
        source = Path(tmp).resolve()
        (source / "probe.txt").write_text("bind-data\n")
        result = guest(loader, busybox, source, "cat",
                       "/mnt/eom-bind-no-root/probe.txt")
        assert result.returncode == 0 and result.stdout == "bind-data\n", (
            result.returncode, result.stdout, result.stderr)
        print("PASS: bind file read without --root")

        result = guest(loader, busybox, source, "grep", "eom-bind-no-root",
                       "/proc/mounts")
        expected = (f"{source} /mnt/eom-bind-no-root none rw,bind 0 0\n")
        assert result.returncode == 0 and result.stdout == expected, (
            result.returncode, result.stdout, result.stderr)
        print("PASS: bind is listed in guest /proc/mounts")


if __name__ == "__main__":
    main()
