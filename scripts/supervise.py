#!/usr/bin/env python3
"""Run a loader in a fresh process group with sampled resource limits.

Not a sandbox: a native guest can bypass syscall hooks. RSS includes shared
pages in each process and CPU sampling can miss very short-lived children.
"""
import argparse
import math
import os
import signal
import subprocess
import sys
import time


def cpu_time(value):
    days, sep, rest = value.partition('-')
    seconds = 0.0
    for part in (rest if sep else days).split(':'):
        seconds = seconds * 60 + float(part)
    return (float(days) * 86400 if sep else 0.0) + seconds


def group_sample(pgid):
    result = subprocess.run(['ps', '-axo', 'pid=,pgid=,rss=,time=,stat='],
                            check=True, text=True, capture_output=True, timeout=3)
    rss = 0
    cpu = {}
    leader_exited = False
    for line in result.stdout.splitlines():
        fields = line.split()
        if len(fields) != 5:
            continue
        pid, group, memory, elapsed, state = fields
        if int(group) == pgid:
            rss += int(memory)
            cpu[int(pid)] = cpu_time(elapsed)
            if int(pid) == pgid and state.startswith('Z'):
                leader_exited = True
    return rss, cpu, leader_exited


def positive(value):
    number = float(value)
    if not math.isfinite(number) or number <= 0:
        raise argparse.ArgumentTypeError('expected a finite positive number')
    return number


def stop_group(child, grace):
    pgid = child.pid
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(pgid, sig)
        except ProcessLookupError:
            return
        except PermissionError:
            # On macOS a group containing only an unreaped zombie leader may
            # report EPERM. Reap an exited leader, then retry: ESRCH means the
            # group is gone, while a remaining descendant is still signaled.
            if child.poll() is None:
                raise
            try:
                os.killpg(pgid, sig)
            except ProcessLookupError:
                return
        if sig == signal.SIGTERM:
            time.sleep(grace)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--wall-seconds', type=positive, default=120)
    parser.add_argument('--rss-mib', type=positive)
    parser.add_argument('--cpu-seconds', type=positive)
    parser.add_argument('--interval', type=positive, default=0.1)
    parser.add_argument('--grace', type=positive, default=0.25)
    parser.add_argument('command', nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ['--'] else args.command
    if not command or args.interval > 1 or args.grace > 5:
        parser.error('provide a command; interval <= 1 and grace <= 5 seconds')
    env = dict(os.environ, EOM_SUPERVISED='1')
    start = time.monotonic()
    interrupted = 0

    def on_signal(sig, _):
        nonlocal interrupted
        interrupted = sig

    old = {sig: signal.signal(sig, on_signal) for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP)}
    try:
        child = subprocess.Popen(command, env=env, start_new_session=True)
    except OSError as exc:
        print(f'ElfOnMac supervisor: {exc}', file=sys.stderr)
        return 125
    seen = {}
    total_cpu = 0.0
    reason = None
    code = 125
    normal_exit = False
    try:
        while True:
            if interrupted:
                code = 128 + interrupted
                reason = 'interrupted'
                break
            if time.monotonic() - start >= args.wall_seconds:
                code, reason = 124, 'wall-clock limit'
                break
            rss, cpu, leader_exited = group_sample(child.pid)
            for pid, value in cpu.items():
                previous = seen.get(pid, 0.0)
                total_cpu += value - previous if value >= previous else value
            seen = cpu
            if args.rss_mib is not None and rss > args.rss_mib * 1024:
                code, reason = 125, 'aggregate RSS limit'
                break
            if args.cpu_seconds is not None and total_cpu >= args.cpu_seconds:
                code, reason = 125, 'sampled CPU limit'
                break
            if leader_exited:
                normal_exit = True
                break
            time.sleep(min(args.interval, max(0, args.wall_seconds - (time.monotonic() - start))))
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        reason = f'supervisor error: {exc}'
    finally:
        # Only the newly created session's process group is targeted.
        # Even a successful leader exit must not leave guest descendants.
        try:
            stop_group(child, args.grace)
            # Retain the leader PID until the whole group has been signaled.
            rc = child.wait(timeout=5)
            if normal_exit:
                code = rc if rc >= 0 else 128 - rc
        except (OSError, subprocess.SubprocessError) as exc:
            print(f'ElfOnMac supervisor: cleanup failed: {exc}', file=sys.stderr)
            code = 125
        for sig, handler in old.items():
            signal.signal(sig, handler)
    if reason:
        print(f'ElfOnMac supervisor: {reason}', file=sys.stderr)
    return code


if __name__ == '__main__':
    sys.exit(main())
