#!/usr/bin/env python3
"""Check that a nested launch through /dev/eom stays inside the guest root.

/dev/eom is the launcher node exposed to the guest. Running
``/dev/eom /bin/sh`` must execute the rootfs shell (Linux uname), never the
macOS shell that would answer ``Darwin``.
"""
import argparse
import subprocess
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--launcher', required=True, type=Path)
    parser.add_argument('--root', required=True, type=Path)
    parser.add_argument('--shell', default='/bin/sh')
    parser.add_argument('--timeout', type=float, default=30)
    args = parser.parse_args()
    if not args.launcher.is_file() or not args.root.is_dir():
        parser.error('launcher must be a file and root must be a directory')

    command = [
        str(args.launcher.resolve()), '--root', str(args.root.resolve()),
        args.shell, '-c', '/dev/eom /bin/sh -c "uname -s"',
    ]
    result = subprocess.run(command, capture_output=True, text=True,
                            timeout=args.timeout)
    output = result.stdout.strip()
    if result.returncode != 0 or output != 'Linux':
        raise SystemExit(
            f'/dev/eom nested launch escaped the root: exit={result.returncode} '
            f'stdout={result.stdout!r} stderr={result.stderr!r}'
        )
    print('/dev/eom nested launch stayed in the guest root: uname -s = Linux')


if __name__ == '__main__':
    main()
