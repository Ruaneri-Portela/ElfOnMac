#!/usr/bin/env python3
"""Check translated Linux pseudo-filesystems without a guest root/chroot."""
from pathlib import Path
import subprocess
import sys


def guest(loader, busybox, *args, data=None):
    return subprocess.run(
        ["timeout", "-k", "1", "8", str(loader), str(busybox), *args],
        input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=12,
    )


def require(condition, message, result=None):
    if not condition:
        details = ""
        if result:
            details = (
                f"\nrc={result.returncode}"
                f"\nstdout={result.stdout[:400]!r}"
                f"\nstderr={result.stderr[:400]!r}"
            )
        raise AssertionError(message + details)


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} LOADER BUSYBOX.ELF")
    loader, busybox = (Path(arg).resolve(strict=True) for arg in sys.argv[1:])

    result = guest(loader, busybox, "cat", "/proc/version")
    require(result.returncode == 0 and result.stdout.startswith(b"Linux version "),
            "guest /proc/version should report a Linux kernel", result)

    result = guest(loader, busybox, "cat", "/proc/self/stat")
    require(result.returncode == 0 and len(result.stdout.split()) == 52,
            "guest /proc/self/stat should have Linux's 52 fields", result)

    result = guest(loader, busybox, "cat", "/proc/net/dev")
    require(result.returncode == 0 and b"Inter-" in result.stdout,
            "guest /proc/net/dev should contain translated interface data", result)

    result = guest(loader, busybox, "cat", "/sys/devices/system/cpu/online")
    require(result.returncode == 0 and result.stdout.strip(),
            "guest /sys should report the host's online CPU set", result)

    result = guest(loader, busybox, "dd", "if=/dev/zero", "bs=4", "count=1")
    require(result.returncode == 0 and result.stdout == b"\0" * 4,
            "guest /dev/zero should produce zero bytes", result)

    result = guest(loader, busybox, "dd", "if=/dev/urandom", "bs=4", "count=1")
    require(result.returncode == 0 and len(result.stdout) == 4,
            "guest /dev/urandom should produce bytes", result)

    result = guest(loader, busybox, "dd", "of=/dev/full", "bs=1", "count=1",
                   data=b"x")
    require(result.returncode != 0 and b"No space left on device" in result.stderr,
            "guest /dev/full should report ENOSPC on writes", result)

    print("virtual-fs-guest-smoke: PASS (no --root/--chroot)")


if __name__ == "__main__":
    main()
