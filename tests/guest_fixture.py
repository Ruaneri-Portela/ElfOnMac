#!/usr/bin/env python3
"""Build and run a guest C fixture with ElfOnMac.

The default fixture exercises the Linux abstract AF_UNIX namespace,
SCM_RIGHTS, datagram addresses, long binary names, rebinding and a forked
client. It runs natively for the host ISA and, on Apple Silicon, for the
x86-64 guest under Rosetta (build-x64 must exist).
"""
import argparse
import os
import shlex
import platform
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

CONFIGS = {
    "arm64": {
        "cc": "aarch64-linux-musl",
        "rootfs": "assets/eom-alpine",
        "interp": "/lib/ld-musl-aarch64.so.1",
        "launcher": "build/ElfOnMac",
        "prefix": [],
    },
    "x64": {
        "cc": "x86_64-linux-musl",
        "rootfs": "assets/eom-alpine-x64",
        "interp": "/lib/ld-musl-x86_64.so.1",
        "launcher": "build-x64/ElfOnMac",
        "prefix": ["arch", "-x86_64"],
    },
}


def run(cmd, env=None):
    print("+", " ".join(cmd), flush=True)
    full = None
    if env:
        full = dict(os.environ)
        for item in env:
            key, _, value = item.partition("=")
            full[key] = value
    subprocess.run(cmd, cwd=ROOT, check=True, env=full)


def run_guest(target, fixture, link_args, env):
    cfg = CONFIGS[target]
    launcher = os.path.join(ROOT, cfg["launcher"])
    if not os.path.exists(launcher):
        print(f"skip {target}: {cfg['launcher']} is not built")
        return True
    with tempfile.TemporaryDirectory(prefix=f"eom-abstract-{target}.") as scratch:
        obj = os.path.join(scratch, "abs.o")
        run(["xcrun", "clang", "-target", cfg["cc"], "-isystem",
             os.path.join(ROOT, cfg["rootfs"], "usr/include"), "-O1", "-g",
             "-fno-builtin", "-c", os.path.join(ROOT, fixture), "-o", obj])
        guest = cfg["prefix"] + [launcher, "--root", cfg["rootfs"], "--bind",
                                 scratch + ":/mnt", "/usr/bin/ld.bfd"]
        run(guest + ["-e", "_start", "--dynamic-linker", cfg["interp"],
                     "-rpath", "/usr/lib"] + link_args +
                    ["-o", "/mnt/abs", "/usr/lib/crt1.o", "/mnt/abs.o",
                     "-L/usr/lib", "-lc"])
        run(cfg["prefix"] + [launcher, "--root", cfg["rootfs"], "--bind",
                             scratch + ":/mnt", "/mnt/abs"], env=env)
    return True


def main():
    host = platform.machine()
    default = "x64" if host == "x86_64" else "arm64,x64"
    parser = argparse.ArgumentParser()
    parser.add_argument("--targets", default=default,
                        help="comma-separated: arm64,x64")
    parser.add_argument("--fixture", default="tests/abstract_unix_guest.c",
                        help="guest C fixture, linked against the rootfs musl")
    parser.add_argument("--env", action="append", default=[],
                        help="KEY=VALUE for the guest run (repeatable)")
    parser.add_argument("--link-args", default="",
                        help='extra ld.bfd arguments, e.g. "-static" or "-z execstack"')
    args = parser.parse_args()
    targets = [t for t in args.targets.split(",") if t]
    for target in targets:
        if target not in CONFIGS:
            sys.exit(f"unknown target {target}")
        print(f"== {os.path.basename(args.fixture)} ({target})", flush=True)
        if not run_guest(target, args.fixture, shlex.split(args.link_args), args.env):
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
