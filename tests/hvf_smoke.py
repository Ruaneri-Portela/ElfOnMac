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

# getpid() must be nonzero; a success path exits 42, distinct from runtime failure.
code = struct.pack("<IIIIIIII",
                   0xd2801588,  # mov x8, #172 (getpid)
                   0xd4000001,  # svc #0
                   0xb4000060,  # cbz x0, fail
                   0xd2800540,  # mov x0, #42
                   0x14000002,  # b exit
                   0xd2800020,  # fail: mov x0, #1
                   0xd2800bc8,  # exit: mov x8, #94
                   0xd4000001)  # svc #0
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

rootfs = pathlib.Path(__file__).resolve().parents[1] / "assets" / "eom-alpine"
if (rootfs / "bin/busybox").is_file():
    p = subprocess.run(
        [exe, "--backend=hvf", "--root", str(rootfs), "/bin/busybox",
         "echo", "HVF_DYNAMIC_OK"],
        capture_output=True, timeout=15)
    assert p.returncode == 0 and p.stdout == b"HVF_DYNAMIC_OK\n" and not p.stderr, (
        p.returncode, p.stdout, p.stderr)
    p = subprocess.run(
        [exe, "--backend=hvf", "--root", str(rootfs), "/bin/busybox", "sh",
         "-c", "test -c /dev/null && test -c /dev/zero && "
               "test -r /proc/self/status && echo HVF_DEV_OK"],
        capture_output=True, timeout=15)
    assert p.returncode == 0 and p.stdout == b"HVF_DEV_OK\n" and not p.stderr, (
        p.returncode, p.stdout, p.stderr)
    p = subprocess.run(
        [exe, "--backend=hvf", "--root", str(rootfs), "/bin/busybox", "groups"],
        capture_output=True, timeout=15)
    assert p.returncode == 0 and p.stdout == b"root\n" and not p.stderr, (
        p.returncode, p.stdout, p.stderr)
    print("PASS: HVF dynamic ELF, synthetic /dev and /proc")

if len(sys.argv) > 2:
    guest = pathlib.Path(sys.argv[2]).resolve(strict=True)
    p = subprocess.run([exe, "--backend=hvf", str(guest)], capture_output=True, timeout=15)
    assert p.returncode == 42 and p.stdout == b"A" and not p.stderr, (
        p.returncode, p.stdout, p.stderr)
    print("PASS: HVF X18/TLS, memory, pipe, EFAULT and exit")
