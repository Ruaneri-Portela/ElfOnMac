#!/usr/bin/env python3
"""Run every enabled BusyBox applet's --help path from guest shell chains.

Usage: python3 tests/bb_shell_chain.py LOADER ROOT
The root must be one of the BusyBox chroots in assets/.
"""
import os
from pathlib import Path
import subprocess
import sys


def run_capture(command, *, env, timeout):
    return subprocess.run(command, capture_output=True, text=True, env=env,
                          stdin=subprocess.DEVNULL, timeout=timeout)


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} LOADER ROOT")
    loader = Path(sys.argv[1]).resolve(strict=True)
    root = Path(sys.argv[2]).resolve(strict=True)
    alpine_busybox = root / "bin/busybox"
    busybox = alpine_busybox if alpine_busybox.exists() else root / "usr/local/bin/busybox"
    if not busybox.exists():
        raise SystemExit(f"BusyBox not found in {root}")
    guest_busybox = "/" + busybox.relative_to(root).as_posix()
    env = os.environ.copy()
    env["TMPDIR"] = "/tmp"

    listed = run_capture(
        [str(loader), "--root", str(root), "--exec", guest_busybox, "--list"],
        env=env, timeout=15)
    if listed.returncode:
        raise SystemExit(f"BusyBox --list failed: {listed.stderr}")
    applets = sorted(set(listed.stdout.split()))
    if not applets:
        raise SystemExit("BusyBox --list returned no applets")

    shells = []
    for shell in ("sh", "ash", "bash"):
        path = root / "bin" / shell
        if path.exists():
            shells.append((shell, "/" + path.relative_to(root).as_posix(),
                           None))
        elif shell in applets:
            shells.append((shell, guest_busybox, shell))
    if not shells:
        raise SystemExit("No guest shell found")

    script = (
        'bb=$1; shift\n'
        'for applet do\n'
        '  seconds=2\n'
        '  [ "$applet" = nologin ] && seconds=8\n'
        '  [ "$applet" = yes ] && seconds=1\n'
        '  "$bb" timeout -k 1 "$seconds" "$bb" "$applet" --help '
        '>/dev/null 2>&1\n'
        '  rc=$?\n'
        '  printf "%s\\t%d\\n" "$applet" "$rc"\n'
        'done\n'
    )
    crash_codes = {134, 136, 137, 139, 247, 248, 249, 250}
    for shell, executable, applet in shells:
        command = [str(loader), "--root", str(root), "--exec", executable]
        if applet:
            command.append(applet)
        command += ["-c", script, "bb-shell-chain", guest_busybox, *applets]
        result = run_capture(command, env=env, timeout=900)
        if result.returncode:
            print(f"{shell}: chain failed rc={result.returncode}: "
                  f"{result.stderr[-500:]}")
            continue
        rows = {}
        for line in result.stdout.splitlines():
            name, _, value = line.partition("\t")
            try:
                rows[name] = int(value)
            except ValueError:
                continue
        missing = sorted(set(applets) - set(rows))
        crashes = sorted((name, rc) for name, rc in rows.items()
                         if rc in crash_codes)
        timed_out = sorted(name for name, rc in rows.items() if rc == 124)
        print(f"{shell}: listed={len(applets)} chained={len(rows)} "
              f"missing={len(missing)} crashes={len(crashes)} "
              f"timeouts={len(timed_out)}")
        if missing:
            print("  missing:", ", ".join(missing))
        if crashes:
            print("  crashes:", crashes)
        if timed_out:
            print("  bounded timeouts:", ", ".join(timed_out))
    print(f"BusyBox applets listed: {len(applets)}")
    print("BusyBox ssl_client applet:",
          "enabled" if "ssl_client" in applets else "not enabled")


if __name__ == "__main__":
    main()
