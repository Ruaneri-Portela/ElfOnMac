#!/usr/bin/env python3
"""Nested chroot smoke test.

Runs a BusyBox guest inside an emulated ``--root`` and calls ``chroot(2)``
again from inside it, including:

- a plain nested chroot (two and three levels);
- a bind mount inside the new root (it must be rebased on it);
- ``chroot`` into the bind mount itself;
- ``/dev/eom`` exec after the nested chroot;
- isolation of files that stayed outside the new root;
- the real-exec path (``EOM_NO_INPROC_EXEC=1``) keeping the rebased binds.
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--launcher', required=True, type=Path)
    parser.add_argument('--guest', required=True, type=Path,
                        help='statically linked BusyBox ELF for the host ISA')
    parser.add_argument('--machine', type=int, choices=(62, 183),
                        help='expected ELF e_machine (62=x86-64, 183=AArch64)')
    parser.add_argument('--timeout', type=float, default=30)
    args = parser.parse_args()
    if not args.launcher.is_file():
        parser.error('launcher must be a file')
    if not args.guest.is_file():
        print(f'SKIP: missing static BusyBox fixture: {args.guest}')
        return 77
    with args.guest.open('rb') as f:
        header = f.read(64)
    if (len(header) != 64 or header[:6] != b'\x7fELF\x02\x01' or
            (args.machine is not None and struct.unpack_from('<H', header, 18)[0] != args.machine)):
        parser.error(f'not a matching little-endian ELF64 guest: {args.guest}')
    phoff = struct.unpack_from('<Q', header, 32)[0]
    phentsize, phnum = struct.unpack_from('<HH', header, 54)
    if phentsize < 56 or not phnum or phoff + phentsize * phnum > args.guest.stat().st_size:
        parser.error('BusyBox has an invalid program header table')
    with args.guest.open('rb') as f:
        for i in range(phnum):
            f.seek(phoff + i * phentsize)
            if struct.unpack('<I', f.read(4))[0] == 3:  # PT_INTERP
                parser.error('nested chroot requires a statically linked BusyBox')

    launcher = str(args.launcher.resolve())
    guest = args.guest.resolve()
    base = Path(tempfile.mkdtemp(prefix='eom-chroot-nested.'))
    root = base / 'root'
    bind = base / 'bind'
    try:
        for d in (root / 'sub' / 'sub2', root / 'tmp', bind / 'deep'):
            d.mkdir(parents=True)
        for p in (root / 'busybox', root / 'sub' / 'busybox',
                  root / 'sub' / 'sub2' / 'busybox',
                  bind / 'busybox', bind / 'deep' / 'busybox'):
            shutil.copyfile(guest, p)
            p.chmod(0o755)
        guest_script = root / 'script'
        guest_script.write_text(
            '#!/busybox sh\nprintf "script-argv:%s\\n" "$1"\n',
            encoding='utf-8')
        guest_script.chmod(0o755)
        (root / 'outer-marker').write_text('outer\n')
        (bind / 'marker').write_text('from-bind\n')

        def run(script, extra=(), env=None, expect=0):
            cmd = [launcher, '--root', str(root)]
            cmd += list(extra)
            cmd += ['/busybox', 'sh', '-c', script]
            proc = subprocess.run(cmd, capture_output=True, text=True,
                                  timeout=args.timeout,
                                  env={**os.environ, **(env or {})})
            if proc.returncode != expect:
                raise SystemExit(
                    f'{script!r} exited {proc.returncode} (want {expect})\n'
                    f'stdout={proc.stdout!r}\nstderr={proc.stderr!r}')
            return proc.stdout.strip()

        out = run('/busybox chroot /sub /busybox echo nested-ok')
        assert out == 'nested-ok', out

        out = run('/script preserved-argument')
        assert out == 'script-argv:preserved-argument', out

        out = run('/busybox chroot /sub /busybox chroot /sub2 /busybox echo third-level')
        assert out == 'third-level', out

        bind_extra = ['--bind', f'{bind}:/sub/data']
        out = run('/busybox chroot /sub /busybox cat /data/marker', bind_extra)
        assert out == 'from-bind', out

        out = run('/busybox chroot /sub/data /busybox echo inside-bind-root',
                  bind_extra)
        assert out == 'inside-bind-root', out

        out = run('/busybox chroot /sub/data /busybox chroot /deep '
                  '/busybox echo deep-ok', bind_extra)
        assert out == 'deep-ok', out

        out = run('/busybox chroot /sub /dev/eom /busybox echo via-eom')
        assert out == 'via-eom', out

        # /dev/eom dispatches only guest ELF programs: a Mach-O target (the
        # host shell, used as a canary) must never be executed, directly or
        # through /dev/eom, and /dev/eom itself is not a re-exec target.
        macho = root / 'macho'
        shutil.copyfile('/bin/sh', macho)
        macho.chmod(0o755)
        for script in ('/macho -c "echo MACHO-RAN"',
                       '/dev/eom /macho -c "echo MACHO-RAN"',
                       '/dev/eom /dev/eom /busybox echo MACHO-RAN'):
            out = run(script + '; echo rc=$?')
            assert 'MACHO-RAN' not in out, (script, out)
            assert out.strip() == 'rc=127', (script, out)

        out = run('/busybox chroot /sub /busybox readlink /proc/self/root')
        assert out == '/', out

        # The outer marker is outside the new root: the inner namespace must
        # not resolve it.
        run('/busybox chroot /sub /busybox cat /outer-marker',
            expect=1)

        # A real re-exec keeps the rebased bind namespace.
        out = run('/busybox chroot /sub /busybox cat /data/marker',
                  bind_extra, env={'EOM_NO_INPROC_EXEC': '1'})
        assert out == 'from-bind', out
    finally:
        shutil.rmtree(base, ignore_errors=True)
    print('nested chroot: all scenarios passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
