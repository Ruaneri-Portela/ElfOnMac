#!/usr/bin/env python3
"""Check --block partition selection on macOS with two disposable MBR disk images."""

import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import tempfile

SECTOR = 512
DISK_SECTORS = 64


def partition_image(image, markers):
    """Write an MBR image with two Linux partitions; markers[0] is at LBA 1,
    markers[1] is at LBA 16. Each partition is 8 sectors."""
    starts = (1, 16)
    with image.open("wb") as stream:
        mbr = bytearray(SECTOR)
        for index, start in enumerate(starts):
            offset = 446 + index * 16
            mbr[offset + 4] = 0x83
            struct.pack_into("<I", mbr, offset + 8, start)
            struct.pack_into("<I", mbr, offset + 12, 8)
        mbr[510] = 0x55
        mbr[511] = 0xAA
        stream.write(mbr)
        for start, marker in zip(starts, markers):
            stream.seek(start * SECTOR)
            stream.write(marker.ljust(SECTOR, b"\0"))
        stream.truncate(DISK_SECTORS * SECTOR)


def attach_image(stack, image):
    info = plistlib.loads(subprocess.check_output([
        "hdiutil", "attach", "-plist", "-readonly", "-nomount", "-nobrowse",
        "-imagekey", "diskimage-class=CRawDiskImage", str(image),
    ], timeout=30))
    disk_index = None
    partitions = {}
    for entry in info["system-entities"]:
        device = entry.get("dev-entry", "")
        whole = re.fullmatch(r"/dev/disk(\d+)", device)
        part = re.fullmatch(r"/dev/disk(\d+)s(\d+)", device)
        if whole:
            disk_index = int(whole[1])
            stack.callback(subprocess.run, ["hdiutil", "detach", device],
                           check=True, capture_output=True, timeout=30)
        elif part:
            index = int(part[1])
            if disk_index is None or disk_index == index:
                disk_index = index
            partitions[int(part[2])] = device
    if disk_index is None or not 0 <= disk_index < 26 or set(partitions) != {1, 2}:
        raise RuntimeError(f"{image.name}: expected disks 0-25 with partitions 1 and 2, "
                           f"got disk={disk_index} partitions={partitions}")
    stem = "sd" + chr(ord("a") + disk_index)
    return stem, {number: f"{stem}{number}" for number in partitions}


def check_root(launcher, root, allowed, excluded, sector):
    env = os.environ.copy()
    env.pop("EOM_TMP_DIR", None)
    command = [str(launcher), "--root", str(root), "--block", allowed, "/busybox"]

    def guest(*args, check=True):
        return subprocess.run([*command, *args], env=env, capture_output=True,
                              timeout=15, check=check)

    dev_names = guest("ls", "-1", "/dev").stdout.decode().splitlines()
    listed = {name for name in dev_names if name.startswith("sd")}
    partitions_text = guest("cat", "/proc/partitions").stdout.decode().splitlines()
    listed_partitions = {line.split()[-1] for line in partitions_text[1:] if line.strip()}
    sys_block = set(guest("ls", "-1", "/sys/block").stdout.decode().splitlines())
    sys_class_block = set(guest("ls", "-1", "/sys/class/block").stdout.decode().splitlines())
    for label, listed_devices in (("/dev", listed), ("/proc/partitions", listed_partitions),
                                  ("/sys/block", sys_block),
                                  ("/sys/class/block", sys_class_block)):
        if listed_devices != {allowed}:
            raise AssertionError(f"{root.name}: {label}={listed_devices}, expected {{{allowed}}}")

    read = guest("dd", f"if=/dev/{allowed}", "bs=512", "count=1")
    if read.stdout != sector:
        raise AssertionError(f"{root.name}: /dev/{allowed} did not return its partition sector")

    attr = guest("cat", f"/sys/block/{allowed}/dev").stdout.decode().strip()
    if not re.fullmatch(r"\d+:\d+", attr):
        raise AssertionError(f"{root.name}: /sys/block/{allowed}/dev={attr!r}")

    for name in excluded:
        denied = guest("dd", f"if=/dev/{name}", "bs=512", "count=1", check=False)
        if denied.returncode != 1 or denied.stdout or b"No such file or directory" not in denied.stderr:
            raise AssertionError(f"{root.name}: /dev/{name} expected ENOENT, got {denied!r}")
        denied_sys = guest("cat", f"/sys/block/{name}/size", check=False)
        if denied_sys.returncode == 0 or b"No such file or directory" not in denied_sys.stderr:
            raise AssertionError(f"{root.name}: /sys/block/{name} expected ENOENT, got {denied_sys!r}")

    print(f"{root.name}: /dev, /proc/partitions, /sys/block and /sys/class/block list only "
          f"{allowed}; read 512 matching bytes; all {len(excluded)} excluded devices and "
          f"their /sys entries denied with ENOENT")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--launcher", type=Path, required=True)
    parser.add_argument("--guest", type=Path, required=True, help="matching static Linux BusyBox")
    args = parser.parse_args()
    launcher = args.launcher.resolve(strict=True)
    markers_a = [b"ElfOnDarwin P1 A", b"ElfOnDarwin P2 A"]
    markers_b = [b"ElfOnDarwin P1 B", b"ElfOnDarwin P2 B"]
    with tempfile.TemporaryDirectory(prefix="eom-block-part-") as temp, ExitStack() as stack:
        work = Path(temp)
        image_a, image_b = work / "a.img", work / "b.img"
        partition_image(image_a, markers_a)
        partition_image(image_b, markers_b)
        stem_a, parts_a = attach_image(stack, image_a)
        stem_b, parts_b = attach_image(stack, image_b)
        if stem_a == stem_b:
            raise AssertionError("images must have distinct disks")
        roots = []
        for name in ("root-a", "root-b"):
            root = work / name
            root.mkdir()
            shutil.copy2(args.guest, root / "busybox")
            roots.append(root)

        # root-a sees only partition 1 of image A; root-b sees only partition 2
        # of image B. Every other whole disk/partition must be denied.
        allowed_a, excluded_a = parts_a[1], [stem_a, parts_a[2], stem_b, parts_b[1], parts_b[2]]
        allowed_b, excluded_b = parts_b[2], [stem_b, parts_b[1], stem_a, parts_a[1], parts_a[2]]
        check_root(launcher, roots[0], allowed_a, excluded_a, markers_a[0].ljust(512, b"\0"))
        check_root(launcher, roots[1], allowed_b, excluded_b, markers_b[1].ljust(512, b"\0"))


if __name__ == "__main__":
    main()
