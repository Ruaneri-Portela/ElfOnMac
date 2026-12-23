#!/usr/bin/env python3
"""Static TLS after thread creation through the libc stub.

Builds a TLS-bearing guest .so and a stub guest, then checks that loading it
before the first pthread succeeds and reads the initial value, while loading
it afterwards is rejected: the stub freezes the static TLS layout when a
thread is created and must not expose uninitialized TLS to running threads.

Usage: libc_stub_tls_regression.py <ElfOnMac launcher>
Mirrors libc_stub_regression.py: not part of ctest because it needs a
cross-target guest toolchain (clang + lld) and the stub fixtures.
"""
import os
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
CC = os.environ.get("CC", "clang")
LAUNCHER = Path(sys.argv[1]).resolve(strict=True) if len(sys.argv) > 1 else ROOT / "build" / "ElfOnMac"


def launcher_machine(path):
    """Architecture of the launcher itself.

    platform.machine() reports the Python process, which is arm64 when an
    x86_64 launcher runs under Rosetta: the guest fixture must match the
    launcher, not the interpreter.
    """
    try:
        magic, cputype = struct.unpack("<II", Path(path).read_bytes()[:8])
    except OSError:
        return platform.machine()
    if magic in (0xFEEDFACF, 0xFEEDFACE):  # Mach-O
        return "arm64" if cputype == 0x0100000C else "x86_64"
    if magic == 0x464C457F:  # ELF
        machine = struct.unpack("<H", Path(path).read_bytes()[18:20])[0]
        return "arm64" if machine == 183 else "x86_64"
    return platform.machine()


TRIPLE = ("aarch64-linux-gnu" if launcher_machine(LAUNCHER) in ("arm64", "aarch64")
          else "x86_64-linux-gnu")


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"command failed: {' '.join(cmd)}\n{r.stdout}\n{r.stderr}")
    return r


def main():
    if not shutil.which("ld.lld"):
        print("skip: ld.lld not found")
        return 77
    with tempfile.TemporaryDirectory(prefix="eom-stub-tls-") as tmp:
        t = Path(tmp)
        lib, shared = t / "lib", t / "shared"
        root = t / "root"
        lib.mkdir()
        shared.mkdir()
        (root / "bin").mkdir(parents=True)
        (root / "elfonmac-test").mkdir()
        base = [CC, f"--target={TRIPLE}", "-fuse-ld=lld"]
        run(base + ["-fPIC", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                    "-nostdlib", "-shared", "-Wl,-soname,libc.so.6",
                    "-Wl,-z,max-page-size=16384",
                    str(HERE / "libc_stub_fake.c"), "-o", str(lib / "libc.so.6")])
        run(base + ["-shared", "-fPIC", "-nostdlib", "-O1",
                    str(HERE / "libc_stub_tls_module.c"), "-o", str(shared / "libtls.so")])
        run(base + ["-fPIE", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                    "-nostdlib", "-pie", "-Wl,-z,now", "-Wl,-z,max-page-size=16384",
                    "-Wl,--unresolved-symbols=ignore-all",
                    "-Wl,--dynamic-linker=/elfonmac-test/ld-linux.so",
                    str(HERE / "libc_stub_crt.S"), str(HERE / "libc_stub_tls_guest.c"),
                    f"-L{lib}", "-l:libc.so.6", "-o", str(root / "bin" / "tls_guest")])
        # Any existing ELF satisfies the "interpreter present, libc absent"
        # detection that selects the stub.
        shutil.copy2(root / "bin" / "tls_guest", root / "elfonmac-test" / "ld-linux.so")

        def guest(phase):
            r = run([str(LAUNCHER), "--root", str(root), "--bind",
                     f"{shared}:/mnt/shared", "/bin/tls_guest", phase])
            lines = (r.stdout + r.stderr).strip().splitlines()
            return lines[-1] if lines else ""

        before, after = guest("before"), guest("after")
        assert before == "tls-ok", before
        assert after == "dlopen-rejected", after
        print(f"PASS tls before thread creation: {before}")
        print(f"PASS tls after thread creation: {after}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
