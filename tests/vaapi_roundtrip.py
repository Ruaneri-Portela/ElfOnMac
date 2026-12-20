#!/usr/bin/env python3
"""Encode and decode through the Alpine FFmpeg VA-API entry points.

H.264 and JPEG are encoded by the VA-API driver itself. VP9 and AV1 have
no VideoToolbox encoder on current hardware, so their source is encoded
in software and only the decode path goes through VA-API. Every
hardware-decoded NV12 frame is compared with the software decoder when
the codec allows it.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

CODECS = [
    # name, host software encoder, VA-API encoder, container, frames, compare, VA-API args
    ("h264", None, "h264_vaapi", "h264", 12, False,
     ["-profile:v", "main", "-rc_mode", "VBR", "-b:v", "500k", "-bf", "0"]),
    ("vp9", "libvpx-vp9", None, "webm", 12, True, []),
    ("av1", "libsvtav1", None, "mkv", 12, True, []),
    ("jpeg", None, "mjpeg_vaapi", "mjpeg", 1, True, []),
]


def run(cmd, retries, env=None):
    for attempt in range(retries + 1):
        try:
            subprocess.run(cmd, env=env, check=True)
            return
        except subprocess.CalledProcessError:
            if attempt == retries:
                raise
            print(f"RETRY {attempt + 1}/{retries}: {' '.join(map(str, cmd[-6:]))}",
                  flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=Path)
    parser.add_argument("rootfs", type=Path)
    parser.add_argument("shims", type=Path)
    parser.add_argument("--codec", action="append",
                        help="only this codec (h264/vp9/av1/jpeg); repeatable")
    parser.add_argument("--retries", type=int, default=0,
                        help="retry a failed step (guest threading is racy)")
    parser.add_argument("--native-transcode", action="store_true",
                        help="require an IOSurface-backed H.264 decode/encode without download")
    args = parser.parse_args()
    launcher, rootfs, shims = (p.resolve() for p in (args.launcher, args.rootfs, args.shims))
    width, height = 320, 240
    with tempfile.TemporaryDirectory(prefix="vaapi-test-", dir=shims.parent) as temp:
        base = ["timeout", "-k", "1", "60", launcher, "--root", rootfs, "--vaapi",
                "--bind", f"{temp}:/mnt/eom-video",
                "/usr/bin/ffmpeg", "-nostdin", "-hide_banner", "-y"]
        env = dict(os.environ, ELFONMAC_VAAPI_LIB_PATH=str(shims))
        guest = "/mnt/eom-video"
        host_ffmpeg = shutil.which("ffmpeg")
        source = f"testsrc2=size={width}x{height}:rate=25"
        for name, host_encoder, vaapi_encoder, container, frames, compare, vaapi_args in CODECS:
            if args.codec and name not in args.codec:
                continue
            encoded = f"{guest}/{name}.{container}"
            hardware = f"{guest}/{name}-hardware.nv12"
            software = f"{guest}/{name}-software.nv12"
            if host_encoder:
                if not host_ffmpeg:
                    print(f"VA-API {name}: skipped (host ffmpeg is needed to create the input)")
                    continue
                run([host_ffmpeg, "-hide_banner", "-loglevel", "error", "-y",
                     "-f", "lavfi", "-i", source,
                     "-frames:v", str(frames), "-pix_fmt", "yuv420p",
                     "-c:v", host_encoder, str(Path(temp) / f"{name}.{container}")],
                    args.retries)
            else:
                run([*base, "-init_hw_device", "vaapi=eom:/dev/null",
                     "-filter_hw_device", "eom", "-f", "lavfi", "-i", source,
                     "-frames:v", str(frames), "-vf", "format=nv12,hwupload",
                     "-c:v", vaapi_encoder, *vaapi_args,
                     "-f", container, encoded],
                    args.retries, env=env)
            if args.native_transcode and name == "h264":
                target = f"{guest}/native-transcode.h264"
                command = [*base, "-threads", "1", "-hwaccel", "vaapi",
                           "-hwaccel_device", "/dev/null", "-hwaccel_output_format", "vaapi",
                           "-i", encoded, "-c:v", "h264_vaapi", *vaapi_args, "-f", "h264", target]
                result = subprocess.run(command, env=dict(env, EOM_VAAPI_DEBUG="1"),
                                        stderr=subprocess.PIPE, text=True)
                if (result.returncode
                        or result.stderr.count("[VIDEO] native surface decode") < frames
                        or result.stderr.count("[VIDEO] native surface encode") != frames
                        or "[VIDEO] native surface download" in result.stderr):
                    raise SystemExit("Native transcode failed or copied pixels:\n" + result.stderr)
                if not (Path(temp) / "native-transcode.h264").stat().st_size:
                    raise SystemExit("Native transcode produced no output")
                raw = f"{guest}/native-transcode-check.nv12"
                run([*base, "-threads", "1", "-hwaccel", "none", "-i", target,
                     "-vf", "format=nv12", "-f", "rawvideo", raw], args.retries, env=env)
                if (Path(temp) / "native-transcode-check.nv12").stat().st_size != width * height * 3 // 2 * frames:
                    raise SystemExit("Native transcode decoded to an unexpected frame count")
                print("VA-API native H.264 transcode: no guest pixel download")
            run([*base, "-threads", "1", "-hwaccel", "vaapi",
                 "-hwaccel_device", "/dev/null", "-hwaccel_output_format", "vaapi",
                 "-i", encoded, "-vf", "hwdownload,format=nv12",
                 "-f", "rawvideo", hardware], args.retries, env=env)
            hw = (Path(temp) / f"{name}-hardware.nv12").read_bytes()
            expected = width * height * 3 // 2 * frames
            if len(hw) != expected:
                raise SystemExit(f"{name}: expected {expected} decoded bytes; got {len(hw)}")
            if not compare:
                print(f"VA-API {name}: {frames} frames encoded and decoded")
                continue
            run([*base, "-threads", "1", "-hwaccel", "none", "-i", encoded,
                 "-vf", "format=nv12", "-f", "rawvideo", software],
                args.retries, env=env)
            sw = (Path(temp) / f"{name}-software.nv12").read_bytes()
            if len(sw) != expected:
                raise SystemExit(f"{name}: expected {expected} software bytes; got {len(sw)}")
            # Permit small implementation-specific rounding differences.
            difference = sum(abs(a - b) for a, b in zip(hw, sw)) / expected
            if difference > 1:
                raise SystemExit(
                    f"{name}: decoded pixels differ from software (mean error {difference:.3f})")
            print(f"VA-API {name}: {frames} frames decoded; mean NV12 error {difference:.3f}")


if __name__ == "__main__":
    main()
