#!/usr/bin/env python3
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

SCRIPT = Path(__file__).resolve().parents[1] / 'scripts' / 'supervise.py'
if not SCRIPT.exists():  # portable standalone test directory
    SCRIPT = Path(__file__).with_name('supervise.py')


def run(*options, program):
    return subprocess.run([sys.executable, str(SCRIPT), *options, '--',
                           sys.executable, '-c', program], timeout=12,
                          capture_output=True, text=True)


assert run(program='raise SystemExit(7)').returncode == 7
assert run('--rss-mib', '1', program='import time; time.sleep(3)').returncode == 125
assert run('--cpu-seconds', '.1', program='while True: pass').returncode == 125
with tempfile.TemporaryDirectory() as directory:
    file = Path(directory) / 'orphan.pid'
    code = f"""
import os, pathlib, time
p = os.fork()
if p == 0:
    pathlib.Path({str(file)!r}).write_text(str(os.getpid()))
    time.sleep(20)
else:
    while not pathlib.Path({str(file)!r}).exists():
        time.sleep(.01)
    os._exit(0)
"""
    result = run('--wall-seconds', '3', program=code)
    assert result.returncode == 0, result.stderr
    pid = int(file.read_text())
    for _ in range(30):
        state = subprocess.run(['ps', '-o', 'stat=', '-p', str(pid)],
                               text=True, capture_output=True).stdout.strip()
        if not state or state.startswith('Z'):
            break
        time.sleep(.05)
    else:
        raise AssertionError('descendant survived normal leader exit')

with tempfile.TemporaryDirectory() as directory:
    file = Path(directory) / 'child.pid'
    code = ('import os,time,pathlib; p=os.fork(); '
            f'pathlib.Path({str(file)!r}).write_text(str(os.getpid())) if p==0 else None; '
            'time.sleep(20)')
    result = run('--wall-seconds', '.7', program=code)
    assert result.returncode == 124, result.stderr
    pid = int(file.read_text())
    for _ in range(30):
        state = subprocess.run(['ps', '-o', 'stat=', '-p', str(pid)],
                               text=True, capture_output=True).stdout.strip()
        if not state or state.startswith('Z'):
            break
        time.sleep(.05)
    else:
        raise AssertionError('descendant still running')
print('supervisor: exit, RSS, CPU and process-group timeout passed')
