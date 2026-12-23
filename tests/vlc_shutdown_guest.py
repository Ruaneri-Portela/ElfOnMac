#!/usr/bin/env python3
"""VLC 3.0 shutdown regression.

Plays the short clip shipped in the Alpine rootfs with the dummy interface and
dummy video output. VLC's teardown cancels a decoder parked in a condvar futex
wait; the cancellation must interrupt that wait so the decoder exits and the
input thread can join it. See docs/GPU_INTEROP.md section 8.12.

Usage: vlc_shutdown_guest.py <ElfOnMac launcher> [guest rootfs]
Skips with status 77 when the guest rootfs, VLC or the clip is unavailable.
"""
import os
import subprocess
import sys

ROOT = (os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else
        os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "assets", "eom-alpine")))
CLIP = "tmp/media/test.webm"
LAUNCHER = sys.argv[1] if len(sys.argv) > 1 else ""


def main() -> int:
    if not LAUNCHER or not os.path.exists(LAUNCHER):
        return 77
    if not os.path.exists(os.path.join(ROOT, "usr/bin/vlc")):
        return 77
    if not os.path.exists(os.path.join(ROOT, CLIP)):
        return 77

    cmd = [
        LAUNCHER,
        "--root",
        ROOT,
        "--no-root",
        "--block",
        "all",
        "/usr/bin/vlc",
        "-I",
        "dummy",
        "--play-and-exit",
        "--vout=dummy",
        "/" + CLIP,
    ]
    try:
        proc = subprocess.run(
            cmd,
            timeout=25,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
    except subprocess.TimeoutExpired:
        print("VLC did not exit within 25 s", file=sys.stderr)
        return 1
    if proc.returncode != 0:
        print(f"VLC exited with status {proc.returncode}\n{proc.stdout}\n{proc.stderr}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
