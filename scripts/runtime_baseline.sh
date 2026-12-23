#!/bin/sh
# Phase 0 baseline for the runtime-core ecosystem (MacRuntimeCore, EOM, MOM).
# Builds the tree, runs the host regressions of the runtime seeds and records a
# few startup measurements. Use from the repository root:
#   sh scripts/runtime_baseline.sh [build-dir]
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cd "$root"
build=${1:-build}
TIMEOUT=$(command -v timeout || command -v gtimeout || true)
[ -n "$TIMEOUT" ] || {
    echo "timeout or gtimeout is required to run guest processes safely" >&2
    exit 2
}

echo "== build =="
cmake -S . -B "$build" >/dev/null
cmake --build "$build" -j4 >/dev/null
echo "ok: $build"

echo "== runtime regressions =="
ctest --test-dir "$build" -R 'mrc_|mom_' --output-on-failure

echo "== EOM smoke =="
if [ -x "$build/eom" ] && [ -f assets/busybox.elf ]; then
    "$TIMEOUT" -k 1 10 "$build/eom" ./assets/busybox.elf echo OK
fi

echo "== startup baseline (best of 7) =="
if command -v python3 >/dev/null 2>&1; then
    bench() {
        python3 - "$@" <<'PY'
import subprocess, sys, time
timeout, *cmd = sys.argv[1:]
best = None
for _ in range(7):
    start = time.perf_counter()
    subprocess.run([timeout, "-k", "1", "10", *cmd],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                   check=True)
    elapsed = (time.perf_counter() - start) * 1000.0
    best = elapsed if best is None else min(best, elapsed)
print("  %7.2f ms  %s" % (best, " ".join(cmd)))
PY
    }
    bench "$TIMEOUT" "$build/mom" version
    if [ -x "$build/tests/mom_hello" ]; then
        bench "$TIMEOUT" "$build/mom" run "$build/tests/mom_hello"
    fi
    if [ -x "$build/eom" ] && [ -f assets/busybox.elf ]; then
        bench "$TIMEOUT" "$build/eom" ./assets/busybox.elf true
    fi
else
    echo "  python3 not found; skipping timing"
fi
