#!/bin/sh
# Phase 0 baseline for the runtime-core ecosystem (MacRuntimeCore, EOM, MOM).
# Builds the tree, runs the host regressions of the runtime seeds and records a
# few startup measurements. Use from the repository root:
#   sh scripts/runtime_baseline.sh [build-dir]
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cd "$root"
build=${1:-build}

echo "== build =="
cmake -S . -B "$build" >/dev/null
cmake --build "$build" -j4 >/dev/null
echo "ok: $build"

echo "== runtime regressions =="
ctest --test-dir "$build" -R 'mrc_|mom_' --output-on-failure

echo "== EOM smoke =="
if [ -x "$build/ElfOnMac" ] && [ -f assets/busybox.elf ]; then
    if command -v timeout >/dev/null 2>&1; then
        timeout -k 1 10 "$build/ElfOnMac" ./assets/busybox.elf echo OK
    else
        "$build/ElfOnMac" ./assets/busybox.elf echo OK
    fi
fi

echo "== startup baseline (best of 7) =="
if command -v python3 >/dev/null 2>&1; then
    bench() {
        python3 - "$@" <<'PY'
import subprocess, sys, time
cmd = sys.argv[1:]
best = None
for _ in range(7):
    start = time.perf_counter()
    subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                   check=True)
    elapsed = (time.perf_counter() - start) * 1000.0
    best = elapsed if best is None else min(best, elapsed)
print("  %7.2f ms  %s" % (best, " ".join(cmd)))
PY
    }
    bench "$build/mom" version
    if [ -x "$build/tests/mom_hello" ]; then
        bench "$build/mom" run "$build/tests/mom_hello"
    fi
    if [ -x "$build/ElfOnMac" ] && [ -f assets/busybox.elf ]; then
        bench "$build/ElfOnMac" ./assets/busybox.elf true
    fi
else
    echo "  python3 not found; skipping timing"
fi
