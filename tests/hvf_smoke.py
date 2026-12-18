#!/usr/bin/env python3
"""A real static AArch64 ELF exercising the unpatched SVC path."""
import pathlib
import struct
import subprocess
import sys
import tempfile

BASE = 0x400000
OFFSET = 0x1000

def elf(code, pie=False):
    ident = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9)
    eh = struct.pack("<16sHHIQQQIHHHHHH", ident, 3 if pie else 2, 183, 1,
                     OFFSET if pie else BASE + OFFSET, 64, 0, 0, 64, 56, 1, 0, 0, 0)
    ph = struct.pack("<IIQQQQQQ", 1, 5, 0, 0 if pie else BASE, 0 if pie else BASE,
                     OFFSET + len(code), OFFSET + len(code), 4096)
    return (eh + ph).ljust(OFFSET, b"\0") + code

# getpid() -> 1; exit(getpid() + 41) -> 42, distinct from runtime failure.
code = struct.pack("<IIIII", 0xd2801588, 0xd4000001, 0x9100a400, 0xd2800ba8, 0xd4000001)
exe = str(pathlib.Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory() as tmp:
    guest = pathlib.Path(tmp) / "guest.elf"
    guest.write_bytes(elf(code))
    p = subprocess.run([exe, "--backend=hvf", str(guest)], capture_output=True, timeout=15)
    assert p.returncode == 42 and not p.stderr, (p.returncode, p.stdout, p.stderr)
    guest.write_bytes(elf(code, pie=True))
    p = subprocess.run([exe, "--backend=hvf", str(guest)], capture_output=True, timeout=15)
    assert p.returncode == 42 and not p.stderr, (p.returncode, p.stdout, p.stderr)
    # A rooted main executable must be resolved by the shared guest VFS.
    p = subprocess.run([exe, "--backend=hvf", "--root", tmp, "/guest.elf"], capture_output=True, timeout=15)
    assert p.returncode == 42 and not p.stderr, (p.returncode, p.stdout, p.stderr)
    guest.write_bytes(b"\x7fELF")
    p = subprocess.run([exe, "--backend=hvf", str(guest)], capture_output=True, timeout=15)
    assert p.returncode == 1 and b"malformed" in p.stderr, p
print("PASS: HVF SVC getpid/exit and invalid ELF rejection")

if len(sys.argv) > 2:
    guest = pathlib.Path(sys.argv[2]).resolve(strict=True)
    p = subprocess.run([exe, "--backend=hvf", str(guest)], capture_output=True, timeout=15)
    assert p.returncode == 42 and p.stdout == b"A" and not p.stderr, (
        p.returncode, p.stdout, p.stderr)
    print("PASS: HVF X18/TLS, memory, pipe, EFAULT and exit")
