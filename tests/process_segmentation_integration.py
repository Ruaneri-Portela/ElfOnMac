#!/usr/bin/env python3
"""Process segmentation across launcher sessions: /proc visibility and signals.

Two launcher sessions on the same root must see and signal each other's
processes; a session on a different root must neither see nor signal them,
and unrelated host processes stay out of reach.
"""
import argparse
import os
from pathlib import Path
import pty
import signal
import subprocess
import tempfile
import time


def run_guest(launcher, extra, guest, root, argv, should_succeed, label,
              stdin=None):
    result = subprocess.run(
        [str(launcher), *extra, '--root', str(root), str(guest), *argv],
        capture_output=True, text=True, timeout=8, stdin=stdin,
    )
    ok = result.returncode == 0
    if ok != should_succeed:
        raise AssertionError(
            f'{label}: expected success={should_succeed}, '
            f'exit={result.returncode}, stdout={result.stdout!r}, '
            f'stderr={result.stderr!r}'
        )
    print(f'{label}: {"ok" if ok else "denied"} (exit {result.returncode})')
    return result


def process_state(pid):
    return subprocess.run(['ps', '-o', 'stat=', '-p', str(pid)],
                          capture_output=True, text=True).stdout.strip()


# O convidado e Linux: numeros de sinal sao os do Linux, nao os do macOS.
LINUX_SIGCONT = 18
LINUX_SIGSTOP = 19


