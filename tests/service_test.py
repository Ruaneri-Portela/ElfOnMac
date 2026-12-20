#!/usr/bin/env python3
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time


SERVICE = Path(__file__).resolve().parents[1] / 'scripts' / 'elfonmac_service.py'


def client(socket_path, *args):
    if args and args[0] == 'start':
        command = [sys.executable, str(SERVICE), 'start', '--socket',
                   str(socket_path), *args[1:]]
    else:
        command = [sys.executable, str(SERVICE), *args, '--socket',
                   str(socket_path)]
    result = subprocess.run(
        command,
        capture_output=True, text=True, timeout=10,
    )
    if result.returncode:
        raise AssertionError(f'{args}: rc={result.returncode}: {result.stderr}')
    return json.loads(result.stdout)


def wait_for_file(path, process, timeout=5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists():
            return
        if process.poll() is not None:
            raise AssertionError(f'service exited unexpectedly: {process.stderr.read()}')
        time.sleep(.02)
    raise AssertionError(f'timed out waiting for {path}')


def wait_gone(pid, timeout=3):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = subprocess.run(['ps', '-o', 'stat=', '-p', str(pid)],
                                capture_output=True, text=True)
        state = result.stdout.strip()
        if not state or state.startswith('Z'):
            return
        time.sleep(.05)
    raise AssertionError(f'descendant {pid} survived service cleanup')


with tempfile.TemporaryDirectory(prefix='eom-service-test-') as directory:
    root = Path(directory)
    socket_path = root / 'service.sock'
    server = subprocess.Popen(
        [sys.executable, str(SERVICE), 'serve', '--socket', str(socket_path)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    )
    try:
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline and not socket_path.exists():
            if server.poll() is not None:
                raise AssertionError(f'service failed: {server.stderr.read()}')
            time.sleep(.02)
        assert socket_path.exists(), 'service did not create its socket'
        assert socket_path.stat().st_mode & 0o777 == 0o600
        assert client(socket_path, 'list') == []

        exited_pid = root / 'orphan-on-exit.pid'
        exit_program = (
            'import os,pathlib,time\n'
            f'path=pathlib.Path({str(exited_pid)!r})\n'
            'p=os.fork()\n'
            'if p==0:\n'
            ' path.write_text(str(os.getpid()))\n'
            ' time.sleep(20)\n'
            'else:\n'
            ' while not path.exists(): time.sleep(.01)\n'
            ' os._exit(0)\n'
        )
        first = client(socket_path, 'start', '--name', 'leader-exit', '--',
                       sys.executable, '-c', exit_program)
        wait_for_file(exited_pid, server)
        child_pid = int(exited_pid.read_text())
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            rows = client(socket_path, 'list')
            state = next(item['state'] for item in rows if item['id'] == first['id'])
            if state == 'exited':
                break
            time.sleep(.05)
        else:
            raise AssertionError('service did not reap normally exited leader')
        wait_gone(child_pid)

        stopped_pid = root / 'orphan-on-stop.pid'
        stop_program = (
            'import os,pathlib,signal,time; p=os.fork(); '
            f'pathlib.Path({str(stopped_pid)!r}).write_text(str(os.getpid())) if p==0 else None; '
            'signal.signal(signal.SIGTERM, signal.SIG_IGN) if p else None; '
            'time.sleep(30)'
        )
        second = client(socket_path, 'start', '--name', 'explicit-stop', '--',
                        sys.executable, '-c', stop_program)
        wait_for_file(stopped_pid, server)
        child_pid = int(stopped_pid.read_text())
        stopped = client(socket_path, 'stop', second['id'])
        assert stopped['state'] == 'exited'
        wait_gone(child_pid)

        shutdown_pid = root / 'orphan-on-shutdown.pid'
        shutdown_program = (
            'import os,pathlib,signal,time; p=os.fork(); '
            f'pathlib.Path({str(shutdown_pid)!r}).write_text(str(os.getpid())) if p==0 else None; '
            'signal.signal(signal.SIGTERM, signal.SIG_IGN) if p else None; '
            'time.sleep(30)'
        )
        client(socket_path, 'start', '--name', 'shutdown-cleanup', '--',
               sys.executable, '-c', shutdown_program)
        wait_for_file(shutdown_pid, server)
        child_pid = int(shutdown_pid.read_text())
        client(socket_path, 'shutdown')
        assert server.wait(timeout=5) == 0
        wait_gone(child_pid)
        assert not socket_path.exists()
        print('service: same-user socket, start/list/stop, leader-exit cleanup, '
              'descendant cleanup, shutdown cleanup and socket removal passed')
    finally:
        if server.poll() is None:
            server.terminate()
            try:
                server.wait(timeout=3)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()
