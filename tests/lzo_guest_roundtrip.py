#!/usr/bin/env python3
"""Round-trip LZO data through the BusyBox lzop/unlzop/lzopcat applets."""
from pathlib import Path
import subprocess
import sys
import tempfile


PAYLOAD = b"ElfOnMac BusyBox LZO round-trip\n"


def run(loader, busybox, applet, *args, data=None, cwd):
    return subprocess.run(
        ["timeout", "-k", "1", "8", str(loader), str(busybox), applet, *args],
        input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=cwd,
        timeout=12,
    )


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} LOADER BUSYBOX.ELF")
    loader, busybox = (Path(arg).resolve(strict=True) for arg in sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="eom-lzo-") as directory:
        source = Path(directory) / "payload"
        source.write_bytes(PAYLOAD)

        compressed = run(loader, busybox, "lzop", "-c", source.name,
                         cwd=directory)
        assert compressed.returncode == 0 and compressed.stdout.startswith(
            b"\x89LZO\x00\r\n\x1a\n"
        ), (compressed.returncode, compressed.stdout[:32], compressed.stderr)

        for applet in ("unlzop", "lzopcat"):
            result = run(loader, busybox, applet, "-c", data=compressed.stdout,
                         cwd=directory)
            assert result.returncode == 0 and result.stdout == PAYLOAD, (
                applet, result.returncode, result.stdout, result.stderr)
    print("lzo-guest-roundtrip: PASS (lzop, unlzop, lzopcat)")


if __name__ == "__main__":
    main()
