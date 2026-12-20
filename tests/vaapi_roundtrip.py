#!/usr/bin/env python3
"""Encode and decode through the Alpine FFmpeg VA-API entry points."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=Path)
    parser.add_argument("rootfs", type=Path)
    parser.add_argument("shims", type=Path)
    args = parser.parse_args()
    launcher, rootfs, shims = (p.resolve() for p in (args.launcher, args.rootfs, args.shims))
    width, height, frames = 320, 240, 60
    with tempfile.TemporaryDirectory(prefix="vaapi-test-", dir=shims.parent) as temp:
        base = ["timeout", "-k", "1", "30", launcher, "--root", rootfs, "--vaapi",
                "--bind", f"{temp}:/mnt/eom-video",
                "/usr/bin/ffmpeg", "-nostdin", "-hide_banner", "-y"]
        env = dict(os.environ, ELFONMAC_VAAPI_LIB_PATH=str(shims))
        encoded = "/mnt/eom-video/encoded.h264"
        subprocess.run([*base, "-init_hw_device", "vaapi=eom:/dev/null",
                        "-filter_hw_device", "eom", "-f", "lavfi", "-i",
                        f"testsrc2=size={width}x{height}:rate=25", "-frames:v", str(frames),
                        "-vf", "format=nv12,hwupload", "-c:v", "h264_vaapi",
                        "-profile:v", "main", "-rc_mode", "VBR", "-b:v", "500k",
                        "-bf", "0", "-f", "h264", encoded], env=env, check=True)
        subprocess.run([*base, "-hwaccel", "vaapi", "-hwaccel_device", "/dev/null",
                        "-hwaccel_output_format", "vaapi", "-i", encoded,
                        "-vf", "hwdownload,format=nv12", "-f", "rawvideo",
                        "/mnt/eom-video/hardware.nv12"], env=env, check=True)
        subprocess.run([*base, "-hwaccel", "none", "-i", encoded, "-vf", "format=nv12",
                        "-f", "rawvideo", "/mnt/eom-video/software.nv12"], env=env, check=True)
        hardware = (Path(temp) / "hardware.nv12").read_bytes()
        software = (Path(temp) / "software.nv12").read_bytes()
        expected = width * height * 3 // 2 * frames
        if len(hardware) != expected or len(software) != expected:
            raise SystemExit(f"Expected {expected} decoded bytes; got {len(hardware)} and {len(software)}")
        # Permit small implementation-specific rounding differences.
        difference = sum(abs(a - b) for a, b in zip(hardware, software)) / expected
        if difference > 1:
            raise SystemExit(f"Decoded pixels differ from software (mean error {difference:.3f})")
        print(f"VA-API H.264: {frames} frames encoded and decoded; mean NV12 error {difference:.3f}")


if __name__ == "__main__":
    main()
