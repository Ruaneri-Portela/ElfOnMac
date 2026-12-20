#!/usr/bin/env python3
"""Check --block on macOS with two disposable, unmounted disk images."""

import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import tempfile


def attach_image(stack, image, sector):
    with image.open("wb") as stream:
        stream.write(sector)
        stream.truncate(1024 * 1024)
    info = plistlib.loads(subprocess.check_output([
        "hdiutil", "attach", "-plist", "-readonly", "-nomount", "-nobrowse",
        "-imagekey", "diskimage-class=CRawDiskImage", str(image),
    ], timeout=30))
    devices = []
    for entry in info["system-entities"]:
        device = entry.get("dev-entry", "")
        match = re.fullmatch(r"/dev/disk(\d+)", device)
        if match:
            stack.callback(subprocess.run, ["hdiutil", "detach", device],
                           check=True, capture_output=True, timeout=30)
            devices.append(int(match[1]))
    if len(devices) != 1 or not 0 <= devices[0] < 26:
        raise RuntimeError(f"{image.name}: expected one disk in the supported range 0–25, got {devices}")
    return "sd" + chr(ord("a") + devices[0])


def check_root(launcher, root, allowed, excluded, sector):
    env = os.environ.copy()
    env.pop("EOM_TMP_DIR", None)
    command = [str(launcher), "--root", str(root), "--block", allowed, "/busybox"]

    def guest(*args, check=True):
        return subprocess.run([*command, *args], env=env, capture_output=True,
                              timeout=15, check=check)

    dev_names = guest("ls", "-1", "/dev").stdout.decode().splitlines()
    partitions = guest("cat", "/proc/partitions").stdout.decode().splitlines()
    listed = {name for name in dev_names if name.startswith("sd")}
    listed_partitions = {line.split()[-1] for line in partitions[1:] if line.strip()}
    if listed != {allowed} or listed_partitions != {allowed}:
        raise AssertionError(f"{root.name}: /dev={listed}, /proc/partitions={listed_partitions}")

    read = guest("dd", f"if=/dev/{allowed}", "bs=512", "count=1")
    if read.stdout != sector:
        raise AssertionError(f"{root.name}: /dev/{allowed} did not return its image's sector")
    denied = guest("dd", f"if=/dev/{excluded}", "bs=512", "count=1", check=False)
    if denied.returncode != 1 or denied.stdout or b"No such file or directory" not in denied.stderr:
        raise AssertionError(f"{root.name}: expected ENOENT, got {denied!r}")
    print(f"{root.name}: /dev and /proc/partitions list only {allowed}; "
          f"read 512 matching bytes; {excluded} open denied (ENOENT)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--launcher", type=Path, required=True)
    parser.add_argument("--guest", type=Path, required=True, help="matching static Linux BusyBox")
    args = parser.parse_args()
    launcher = args.launcher.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="eom-block-") as temp, ExitStack() as stack:
        work = Path(temp)
        sectors = [label.ljust(512, b"\0") for label in (b"ElfOnDarwin A", b"ElfOnDarwin B")]
        devices = [attach_image(stack, work / f"{index}.img", sector)
                   for index, sector in enumerate(sectors)]
        if devices[0] == devices[1]:
            raise AssertionError("images must have distinct devices")
        for index, name in enumerate(("root-a", "root-b")):
            root = work / name
            root.mkdir()
            shutil.copy2(args.guest, root / "busybox")
            check_root(launcher, root, devices[index], devices[1 - index], sectors[index])


if __name__ == "__main__":
    main()
