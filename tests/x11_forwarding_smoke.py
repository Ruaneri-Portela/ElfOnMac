#!/usr/bin/env python3
"""Verify XQuartz variables, virtual entries, and a guest X11 connection."""
import os
import shutil
import subprocess
import sys

launcher, root = sys.argv[1:3]
display = os.environ.get("DISPLAY", "")
authority = os.environ.get("XAUTHORITY") or os.path.join(
    os.environ.get("HOME", ""), ".Xauthority")
xdpyinfo = shutil.which("xdpyinfo") or "/opt/X11/bin/xdpyinfo"

if not display or not os.path.isfile(xdpyinfo) or not os.access(authority, os.R_OK):
    print("SKIP: XQuartz DISPLAY/XAUTHORITY is unavailable")
    sys.exit(77)
if shutil.which("timeout") is None:
    print("SKIP: timeout utility is unavailable")
    sys.exit(77)

def guest(*args):
    return subprocess.run(
        ["timeout", "-k", "1", "15", launcher, "--root", root,
         "--x11=xquartz", *args],
        capture_output=True, text=True, timeout=20)

for name, expected in (("DISPLAY", None),
                       ("XAUTHORITY", "/dev/x11/Xauthority")):
    result = guest("/bin/busybox", "printenv", name)
    if result.returncode:
        raise SystemExit(f"{name} lookup failed: {result.stderr.strip()}")
    value = result.stdout.strip()
    if (expected is not None and value != expected) or (
            name == "DISPLAY" and not value.startswith(":")):
        raise SystemExit(f"unexpected guest {name}: {value!r}")

result = guest("/bin/busybox", "test", "-r", "/dev/x11/Xauthority")
if result.returncode:
    raise SystemExit("guest cannot read /dev/x11/Xauthority")

result = guest("/bin/busybox", "ls", "-1", "/dev/x11")
if result.returncode or "Xauthority" not in result.stdout:
    raise SystemExit(f"/dev/x11 entries missing: {result.stdout!r} {result.stderr!r}")

result = guest("/usr/bin/xdpyinfo")
if result.returncode or "name of display:" not in result.stdout:
    raise SystemExit(f"guest cannot connect to XQuartz: {result.stderr.strip()}")

print("PASS: rooted guest XQuartz variables, entries, and display connection")
