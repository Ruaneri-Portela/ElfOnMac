#!/usr/bin/env python3
"""Native loader regressions; no guest is allowed to hang the runner."""
import argparse
import os
import platform
import signal
import struct
import subprocess
import tempfile
from pathlib import Path


def run(executable, *args):
    proc = subprocess.Popen(
        [str(executable), *map(str, args)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, errors="replace", start_new_session=True,
    )
    try:
        out, err = proc.communicate(timeout=15)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        out, err = proc.communicate()
        raise AssertionError(
            f"guest timed out: {args}\nstdout: {out[-4000:]}\nstderr: {err[-8000:]}"
        ) from None
    return proc.returncode, out, err


def make_header(machine, phnum=1, phentsize=56, phoff=64, endian=1):
    ident = b"\x7fELF" + bytes([2, endian, 1]) + bytes(9)
    return struct.pack("<16sHHIQQQIHHHHHH", ident, 2, machine, 1,
                       0x400000, phoff, 0, 0, 64, phentsize, phnum,
                       64, 0, 0)


def segment(filesz, memsz, vaddr=0x400000, offset=120, align=1):
    return struct.pack("<IIQQQQQQ", 1, 5, offset, vaddr, vaddr,
                       filesz, memsz, align)


def malformed(executable, architecture):
    machine = {"arm64": 183, "aarch64": 183, "x86_64": 62}[architecture]
    other_machine = 62 if machine == 183 else 183
    cases = {
        "truncated header": (b"\x7fELF", "header"),
        "wrong architecture": (make_header(other_machine) + segment(1, 1) + b"A", "architecture"),
        "wrong byte order": (make_header(machine, endian=2), "header"),
        "wrong phentsize": (make_header(machine, phentsize=1), "header"),
        "out-of-file phdr": (make_header(machine, phoff=8192), "header"),
        "filesz exceeds memsz": (
            make_header(machine) + segment(2, 1) + b"AB", "load segment"),
        "out-of-file segment": (
            make_header(machine) + segment(1, 1, offset=8192), "load segment"),
        "oversized sparse image": (
            make_header(machine) + segment(0, 1024**3), "image span"),
        "overflowing address": (
            make_header(machine) + segment(0, 4096, vaddr=(1 << 64) - 16),
            "load segment"),
        "misaligned segment": (
            make_header(machine) + segment(1, 1, vaddr=0x401000, align=4096),
            "load segment"),
    }
    with tempfile.TemporaryDirectory(prefix="elfonmac-regression-") as tmp:
        for i, (name, (data, diagnostic)) in enumerate(cases.items()):
            path = Path(tmp) / f"invalid-{i}.elf"
            path.write_bytes(data)
            rc, out, err = run(executable, path)
            rejected = diagnostic in err
            if name == "wrong architecture":
                rejected = rejected or "this launcher has no x86_64 slice" in err
            assert rc == 1 and rejected, (name, rc, out, err)
            print(f"PASS: {name}")


def smoke(executable, busybox):
    for args, expected in [
        (("echo", "OK"), "OK"),
        (("uname", "-s"), "Linux"),
        (("sh", "-c", "echo shell-ok"), "shell-ok"),
        (("sh", "-c", "x=$(echo substitution-ok); echo \"$x\""), "substitution-ok"),
        (("sh", "-c", "echo abc | tr a-z A-Z"), "ABC"),
        (("sh", "-c", "(exit 7); echo $?"), "7"),
    ]:
        rc, out, err = run(executable, busybox, *args)
        assert rc == 0 and out.strip() == expected, (args, rc, out, err)
        print(f"PASS: {args}")


def direct_syscall(executable):
    """Exercise both direct windows and reject an unpatchable entry."""
    cases = [
        ("prefix", bytes.fromhex("bf2a000000 b83c000000 0f05 0f0b"), 42),
        ("tail", bytes.fromhex(
            "b827000000 0f05 4885c0 bf2a000000 b83c000000 0f05 0f0b"), 42),
        ("unsupported", bytes.fromhex("0f05 0f0b"), 1),
    ]
    with tempfile.TemporaryDirectory(prefix="elfonmac-direct-syscall-") as tmp:
        for name, code, expected in cases:
            path = Path(tmp) / (name + ".elf")
            path.write_bytes(make_header(62) + segment(len(code), len(code)) + code)
            path.chmod(0o755)
            rc, out, err = run(executable, path)
            assert rc == expected, (name, rc, out, err)
            if name == "unsupported":
                assert "no safe direct trampoline window" in err, (name, rc, out, err)
            print(f"PASS: {name}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("executable", type=Path)
    parser.add_argument("--busybox", type=Path)
    parser.add_argument("--direct-syscall", action="store_true")
    parser.add_argument(
        "--arch", choices=("arm64", "aarch64", "x86_64"), default=platform.machine(),
        help="launcher architecture (defaults to this host)",
    )
    args = parser.parse_args()
    executable = args.executable.resolve(strict=True)
    if args.direct_syscall:
        direct_syscall(executable)
    elif args.busybox:
        smoke(executable, args.busybox.resolve(strict=True))
    else:
        malformed(executable, args.arch)


if __name__ == "__main__":
    main()
