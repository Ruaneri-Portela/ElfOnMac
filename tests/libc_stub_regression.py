#!/usr/bin/env python3
"""Native integration tests for missing ld.so/libc, bind I/O and diagnostics."""
import argparse
import os
import shutil
import tempfile
from pathlib import Path
from loader_regression import run

def check(exe, args, expected):
    rc, out, err = run(exe, *args)
    assert rc == 0 and out.strip().splitlines() == expected, (args, rc, out, err)
    print("PASS:", args)

def main():
    p = argparse.ArgumentParser()
    p.add_argument("executable", type=Path)
    p.add_argument("fixtures", type=Path)
    args = p.parse_args()
    exe = args.executable.resolve(strict=True)
    fixtures = args.fixtures.resolve(strict=True)
    check(exe, [fixtures / "guest.elf"], ["stub-ok 42", "fini"])
    with tempfile.TemporaryDirectory(prefix="eom-bind-ci-") as tmp:
        base = Path(tmp)
        root, host = base / "root", base / "host"
        (root / "bin").mkdir(parents=True)
        (root / "mnt").mkdir()
        (root / "elfonmac-test").mkdir()
        host.mkdir()
        shutil.copy2(fixtures / "guest.elf", root / "bin" / "guest")
        # The interpreter exists, but no guest libc is present. It must not
        # be entered: automatic missing-libc detection chooses the bridge.
        shutil.copy2(fixtures / "guest.elf", root / "elfonmac-test" / "ld-linux.so")
        (host / "input").write_text("hello")
        check(exe, ["--root", root, "--bind", f"{host}:/mnt/shared",
                    "/bin/guest", "bind"], ["stub-ok 42", "bind-ok", "fini"])
        assert (host / "output").read_text() == "host-ok"
    rc, out, err = run(exe, fixtures / "unknown.elf")
    assert rc != 0 and "unsupported symbol elfonmac_unknown_symbol" in err, (rc,out,err)
    print("PASS: unsupported symbol rejected")
if __name__ == "__main__":
    main()
