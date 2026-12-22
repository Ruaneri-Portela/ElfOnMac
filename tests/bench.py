#!/usr/bin/env python3
"""Reproducible benchmark matrix for docs/ELFTRANS_PARITY.md section 7.

Measures, per target (AArch64 native, x86-64 under Rosetta):
  - startup wall time with the AOT cache off, cold and warm;
  - guest microbenchmarks: getpid/read/write, TLS access, futex ping-pong,
    repeated dlopen and fork+exec.

Run from the repository root after building both launchers:
    python3 tests/bench.py
"""
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
from guest_fixture import CONFIGS  # noqa: E402

FIXTURE = os.path.join(ROOT, "tests", "bench_guest.c")
STARTUP_REPS = 5
BENCH_REPS = 3
METRICS = ["getpid_ns", "write_ns", "read_ns", "tls_ns", "futex_ns",
           "dlopen_ns", "exec_ns"]


def run(cmd, env=None, timeout=600):
    full = dict(os.environ)
    if env:
        full.update(env)
    return subprocess.run(cmd, cwd=ROOT, env=full, timeout=timeout,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, errors="replace")


def build_guest(target, scratch):
    cfg = CONFIGS[target]
    rootfs = os.path.join(ROOT, cfg["rootfs"])
    obj = os.path.join(scratch, "bench.o")
    r = run(["xcrun", "clang", "-target", cfg["cc"], "-isystem",
             os.path.join(rootfs, "usr/include"), "-O2", "-g", "-fno-builtin",
             "-c", FIXTURE, "-o", obj])
    if r.returncode:
        raise SystemExit(f"compile failed for {target}:\n{r.stdout}")
    guest = cfg["prefix"] + [
        os.path.join(ROOT, cfg["launcher"]), "--root", cfg["rootfs"],
        "--bind", scratch + ":/mnt", "/usr/bin/ld.bfd", "-e", "_start",
        "--dynamic-linker", cfg["interp"], "-rpath", "/usr/lib", "-o",
        "/mnt/bench", "/usr/lib/crt1.o", "/mnt/bench.o", "-L/usr/lib", "-lc"]
    r = run(guest)
    if r.returncode:
        raise SystemExit(f"link failed for {target}:\n{r.stdout}")


def guest_cmd(target, scratch, *args, env=None):
    cfg = CONFIGS[target]
    cmd = cfg["prefix"] + [
        os.path.join(ROOT, cfg["launcher"]), "--root", cfg["rootfs"],
        "--bind", scratch + ":/mnt", "/mnt/bench", *args]
    return run(cmd, env=env)


def startup_cmd(target, env):
    cfg = CONFIGS[target]
    return run(cfg["prefix"] + [
        os.path.join(ROOT, cfg["launcher"]), "--root", cfg["rootfs"],
        "/bin/busybox", "echo", "ok"], env=env)


def median(values):
    return statistics.median(values)


def measure_startup(target):
    base = os.environ.get("TMPDIR", "/tmp")
    out = {}
    off = []
    for _ in range(STARTUP_REPS):
        t0 = time.perf_counter()
        startup_cmd(target, {"EOM_AOT_CACHE": "0"})
        off.append((time.perf_counter() - t0) * 1000)
    out["off"] = median(off)
    cold = []
    for _ in range(STARTUP_REPS):
        d = tempfile.mkdtemp(prefix="eom-bench-aot-", dir=base)
        t0 = time.perf_counter()
        startup_cmd(target, {"EOM_AOT_CACHE": "1", "EOM_AOT_CACHE_DIR": d})
        cold.append((time.perf_counter() - t0) * 1000)
        shutil.rmtree(d, ignore_errors=True)
    out["cold"] = median(cold)
    d = tempfile.mkdtemp(prefix="eom-bench-aot-", dir=base)
    startup_cmd(target, {"EOM_AOT_CACHE": "1", "EOM_AOT_CACHE_DIR": d})
    warm = []
    for _ in range(STARTUP_REPS):
        t0 = time.perf_counter()
        startup_cmd(target, {"EOM_AOT_CACHE": "1", "EOM_AOT_CACHE_DIR": d})
        warm.append((time.perf_counter() - t0) * 1000)
    out["warm"] = median(warm)
    shutil.rmtree(d, ignore_errors=True)
    return out


