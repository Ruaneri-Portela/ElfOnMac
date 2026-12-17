#!/usr/bin/env python3
"""Test real Linux guest syscalls through the native JIT on both hosts."""
import sys
from pathlib import Path
from loader_regression import run

if __name__ == "__main__":
    loader, guest = (Path(p).resolve(strict=True) for p in sys.argv[1:])
    rc, out, err = run(loader, guest)
    assert rc == 0 and out.strip() == "event-wait-ok", (rc, out, err)
    print("PASS: native guest event waits")
