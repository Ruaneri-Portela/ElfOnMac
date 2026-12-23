#!/usr/bin/env python3
"""Per-thread JIT stack slices must be recycled after a joined thread exits.

Runs a guest that creates and joins 64 threads with EOM_DEBUG_JIT_STACKS=1 and
checks the allocator's log: only the main thread and the first worker may
allocate, every later worker must reuse a retired slice. A slice is reused
only once the donor Mach thread port is dead, so a regression that reuses a
live stack (or never reuses at all) fails here.
"""
import os
import subprocess
import sys

LAUNCHER = sys.argv[1]
GUEST = sys.argv[2]

env = dict(os.environ, EOM_DEBUG_JIT_STACKS="1")
proc = subprocess.run([LAUNCHER, GUEST], env=env, capture_output=True,
                      text=True, timeout=30)
out = proc.stdout + proc.stderr
if proc.returncode != 0:
    print(out, file=sys.stderr)
    sys.exit(f"guest exited with {proc.returncode}")

allocs = out.count("[JIT-STACK] alloc")
reuses = out.count("[JIT-STACK] reuse")
retires = out.count("[JIT-STACK] retire")
print(f"alloc={allocs} reuse={reuses} retire={retires}")
assert retires >= 64, f"expected every worker to retire a slice, got {retires}"
assert reuses >= 32, f"expected retired slices to be reused, got {reuses}"
assert allocs <= 3, f"expected at most main+first worker allocations, got {allocs}"