def wait_process_state(pid, stopped, timeout=2.0):
    deadline = time.monotonic() + timeout
    while True:
        state = process_state(pid)
        if state.startswith('T') == stopped:
            return state
        if time.monotonic() >= deadline:
            raise AssertionError(
                f'PID {pid} state {state!r} did not become '
                f'{"stopped" if stopped else "running"}')
        time.sleep(.05)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--launcher', required=True, type=Path)
    parser.add_argument('--guest', required=True, type=Path,
                        help='Linux BusyBox matching the host ISA')
    parser.add_argument('--launcher-arg', action='append', default=[],
                        help='extra launcher argument, e.g. --backend=hvf (repeatable)')
    parser.add_argument('--policy-guest', type=Path,
                        help='static guest binary built from process_policy_linux.c '
                             'for pidfd and process-group checks')
    args = parser.parse_args()
    launcher = args.launcher.resolve()
    guest = args.guest.resolve()
    policy_guest = args.policy_guest.resolve() if args.policy_guest else None
    if not launcher.is_file() or not guest.is_file() or \
            (policy_guest is not None and not policy_guest.is_file()):
        parser.error('launcher, guest and policy guest must be existing files')

    with tempfile.TemporaryDirectory(prefix='eom-seg-same-') as same_tmp, \
         tempfile.TemporaryDirectory(prefix='eom-seg-other-') as other_tmp:
        same_root, other_root = Path(same_tmp), Path(other_tmp)
        (same_root / 'tmp').mkdir()
        (other_root / 'tmp').mkdir()
        pid_file = same_root / 'tmp' / 'guest.pid'
        leader = subprocess.Popen(
            [str(launcher), *args.launcher_arg, '--root', str(same_root),
             str(guest), 'sh', '-c', 'echo $$ > /tmp/guest.pid; read line'],
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
            stdin=subprocess.PIPE,
            start_new_session=True,
        )
        try:
            deadline = time.monotonic() + 8
            while not pid_file.exists() and leader.poll() is None and \
                    time.monotonic() < deadline:
                time.sleep(.05)
            if not pid_file.exists():
                stderr = leader.stderr.read() if leader.poll() is not None else ''
                raise AssertionError(f'guest failed to publish PID: {stderr}')
            pid = int(pid_file.read_text().strip())
            print(f'leader host PID {leader.pid}; guest $$ PID {pid}')

            run_guest(launcher, args.launcher_arg, guest, same_root,
                      ['cat', f'/proc/{pid}/comm'], True,
                      'same root /proc lookup')
            run_guest(launcher, args.launcher_arg, guest, other_root,
                      ['cat', f'/proc/{pid}/comm'], False,
                      'different root /proc lookup')
            run_guest(launcher, args.launcher_arg, guest, same_root,
                      ['sh', '-c', f'kill -0 {pid}'], True,
                      'same root signal probe')
            run_guest(launcher, args.launcher_arg, guest, other_root,
                      ['sh', '-c', f'kill -0 {pid}'], False,
                      'different root signal probe')
            run_guest(launcher, args.launcher_arg, guest, other_root,
                      ['sh', '-c', f'kill -TERM {pid}'], False,
                      'different root SIGTERM')
            if leader.poll() is not None:
                raise AssertionError('leader died from a cross-root signal')
            print('leader still alive after cross-root SIGTERM')

            run_guest(launcher, args.launcher_arg, guest, same_root,
                      ['sh', '-c', f'kill -0 {os.getpid()}'], False,
                      'unrelated host process probe')
            if policy_guest is not None:
                run_guest(launcher, args.launcher_arg, policy_guest, same_root,
                          ['0', str(pid), '0'], True,
                          'same root pidfd probe')
                run_guest(launcher, args.launcher_arg, policy_guest, other_root,
                          ['0', str(pid), '0'], False,
                          'different root pidfd probe')
                run_guest(launcher, args.launcher_arg, policy_guest, other_root,
                          ['0', str(pid), str(int(signal.SIGTERM))], False,
                          'different root pidfd SIGTERM')
                run_guest(launcher, args.launcher_arg, policy_guest, same_root,
                          ['0', str(os.getpid()), '0'], False,
                          'unrelated host pidfd probe')
                pgid = os.getpgid(pid)
                run_guest(launcher, args.launcher_arg, policy_guest, other_root,
                          ['1', str(pgid)], False,
                          'different root process-group probe')
                if process_state(pid).startswith('T'):
                    raise AssertionError('cross-root group probe stopped the leader')
                run_guest(launcher, args.launcher_arg, policy_guest, same_root,
                          ['1', str(pgid)], True,
                          'same root process-group probe')
                run_guest(launcher, args.launcher_arg, policy_guest, same_root,
                          ['1', str(pgid), str(LINUX_SIGSTOP)], True,
                          'same root process-group SIGSTOP')
                wait_process_state(pid, True)
                print('leader stopped by same-root process-group SIGSTOP')
                run_guest(launcher, args.launcher_arg, policy_guest, other_root,
                          ['1', str(pgid), str(LINUX_SIGCONT)], False,
                          'different root process-group SIGCONT')
                if not process_state(pid).startswith('T'):
                    raise AssertionError('cross-root group SIGCONT resumed the leader')
                run_guest(launcher, args.launcher_arg, policy_guest, same_root,
                          ['1', str(pgid), str(LINUX_SIGCONT)], True,
                          'same root process-group SIGCONT')
                wait_process_state(pid, False)
                print('leader resumed by same-root process-group SIGCONT')
                if leader.poll() is not None:
                    raise AssertionError('leader died from a process-group probe')

                sid = os.getsid(pid)
                same = run_guest(launcher, args.launcher_arg, policy_guest,
                                 same_root, ['3', str(pid)], True,
                                 'same root getpgid')
                if f'getpgid -> {pgid} ' not in same.stdout:
                    raise AssertionError(f'unexpected getpgid: {same.stdout!r}')
                cross = run_guest(launcher, args.launcher_arg, policy_guest,
                                  other_root, ['3', str(pid)], False,
                                  'different root getpgid')
                if 'errno=3' not in cross.stdout:
                    raise AssertionError(f'expected ESRCH: {cross.stdout!r}')
                same = run_guest(launcher, args.launcher_arg, policy_guest,
                                 same_root, ['4', str(pid)], True,
                                 'same root getsid')
                if f'getsid -> {sid} ' not in same.stdout:
                    raise AssertionError(f'unexpected getsid: {same.stdout!r}')
                cross = run_guest(launcher, args.launcher_arg, policy_guest,
                                  other_root, ['4', str(pid)], False,
                                  'different root getsid')
                if 'errno=3' not in cross.stdout:
                    raise AssertionError(f'expected ESRCH: {cross.stdout!r}')
                run_guest(launcher, args.launcher_arg, policy_guest, same_root,
                          ['5', '0', '0'], True, 'setpgid self')
                cross = run_guest(launcher, args.launcher_arg, policy_guest,
                                  other_root, ['5', str(pid), str(pgid)], False,
                                  'different root setpgid')
                if 'errno=3' not in cross.stdout:
                    raise AssertionError(f'expected ESRCH: {cross.stdout!r}')
                cross = run_guest(launcher, args.launcher_arg, policy_guest,
                                  other_root, ['5', '0', str(pgid)], False,
                                  'different root setpgid target')
                if 'errno=1' not in cross.stdout:
                    raise AssertionError(f'expected EPERM: {cross.stdout!r}')
                same = run_guest(launcher, args.launcher_arg, policy_guest,
                                 same_root, ['5', '0', str(pgid)], False,
                                 'same root setpgid foreign group')
                if 'errno=1' not in same.stdout and 'errno=3' not in same.stdout:
                    raise AssertionError(f'expected EPERM/ESRCH: {same.stdout!r}')

                master, slave = pty.openpty()
                try:
                    run_guest(launcher, args.launcher_arg, policy_guest,
                              same_root, ['8'], True,
                              'pty session/foreground group', stdin=slave)
                finally:
                    os.close(master)
                    os.close(slave)

                run_guest(launcher, args.launcher_arg, policy_guest, same_root,
                          ['0', str(pid), str(int(signal.SIGKILL))], True,
                          'same root pidfd SIGKILL')
            else:
                run_guest(launcher, args.launcher_arg, guest, same_root,
                          ['sh', '-c', f'kill -KILL {pid}'], True,
                          'same root SIGKILL')
            try:
                leader.wait(timeout=5)
            except subprocess.TimeoutExpired:
                raise AssertionError('leader survived same-root termination')
            print(f'leader exited after same-root termination: {leader.returncode}')
            run_guest(launcher, args.launcher_arg, guest, same_root,
                      ['cat', f'/proc/{pid}/comm'], False,
                      'exited PID /proc lookup')
        finally:
            if leader.poll() is None:
                os.killpg(leader.pid, signal.SIGKILL)
                leader.wait(timeout=5)
            if leader.stderr:
                leader.stderr.close()


if __name__ == '__main__':
    main()
