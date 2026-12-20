#!/usr/bin/env python3
"""Run tests/job_control_linux.c under the engine (the guest opens its own pty)."""
import argparse
import pathlib
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--launcher', required=True, type=pathlib.Path)
    parser.add_argument('--guest', required=True, type=pathlib.Path)
    args = parser.parse_args()
    process = subprocess.run(
        [str(args.launcher.resolve()), str(args.guest.resolve())],
        capture_output=True, text=True, timeout=30)
    print(f'job-control guest exit={process.returncode}')
    for line in process.stderr.splitlines():
        print(line)
    if process.returncode != 0:
        print('FAIL: terminal job control')
        return 1
    print('PASS: terminal job control')
    return 0


if __name__ == '__main__':
    sys.exit(main())