def measure_micro(target, scratch):
    samples = {m: [] for m in METRICS}
    for _ in range(BENCH_REPS):
        r = guest_cmd(target, scratch, "all")
        for line in r.stdout.splitlines():
            parts = line.split()
            if len(parts) >= 2 and parts[0] in samples:
                try:
                    samples[parts[0]].append(float(parts[1]))
                except ValueError:
                    pass
    return {m: median(v) for m, v in samples.items() if v}


def sysctl(name):
    r = subprocess.run(["sysctl", "-n", name], stdout=subprocess.PIPE,
                       text=True, errors="replace")
    return r.stdout.strip()


def build_type():
    kinds = []
    for d in ("build", "build-x64"):
        try:
            for line in open(os.path.join(ROOT, d, "CMakeCache.txt")):
                if line.startswith("CMAKE_BUILD_TYPE:"):
                    kinds.append(f"{d}={line.split('=', 1)[1].strip() or 'none'}")
        except OSError:
            pass
    return ", ".join(kinds) or "unknown"


def environment():
    sw = subprocess.run(["sw_vers"], stdout=subprocess.PIPE, text=True,
                        errors="replace").stdout.replace("\n", "; ").strip("; ")
    clang = subprocess.run(["clang", "--version"], stdout=subprocess.PIPE,
                           text=True, errors="replace").stdout.splitlines()[0]
    head = subprocess.run(["git", "rev-parse", "--short", "HEAD"],
                          cwd=ROOT, stdout=subprocess.PIPE, text=True).stdout.strip()
    dirty = subprocess.run(["git", "status", "--porcelain"], cwd=ROOT,
                           stdout=subprocess.PIPE, text=True).stdout.strip()
    rel = {}
    for target in CONFIGS:
        cfg = CONFIGS[target]
        p = os.path.join(ROOT, cfg["rootfs"], "etc", "alpine-release")
        try:
            rel[target] = open(p).read().strip()
        except OSError:
            rel[target] = "?"
    return [
        f"- Host: {platform.machine()}, {sw}",
        f"- CPU: {sysctl('machdep.cpu.brand_string')} ({sysctl('hw.ncpu')} CPUs, "
        f"{int(sysctl('hw.memsize') or 0) // (1024 ** 3)} GiB)",
        f"- Compiler: {clang}",
        f"- Target: ElfOnMac {head} ({'dirty' if dirty else 'clean'})",
        f"- Rootfs: arm64 Alpine {rel.get('arm64')}, x86-64 Alpine {rel.get('x64')}",
        f"- Build: {build_type()}",
        f"- Repetitions: startup {STARTUP_REPS}, microbench {BENCH_REPS} "
        f"(median reported)",
    ]


def fmt(metric, value):
    if value is None:
        return "-"
    if metric in ("dlopen_ns", "exec_ns"):
        return f"{value / 1e6:.3f} ms"
    return f"{value:.1f} ns"


def main():
    results = {}
    for target in CONFIGS:
        cfg = CONFIGS[target]
        if not os.path.exists(os.path.join(ROOT, cfg["launcher"])):
            print(f"skip {target}: {cfg['launcher']} not built", file=sys.stderr)
            continue
        scratch = tempfile.mkdtemp(prefix=f"eom-bench-{target}-")
        try:
            build_guest(target, scratch)
            startup = measure_startup(target)
            micro = measure_micro(target, scratch)
            results[target] = (startup, micro)
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    print("### Benchmark environment\n")
    for line in environment():
        print(line)
    print("\n### Startup, median wall time (ms)\n")
    print("| Target | AOT off | AOT cold | AOT warm |")
    print("|---|---|---|---|")
    for target, (startup, _) in results.items():
        print(f"| {target} | {startup['off']:.1f} | {startup['cold']:.1f} | "
              f"{startup['warm']:.1f} |")
    print("\n### Guest microbenchmarks, median ns per operation\n")
    print("| Metric | " + " | ".join(results) + " |")
    print("|---|" + "---|" * len(results))
    for metric in METRICS:
        row = [fmt(metric, results[t][1].get(metric)) for t in results]
        print(f"| {metric} | " + " | ".join(row) + " |")
    return 0


if __name__ == "__main__":
    sys.exit(main())
