#!/usr/bin/env python3
"""Exercise cross-launcher /proc visibility with a static BusyBox guest."""
import argparse
import os
from pathlib import Path
import signal
import shutil
import subprocess
import tempfile
import time


def run_lookup(launcher, extra, guest, root, pid, should_be_visible):
    result = subprocess.run(
        [str(launcher), *extra, '--root', str(root), str(guest), 'cat',
         f'/proc/{pid}/comm'],
        capture_output=True, text=True, timeout=8,
    )
    visible = result.returncode == 0 and bool(result.stdout.strip())
    if visible != should_be_visible:
        raise AssertionError(
            f'root={root}: expected visible={should_be_visible}, '
            f'exit={result.returncode}, stdout={result.stdout!r}, '
            f'stderr={result.stderr!r}'
        )
    return result.stdout.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--launcher', required=True, type=Path)
    parser.add_argument('--guest', required=True, type=Path,
                        help='Linux BusyBox matching the host ISA')
    parser.add_argument('--interpreter', type=Path,
                        help='host file for the guest ELF PT_INTERP, for dynamic BusyBox')
    parser.add_argument('--launcher-arg', action='append', default=[],
                        help='extra launcher argument, e.g. --backend=hvf (repeatable)')
    parser.add_argument('--pid-source', choices=('guest', 'host'), default='guest',
                        help='PID to look up: guest $$ (default) or the launcher host PID')
    args = parser.parse_args()
    launcher = args.launcher.resolve()
    guest = args.guest.resolve()
    interpreter = args.interpreter.resolve() if args.interpreter else None
    if (not launcher.is_file() or not guest.is_file() or
            (interpreter is not None and not interpreter.is_file())):
        parser.error('launcher and guest must be existing files')

    with tempfile.TemporaryDirectory(prefix='eom-proc-same-') as same_tmp, \
         tempfile.TemporaryDirectory(prefix='eom-proc-other-') as other_tmp:
        same_root, other_root = Path(same_tmp), Path(other_tmp)
        (same_root / 'tmp').mkdir()
        (other_root / 'tmp').mkdir()
        if interpreter is not None:
            for root in (same_root, other_root):
                interpreter_dir = root / 'lib'
                interpreter_dir.mkdir(parents=True)
                shutil.copy2(interpreter, interpreter_dir / interpreter.name)
        pid_file = same_root / 'tmp' / 'guest.pid'
        command = ('echo $$ > /tmp/guest.pid; read line'
                   if args.pid_source == 'guest' else 'read line')
        leader = subprocess.Popen(
            [str(launcher), *args.launcher_arg, '--root', str(same_root),
             str(guest), 'sh', '-c', command],
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
            stdin=subprocess.PIPE,
            start_new_session=True,
        )
        try:
            if args.pid_source == 'guest':
                deadline = time.monotonic() + 8
                while not pid_file.exists() and leader.poll() is None and \
                        time.monotonic() < deadline:
                    time.sleep(.05)
                if not pid_file.exists():
                    stderr = leader.stderr.read() if leader.poll() is not None else ''
                    raise AssertionError(f'guest failed to publish PID: {stderr}')
                pid = int(pid_file.read_text().strip())
                print(f'leader host PID {leader.pid}; guest $$ PID {pid}')
            else:
                pid = leader.pid
                print(f'leader host PID {pid} (guest-visible PID may differ)')

            comm = run_lookup(launcher, args.launcher_arg, guest, same_root,
                              pid, True)
            print(f'same root sees PID {pid}: {comm}')
            run_lookup(launcher, args.launcher_arg, guest, other_root, pid, False)
            print(f'different root hides PID {pid}')

            os.killpg(leader.pid, signal.SIGTERM)
            try:
                leader.wait(timeout=5)
            except subprocess.TimeoutExpired:
                os.killpg(leader.pid, signal.SIGKILL)
                leader.wait(timeout=5)
            leader = None
            run_lookup(launcher, args.launcher_arg, guest, same_root, pid, False)
            print(f'exited PID {pid} is hidden')
        finally:
            if leader is not None and leader.poll() is None:
                os.killpg(leader.pid, signal.SIGKILL)
                leader.wait(timeout=5)
            if leader is not None and leader.stderr:
                leader.stderr.close()


if __name__ == '__main__':
    main()
