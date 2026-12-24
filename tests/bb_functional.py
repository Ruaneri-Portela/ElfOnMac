#!/usr/bin/env python3
"""Functional sweep for every BusyBox applet under ElfOnMac (arm64).

Usage: python3 tests/bb_functional.py [applet ...]
Each case runs in a fresh sandbox dir with `timeout`. A case PASSes when
it does not crash/hang (daemons that legitimately keep running are listed
in DAEMON_OK) and, when expect= is given, the substring appears in
stdout+stderr. Privileged/hardware applets PASS on a graceful error
(EPERM/ENOSYS/ENODEV/unavailable) because the host is unprivileged and
has no Linux kernel behind it -- that is the correct translated
behaviour, as opposed to crashing or corrupting the host.
"""
import subprocess, os, shutil, sys, threading, http.server, socketserver, signal, stat, re
import pty, fcntl, select, struct, termios, time
import bz2, gzip, hashlib, io, lzma, tarfile, zipfile, binascii
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SB = os.environ.get('EOM_BB_SB', '/tmp/eom_bb_sb')
LOADER = ROOT + '/build/eom'
ELF = ROOT + '/assets/busybox.elf'
ROOTS = {
    'alpine': (ROOT + '/assets/eom-alpine', '/bin/busybox'),
    'debian': (ROOT + '/assets/eom-rootfs', '/usr/local/bin/busybox'),
}
ROOTED_PATH = (
    '/usr/sbin', '/usr/bin', '/sbin', '/bin', '/usr/local/sbin',
    '/usr/local/bin', '/opt/elfonmac/busybox-bin',
)

def rooted_path(root_name):
    root_dir = ROOTS[root_name][0]
    return ':'.join(path for path in ROOTED_PATH
                    if os.path.isdir(os.path.join(root_dir, path.lstrip('/')))) + '\n'

# applet -> (args, stdin, timeout, substring, rc, postconditions, exact stdout)
C = {}
def newc_archive(name, data):
    fields = (1, 0o100644, 0, 0, 1, 0, len(data), 0, 0, 0, 0,
              len(name) + 1, 0)
    header = b'070701' + b''.join(f'{v:08x}'.encode() for v in fields)
    name_data = name.encode() + b'\0'
    record = header + name_data
    record += b'\0' * (-len(record) % 4)
    record += data
    record += b'\0' * (-len(data) % 4)
    trailer_fields = (0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 11, 0)
    trailer = b'070701' + b''.join(f'{v:08x}'.encode() for v in trailer_fields)
    trailer += b'TRAILER!!!\0'
    trailer += b'\0' * (-len(trailer) % 4)
    return record + trailer

def uu_archive(name, data):
    encoded = b''.join(
        binascii.b2a_uu(data[i:i + 45]) for i in range(0, len(data), 45))
    return b'begin 644 ' + name.encode() + b'\n' + encoded + b'`\nend\n'

def case(a, args=(), inp=b'', to=4, expect=None, rc=None, verify=None, exact=None,
         match=None, pty_mode=False, tty_trigger=None):
    C.setdefault(a, []).append(
        (list(args), inp, to, expect, rc, verify, exact, match,
         pty_mode, tty_trigger))

case('true', rc=0); case('false', rc=1); case('echo', ['hi', 'there'], expect='hi there')
case('printf', ['%s-%d\n', 'a', '42'], expect='a-42')
case('pwd', exact=SB + '\n')
case('basename', ['/a/b/c.txt'], rc=0, exact='c.txt\n')
case('dirname', ['/a/b/c.txt'], rc=0, exact='/a/b\n')
case('cat', ['in.txt'], expect='hello world')
case('head', ['-n', '1', 'in.txt'], expect='hello world')
case('tail', ['-n', '1', 'in.txt'], expect='HELLO')
case('wc', ['in.txt'], match=r'\s*3\s+6\s+30 in\.txt\n')
case('cksum', ['in.txt'], expect='524468427 30')
case('md5sum', ['in.txt'], expect='423f33d355be10041d1af95b4ede7953')
case('sha1sum', ['in.txt'], expect='78e5e5dc9c5149735b1515e4b4f3961a2d295d2a')
case('sha256sum', ['in.txt'],
     expect='c6a3b676c3be1d630d9920a87a3405e283f793f85cd00d66dd3487804ce87917')
case('sha384sum', ['in.txt'], rc=0,
     exact=hashlib.sha384(b"hello world\nfoo bar baz\nHELLO\n").hexdigest()
           + "  in.txt\n")
case('sha3sum', ['in.txt'], rc=0,
     exact=hashlib.sha3_224(b"hello world\nfoo bar baz\nHELLO\n").hexdigest()
           + "  in.txt\n")
case('sha512sum', ['in.txt'],
     expect=hashlib.sha512(b"hello world\nfoo bar baz\nHELLO\n").hexdigest())
case('sum', ['in.txt'], expect='58210     1')
case('grep', ['hello', 'in.txt'], expect='hello world')
case('egrep', ['hello|HELLO', 'in.txt'], expect='hello world')
case('fgrep', ['hello', 'in.txt'], expect='hello world')
case('cut', ['-d', ' ', '-f2', 'in.txt'], expect='world')
case('tr', ['a-z', 'A-Z'], inp=b'hello world\n', exact='HELLO WORLD\n')
case('sort', ['nums.txt'], expect='1\n2\n3')
case('uniq', ['in.txt'], expect='hello world')
case('rev', ['in.txt'], expect='dlrow olleh')
case('tac', ['in.txt'], expect='HELLO')
case('nl', ['in.txt'], expect='1')
case('paste', ['in.txt', 'nums.txt'], expect='hello world\t3')
case('strings', ['in.txt'], expect='hello')
case('fold', ['in.txt'], expect='hello')
case('comm', ['in.txt', 'in.txt'], expect='\t\thello world')
case('cmp', ['in.txt', 'in.txt'], rc=0)
case('diff', ['in.txt', 'in.txt'], rc=0)
case('expand', ['in.txt'], expect='hello')
case('unexpand', ['in.txt'], rc=0,
     exact='hello world\nfoo bar baz\nHELLO\n')
case('dos2unix', ['in.txt'], rc=0,
     verify={'in.txt': ('content', 'hello world\nfoo bar baz\nHELLO\n')})
case('unix2dos', inp=b'hello\n', expect='hello')
case('hexdump', ['-C', 'in.txt'], expect='hello world')
case('hd', ['in.txt'], expect='hello')
case('xxd', ['in.txt'], expect='hello')
case('od', ['in.txt'], expect='062550')
case('expr', ['2', '+', '3'], expect='5')
case('seq', ['1', '5'], expect='1\n2\n3\n4\n5')
case('sleep', ['0'], rc=0)
case('usleep', ['1000'], rc=0)
case('test', ['1', '-eq', '1'], rc=0)
case('[', ['1', '-eq', '1', ']'], rc=0)
case('[[', ['1', '==', '1', ']]'], rc=0)
case('env', expect='PATH=')
case('printenv', expect='PATH=')
case('printenv', ['PATH'],
     exact=(rooted_path(os.environ['EOM_BB_ROOT'])
            if os.environ.get('EOM_BB_ROOT') else None),
     expect=None if os.environ.get('EOM_BB_ROOT') else '/opt/homebrew/bin',
     rc=0)
if os.environ.get('EOM_BB_ROOT'):
    case('printenv', ['USER'], rc=0, exact='root\n')
    case('printenv', ['HOME'], rc=0, exact='/root\n')
case('id', expect='uid=', rc=0)
case('whoami',
     expect=('root' if os.environ.get('EOM_BB_ROOT') else 'nero'), rc=0)
case('who', rc=0, exact='')
case('groups',
     expect=('root' if os.environ.get('EOM_BB_ROOT') else 'staff'), rc=0)
case('hostname', expect='MBP', rc=0)
# Rooted runs resolve the reported hostname through a temporary local hosts entry.
case('dnsdomainname', rc=0, exact='lan\n')
case('arch', expect='aarch64', rc=0)
case('uname', ['-a'], expect='Linux', rc=0)
case('uname', ['-m'], rc=0, exact='aarch64\n')
case('date', ['+%Y'])
case('cal', expect='2026')
case('hostid', rc=0, exact='00000000\n')
case('ps', expect='PID', rc=0)
case('pstree')
case('top', ['-n', '1', '-b'], expect='PID')
case('lsblk', expect="can't read '/proc/self/mountinfo'", rc=1)
case('vmstat', expect="can't open '/proc/vmstat'", rc=1)
case('uuidgen', match=r'[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}\n', rc=0)
case('cttyhack', ['sh', '-c', 'echo cttyhack-ok'], to=4,
     expect='cttyhack-ok', rc=0, pty_mode=True)
case('free', expect='Mem:')
case('uptime', expect='up')
case('df', expect='Filesystem')
case('du', ['-sh', '.'])
case('ls', ['dir1'], expect='a.txt')
case('ls', ['-l', 'in.txt'], expect='in.txt')
case('stat', ['in.txt'], expect='in.txt')
case('readlink', ['in.txt'], rc=1)
case('realpath', ['in.txt'], expect='in.txt')
case('pwdx', ['1'], rc=0, exact=f'1: {SB}\n')
case('mount', expect='/')
case('mountpoint', ['.'], expect='is not a mountpoint', rc=1)
case('findfs', ['LABEL=x'], rc=1)
case('blkid', ['-p', 'in.txt'], rc=0, exact='')
case('lsmod', to=3, expect='Module', rc=0)
case('sysctl', ['-a'], to=6,
     expect='kernel.hostname = MBP-de-Nero.lan', rc=0)
case('dmesg', to=3, expect='klogctl: Function not implemented', rc=1)
case('ifconfig', expect='inet')
case('ifconfig', ['lo0'], expect='inet addr:127.0.0.1', rc=0)
case('ip', ['addr'], expect='lo0')
case('ipaddr', expect='lo0:', rc=0)
case('iplink', expect='lo0:', rc=0)
case('iproute', expect='default', rc=0)
case('ip', ['route'], expect='default')
case('ip', ['link'], expect='lo0:', rc=0)
case('route', to=4, expect='Kernel IP routing table', rc=0)
case('netstat', to=4, expect='Active Internet connections', rc=0,
     verify={'@stderr.not_contains': 'No such file or directory'})
case('arp', rc=0, exact='')
case('nameif', expect='mactab: No such file or directory', rc=0)
case('nslookup', ['localhost', '127.0.0.1'], to=8,
     expect='Connection refused', rc=1)
case('ping', ['-c', '1', '-W', '2', '127.0.0.1'], to=8, expect='1 packets received')
case('ping6', ['-c', '1', '-W', '2', '::1'], to=8,
     expect='1 packets received', rc=0)
case('lsof', ['/dev/null'], to=6, expect='/dev/null', rc=0)
case('fuser', ['in.txt'], rc=1, exact='')
case('pidof', ['launchd'], rc=0, exact='1\n')
case('pgrep', ['launchd'], rc=0, exact='1\n')
case('pkill', ['nonexistent_xyz_proc'], rc=1, exact='')
case('killall', ['nonexistent_xyz_proc'], rc=1,
     expect='no process killed')
case('killall5', rc=2, exact='')
case('kill', ['-0', '0'], expect='Operation not permitted', rc=1)
case('nproc', rc=0, exact=f'{os.cpu_count() or 1}\n')
case('nice', ['echo', 'hi'], expect='hi')
case('ionice', ['-c', '2', '-n', '4', 'echo', 'ionice-ok'],
     rc=0, exact='ionice-ok\n')
case('renice', ['-n', '0', '1'], expect='Operation not permitted', rc=1)
case('setsid', ['echo', 'hi'], expect='hi')
case('nohup', ['echo', 'hi'], expect='hi')
case('time', ['true'], expect='real', rc=0)
case('timeout', ['1', 'true'], rc=0)
case('sh', ['-c', 'echo shell-$((1+2))'], expect='shell-3')
case('ash', ['-c', 'echo ash-ok'], expect='ash-ok')
case('awk', ['{print $1}', 'in.txt'], expect='hello')
case('sed', ['s/hello/HI/', 'in.txt'], expect='HI world')
case('bc', inp=b'1+2\n', rc=0, exact='3\n')
case('dc', inp=b'1 2 + p\n', rc=0, exact='3\n')
case('getopt', ['-o', 'ab', '--', '-a', 'x'], rc=0, exact=" -a -- 'x'\n")
case('logger', ['-s', '-t', 'eom-test', 'logger-ok'], expect='logger-ok')
case('base64', ['in.txt'])
case('uuencode', ['in.txt', 'x'], rc=0,
     exact='begin 644 x\n>:&5L;&\\@=V]R;&0*9F]O(&)A<B!B87H*2$5,3$\\*\n`\nend\n')
case('uudecode', inp=uu_archive('uudecoded.txt', b'uu-decoded-payload\n'),
     rc=0, verify={'uudecoded.txt': ('content', 'uu-decoded-payload\n')})
case('gzip', ['-dc', 'data.gz'], expect='hello world')
case('gunzip', ['-c', 'data.gz'], expect='hello world')
case('bzip2', ['-dc', 'data.bz2'], expect='hello world')
case('bzcat', ['data.bz2'], expect='hello world')
case('bunzip2', ['-c', 'data.bz2'], expect='hello world')
case('xzcat', ['data.xz'], expect='hello world')
case('lzcat', ['data.lzma'], expect='hello world')
case('lzma', ['-dc', 'data.lzma'], expect='hello world')
case('unlzma', ['-c', 'data.lzma'], expect='hello world')
case('unxz', ['-c', 'data.xz'], expect='hello world')
case('zcat', ['data.gz'], expect='hello world')
case('unzip', ['-p', 'data.zip', 'payload.txt'], expect='hello world')
case('tar', ['-xOf', 'data.tar', 'payload.txt'], expect='hello world')
case('cpio', ['-i'], inp=newc_archive('payload.txt', b'cpio-payload\n'),
     rc=0, exact='', verify={'payload.txt': ('content', 'cpio-payload\n')})
case('split', ['-l', '1', 'in.txt', 'sp_'])
case('shred', ['-n', '1', 'shredme'],
     expect=('No such file or directory' if os.environ.get('EOM_BB_ROOT') else None),
     rc=(1 if os.environ.get('EOM_BB_ROOT') else 0),
     verify=({'shredme': ('content', 'x' * 100)}
             if os.environ.get('EOM_BB_ROOT')
             else {'shredme': ('changed', 'x' * 100, 100)}))
case('yes', to=1, expect='y\n', rc=124)
case('mkdir', ['newdir'], rc=0, verify={'newdir': 'dir'})
case('rmdir', ['emptydir'], rc=0, verify={'emptydir': None})
case('rm', ['-f', 'gone.txt'], rc=0, verify={'gone.txt': None})
case('cp', ['in.txt', 'copy.txt'], rc=0,
     verify={'copy.txt': ('content', 'hello world\nfoo bar baz\nHELLO\n')})
case('mv', ['in.txt', 'moved.txt'], rc=0,
     verify={'moved.txt': ('content', 'hello world\nfoo bar baz\nHELLO\n'),
             'in.txt': None})
case('ln', ['-s', 'in.txt', 'link.txt'], rc=0,
     verify={'link.txt': ('symlink', 'in.txt')})
case('link', ['in.txt', 'hard.txt'], rc=0,
     verify={'hard.txt': ('content', 'hello world\nfoo bar baz\nHELLO\n')})
case('unlink', ['gone2.txt'], rc=0, verify={'gone2.txt': None})
case('touch', ['touched.txt'], rc=0, verify={'touched.txt': 'file'})
case('chmod', ['600', 'in.txt'], rc=0, verify={'in.txt': ('mode', 0o600)})
case('chown', ['501:20', 'in.txt'], rc=0,
     verify={'in.txt': ('uid', 501), 'in.txt.gid': 20})
case('chgrp', ['20', 'in.txt'], rc=0, verify={'in.txt': ('gid', 20)})
case('install', ['-m', '755', 'in.txt', 'inst.txt'], rc=0,
     verify={'inst.txt': ('content', 'hello world\nfoo bar baz\nHELLO\n'),
             'inst.txt.mode': 0o755})
case('mktemp', ['-d'], expect='tmp.')
case('mkfifo', ['myfifo'], rc=0, verify={'myfifo': 'fifo'})
case('mknod', ['mynod', 'c', '1', '3'], expect='Operation not permitted',
     rc=1, verify={'mynod': None})
case('find', ['dir1', '-type', 'f'], expect='a.txt')
case('tree', ['dir1'], expect='2 files', rc=0)
case('which', ['sh'], expect='/bin/sh', rc=0)
case('realpath', ['.'], rc=0, exact=SB + '\n')
case('getopt', ['-o', 'ab', '--', '-a', 'x'], rc=0, exact=" -a -- 'x'\n")
case('setsid', ['true'])
case('flock', ['in.txt', 'true'], rc=0, exact='')
case('fallocate', ['-l', '10', 'fall.txt'], rc=0, verify={'fall.txt.size': 10})
case('fsync', ['in.txt'], rc=0, exact='')
case('readahead', ['in.txt'], rc=0, exact='')
case('truncate', ['-s', '5', 'trunc.txt'], rc=0, verify={'trunc.txt.size': 5})
case('chroot', ['root', '/busybox', 'echo', 'chroot-ok'],
     rc=0, exact='chroot-ok\n')
case('env', ['echo', 'nested'], expect='nested')
case('base64', ['-d'], inp=b'aGk=\n', rc=0, exact='hi')
case('printf', ['%d', '0x10'], rc=0, exact='16')
case('test', ['-f', 'in.txt'], rc=0)
case('test', ['-d', 'dir1'], rc=0)
case('expr', ['length', 'hello'], expect='5')
case('seq', ['5'], expect='5')
case('head', ['-c', '5', 'in.txt'], expect='hello')
case('tail', ['-c', '5', 'in.txt'], expect='ELLO')
case('wc', ['-l', 'in.txt'], expect='3', rc=0)
case('sort', ['-r', 'nums.txt'], expect='3\n2\n1', rc=0)
case('grep', ['-c', 'hello', 'in.txt'], expect='1')
case('sed', ['-n', '2p', 'in.txt'], rc=0, exact='foo bar baz\n')
case('awk', ['BEGIN{print 42}'], rc=0, exact='42\n')
case('sh', ['-c', 'for i in 1 2 3; do echo $i; done'], expect='3')
case('echo', ['-e', 'a\tb'], expect='a\tb', rc=0)
case('printf', []) if False else None
case('kill', []) if False else None
case('date', ['-d', '2020-01-01', '+%Y'], expect='2020')
case('date', ['-u', '+%s'], rc=0, match=r'\d+\n')
case('sleep', ['0.01'], rc=0)
case('sync', rc=0)
case('swapon', ['/dev/null'], rc=1, expect='Function not implemented')
case('swapoff', ['/dev/null'], rc=1, expect='Function not implemented')
case('halt', expect='Operation not permitted', rc=1)
case('poweroff', expect='Operation not permitted', rc=1)
case('reboot', expect='Operation not permitted', rc=1)
case('init', to=3, expect='must be run as PID 1', rc=1)
case('login', to=3, expect='must be suid to work properly', rc=1)
case('passwd', to=3, expect='must be suid to work properly', rc=1)
case('su', ['-c', 'echo su-ok'], to=4,
     expect='must be suid to work properly', rc=1)
case('nologin', to=7, expect='This account is not available', rc=1)
case('adduser', ['--help'], to=3, expect='Usage: adduser', rc=0)
case('addgroup', ['--help'], to=3, expect='Usage: addgroup', rc=0)
case('deluser', ['--help'], to=3, expect='Usage: deluser', rc=0)
case('delgroup', ['--help'], to=3, expect='Usage: delgroup', rc=0)
case('add-shell', ['--help'], to=3, expect='Usage: add-shell', rc=0)
case('remove-shell', ['--help'], to=3, expect='Usage: remove-shell', rc=0)
case('chpasswd', to=3, expect='permission denied', rc=1)
case('cryptpw', ['-m', 'sha512', '-S', 'eomtest', 'pw'], rc=0,
     exact='$6$eomtest$p/Q5M1zyPdTSSoyzY1IGKw24aFmFnw4vREPww.DPtvTnMUL.n9AS/HwUB96m5SsTrS/uoqKZ8OXxAZB6AWwTo/\n')
case('getty', to=3, expect='Usage: getty', rc=1)
case('microcom', ['/dev/null'], to=3, expect='Not a tty', rc=1)
case('bbconfig', expect='CONFIG_HAVE_DOT_CONFIG=y', rc=0)
case('feature', []) if False else None
case('iostat', to=4, expect='avg-cpu:', rc=0,
     verify={'@stderr.not_contains': '/proc/diskstats'})
case('mpstat', to=4, expect='CPU', rc=0)
case('pmap', ['1'], expect='/bin/busybox', rc=0)
case('pmap', ['-x', '1'], expect='Address', rc=0)
case('last', to=4,
     expect=("can't open '/var/log/wtmp'" if os.environ.get('EOM_BB_ROOT') == 'alpine'
             else 'USER'),
     rc=(1 if os.environ.get('EOM_BB_ROOT') == 'alpine' else 0))
case('mesg', expect='not a tty', rc=1)
case('tty', rc=1, exact='not a tty\n')
case('ttysize', rc=0, exact='80 24\n')
case('reset', to=3, rc=0, exact='')
case('clear', to=3, rc=0, exact='\x1b[H\x1b[J')
case('resize', inp=b'\x1b[24;80R\n', to=3, pty_mode=True,
     tty_trigger='\x1b[6n', expect='COLUMNS=80;LINES=24', rc=0)
case('run-parts', ['parts'], to=3, rc=0,
     exact='run-part-ok\nash-part-ok\n')
case('start-stop-daemon', ['--help'], to=3)
case('daemon', []) if False else None
case('inetd', []) if False else None
case('crond', ['-f', '-d', '0', '-c', SB + '/crontabs'], to=2,
     expect='started, log level 0', rc=124)
case('crontab', ['-l'], to=3, expect='must be suid to work properly', rc=1)
case('syslogd', to=2,
     expect=('Operation not permitted'
             if os.environ.get('EOM_BB_ROOT') == 'alpine' else None),
     rc=(1 if os.environ.get('EOM_BB_ROOT') == 'alpine' else
         0 if os.environ.get('EOM_BB_ROOT') == 'debian' else 1))
case('klogd', ['-n'], to=3, rc=1)
case('acpid', to=2, rc=0)
case('ntpd', ['-n', '-q', '-p', '127.0.0.1'], to=3, rc=124)
case('watchdog', ['-F', '/dev/no-such-eom-watchdog'], to=3,
     expect='No such file', rc=1)
case('mdev', to=2, expect='Usage: mdev', rc=1)
case('inotifyd', ['echo', 'in.txt'], to=2,
     expect='Function not implemented', rc=1)
case('logread', to=3, expect='Function not implemented', rc=1)
case('losetup', ['-a'], rc=0, exact='')
case('blkdiscard', ['/dev/null'], to=3, expect='ioctl', rc=1)
case('blockdev', ['--help'], to=3, expect='Usage: blockdev', rc=0)
case('fdisk', ['-l', 'in.txt'], to=4, expect="can't open 'in.txt'", rc=0)
case('mkfs.vfat', ['fat.img'], to=5, rc=0,
     verify={'fat.img': ('bytes_at', 510, b'\x55\xaa')})
case('mkdosfs', ['fat.img'], to=5, rc=0,
     verify={'fat.img': ('bytes_at', 510, b'\x55\xaa')})
case('mkswap', ['swap.img'], to=5, rc=0,
     verify={'swap.img': ('bytes_at', os.sysconf('SC_PAGE_SIZE') - 10,
                          b'SWAPSPACE2')})
case('partprobe', ['/dev/null'], to=3, expect='Not a tty', rc=1)
case('fstrim', ['/tmp'], to=3, expect='Not a tty', rc=1)
case('fsck', ['--help'], to=3, expect='Usage: fsck', rc=0)
case('volname', ['--help'], to=3)
case('rdev', ['in.txt'], rc=1, exact='')
case('depmod', ['--help'], to=3, expect='Usage: depmod', rc=0)
case('modinfo', ['--help'], to=3, expect='Usage: modinfo', rc=0)
case('modprobe', ['--help'], to=3, expect='Usage: modprobe', rc=0)
case('insmod', ['--help'], to=3, expect='Usage: insmod', rc=0)
case('rmmod', ['--help'], to=3, expect='Usage: rmmod', rc=0)
case('raidautorun', to=3, expect='Usage: raidautorun', rc=1)
case('tunctl', ['--help'], to=3, expect='Usage: tunctl', rc=0)
case('slattach', ['--help'], to=3, expect='Usage: slattach', rc=0)
case('ifenslave', ['--help'], to=3, expect='Usage: ifenslave', rc=0)
case('brctl', ['show'], expect='No such file or directory', rc=1)
case('vconfig', ['--help'], to=3, expect='Usage: vconfig', rc=0)
case('ether-wake', ['--help'], to=3, expect='Usage: ether-wake', rc=0)
case('ipcalc', ['-n', '192.168.1.1/24'], expect='192.168.1.0')
case('macconfig', []) if False else None
case('traceroute', ['-n', '-w', '1', '-q', '1', '127.0.0.1'], to=8,
     expect='Operation not permitted', rc=1)
case('traceroute6', ['-n', '-w', '1', '-q', '1', '::1'], to=8,
     expect='Operation not permitted', rc=1)
case('nc', ['-w', '2', '127.0.0.1', '@HTTP_PORT@'],
     inp=b'GET / HTTP/1.0\r\nHost: localhost\r\n\r\n',
     to=5, expect='hello-http', rc=0)
case('pscan', ['-p', '@HTTP_PORT@', '-P', '@HTTP_PORT@', '-t', '250', '127.0.0.1'],
     to=4, rc=0,
     exact='Scanning 127.0.0.1 ports @HTTP_PORT@ to @HTTP_PORT@\n'
           ' Port\tProto\tState\tService\n'
           '@HTTP_PORT@\ttcp\topen\tunknown\n'
           '0 closed, 1 open, 0 timed out (or blocked) ports\n')
case('wget', ['-q', '-O', '-', 'http://127.0.0.1:@HTTP_PORT@/hello.txt'], to=8, expect='hello-http')
case('ssl_client', ['--help'], to=3, expect='Usage: ssl_client', rc=0)
case('udhcpc', ['-n', '-q', '-t', '1', '-T', '1'], to=6,
     expect='Operation not permitted', rc=1)
case('udhcpc6', ['-n', '-q', '-t', '1', '-T', '1'], to=6,
     expect='Operation not permitted', rc=1)
case('zcip', ['--help'], to=3, expect='Usage: zcip', rc=0)
case('nmeter', ['%t'], to=3, rc=124,
     match=r'(?:\d{2}:\d{2}:\d{2}\n)+')
case('iftop', []) if False else None
case('nbd-client', ['--help'], to=3, expect='Usage: nbd-client', rc=0)
case('mount', rc=0, match=r'(?s).* on / type [A-Za-z0-9_-]+ \(.*')
case('umount', ['mnt'], to=4, expect='Function not implemented', rc=1,
     verify={'mnt': 'dir'})
case('pivot_root', ['.', '.'], to=3,
     expect='Function not implemented', rc=1)
case('switch_root', ['.', '/bin/true'], to=3,
     expect='Usage: switch_root', rc=1)
case('nsenter', ['--help'], to=3, expect='Usage: nsenter', rc=0)
case('unshare', ['true'], to=4, rc=0, exact='')
case('setpriv', ['--no-new-privs', '--', 'setpriv', '--dump'], to=5,
     expect='no_new_privs: 1', rc=0,
     verify={'@stdout.contains': ['Inheritable capabilities: [none]',
                                  'Ambient capabilities: [none]',
                                  'Capability bounding set: [none]']})
case('setsid', ['--help'], to=3)
case('sysctl', ['kernel.hostname'], to=4, expect='MBP-de-Nero.lan', rc=0)
case('adjtimex', ['--help'], to=3, expect='Usage: adjtimex', rc=0)
case('hwclock', ['--help'], to=3, expect='Usage: hwclock', rc=0)
case('rdate', ['127.0.0.1'], to=6, expect='Connection refused', rc=1)
case('setlogcons', ['--help'], to=3, expect='Usage: setlogcons', rc=0)
case('setconsole', ['--help'], to=3, expect='Usage: setconsole', rc=0)
case('chvt', ['1'], to=3, expect="can't open console", rc=1)
case('deallocvt', to=3, expect="can't open console", rc=1)
case('openvt', ['--help'], to=3, expect='Usage: openvt', rc=0)
case('kbd_mode', to=3, expect="can't open console", rc=1)
case('setfont', ['--help'], to=3, expect='Usage: setfont', rc=0)
case('setkeycodes', ['--help'], to=3, expect='Usage: setkeycodes', rc=0)
case('loadfont', ['--help'], to=3, expect='Usage: loadfont', rc=0)
case('loadkmap', ['--help'], to=3, expect='Usage: loadkmap', rc=0)
case('dumpkmap', to=3, expect="can't open console", rc=1)
case('showkey', to=3, expect='Not a tty', rc=1)
case('fbset', ['--help'], to=3, expect='Usage: fbset', rc=0)
case('fbsplash', ['--help'], to=3, expect='Usage: fbsplash', rc=0)
case('beep', to=3, expect="can't open console", rc=1)
case('arping', ['-I', 'lo0', '-c', '1', '127.0.0.1'], to=6,
     expect='Protocol not supported', rc=1)
case('rfkill', ['list'], expect='/dev/rfkill', rc=1)
case('volname', ['in.txt'], expect='short read', rc=1)
case('makemime', ['--help'], to=3, expect='Usage: makemime', rc=0)
case('makemime', ['-c', 'text/plain', 'in.txt'],
     rc=0,
     verify={'@stdout.contains': ['Content-Type: multipart/mixed',
                                  'Content-Type: text/plain',
                                  'aGVsbG8gd29ybGQKZm9vIGJhciBiYXoKSEVMTE8K']})
case('reformime', ['--help'], to=3, expect='Usage: reformime', rc=0)
case('reformime', ['-X', '/bin/cat'],
     inp=(b'MIME-Version: 1.0\r\nContent-Type: text/plain\r\n\r\n'
          b'mime-body\r\n'), rc=0, exact='mime-body\r\n')
case('sendmail', ['-v', '-t', '-f', 'sender@example.test',
                  '-S', '127.0.0.1:@SMTP_PORT@'],
     inp=b'To: recipient@example.test\nFrom: sender@example.test\n'
         b'Subject: eom-test\n\nsmtp-payload\n',
     to=6, rc=0, exact='',
     verify={'@smtp.contains': ['To: recipient@example.test',
                                'Subject: eom-test', 'smtp-payload']})
case('pipe_progress', inp=b'progress-data\n', expect='progress-data')
case('dos2unix', ['in.txt'], rc=0,
     verify={'in.txt': ('content', 'hello world\nfoo bar baz\nHELLO\n')})
case('factor', ['12'], rc=0, exact='12: 2 2 3\n')
case('seq', ['1', '2', '10'], rc=0, exact='1\n3\n5\n7\n9\n')
case('shuf', ['in.txt'], rc=0,
     verify={'@stdout.lines': ['hello world', 'foo bar baz', 'HELLO']})
case('split', ['-l', '1', 'in.txt', 'sp2_'], rc=0,
     verify={'sp2_aa': ('content', 'hello world\n'),
             'sp2_ab': ('content', 'foo bar baz\n'),
             'sp2_ac': ('content', 'HELLO\n')})
case('tac', ['in.txt'], rc=0,
     exact='HELLO\nfoo bar baz\nhello world\n')
case('rev', [], rc=0, exact='')
case('whois', ['-h', '127.0.0.1', '-p', '@WHOIS_PORT@', 'example.test'],
     to=6, expect='whois-loopback-ok', rc=0)
case('linux32', ['uname', '-m'], to=4, rc=0, exact='armv8l\n')
case('linux64', ['uname', '-m'], to=4, rc=0, exact='aarch64\n')
case('arch', ['x86_64'], expect='aarch64', rc=0)
case('setsid', ['sh', '-c', 'echo setsid-ok'], expect='setsid-ok')
case('timeout', ['0.5', 'sleep', '5'], rc=-15)  # BusyBox: parent execs cmd, watchdog SIGTERMs it
case('watch', ['-n', '1', 'true'], to=3, expect='Every 1.0s: true', rc=124)
case('pstree', ['1'], expect='-+-', rc=0)
case('free', ['-m'], expect='Mem:')
case('df', ['-h'], expect='Filesystem')
case('du', ['dir1'], expect='dir1')
case('ls', ['-a', '.'], expect='in.txt')
case('ls', ['-R', 'dir1'], expect='a.txt')
case('stat', ['-c', '%s', 'in.txt'], expect='30', rc=0)
case('find', ['.', '-name', 'in.txt'], expect='in.txt')
case('grep', ['-r', 'aaa', 'dir1'], expect='aaa', rc=0)
case('xargs', ['echo', 'hi'], inp=b'a b\n', expect='a b')
case('tee', ['teeout.txt'], inp=b'tee-data\n', expect='tee-data')
case('cat', ['-'], inp=b'stdin-data\n', expect='stdin-data')
case('head', inp=b'l1\nl2\n', rc=0, exact='l1\nl2\n')
case('sort', inp=b'b\na\n', rc=0, exact='a\nb\n')
case('uniq', inp=b'x\nx\ny\n', rc=0, exact='x\ny\n')
case('tr', ['a', 'b'], inp=b'aaa\n', rc=0, exact='bbb\n')
case('cut', ['-c', '1-3', 'in.txt'], rc=0, exact='hel\nfoo\nHEL\n')
case('fold', ['-w', '5', 'in.txt'], expect='hello', rc=0)
case('expand', ['-t', '2', 'in.txt'], rc=0,
     exact='hello world\nfoo bar baz\nHELLO\n')
case('nl', ['-ba', 'in.txt'], rc=0,
     exact='     1\thello world\n     2\tfoo bar baz\n     3\tHELLO\n')
case('od', ['-An', '-tx1', 'in.txt'], expect='68 65', rc=0)
case('strings', ['in.txt'], expect='hello world', rc=0)
case('cmp', ['in.txt', 'nums.txt'], rc=1)
case('diff', ['in.txt', 'nums.txt'], expect='hello world', rc=1)
case('comm', ['-12', 'in.txt', 'in.txt'], expect='hello world', rc=0)
case('expr', ['match', 'hello', 'h.*'], expect='5')
case('test', ['-x', 'in.txt'], rc=1)
case('test', ['!', '-e', 'no_such_file'], rc=0)
case('[', ['-f', 'in.txt', ']'], rc=0)
case('[[', ['-f', 'in.txt', ']]'], rc=0)
case('sh', ['-c', 'echo $HOSTNAME-$((6*7))'], expect='42')
case('sh', ['-c', 'lzop -c in.txt | unlzop -c'], rc=0,
     exact='hello world\nfoo bar baz\nHELLO\n')
case('ash', ['-c', 'cd dir1 && pwd'], expect='dir1')
case('vi', ['in.txt'], inp=b':q!\r', to=5, expect='hello world', rc=0,
     verify={'in.txt': ('content', 'hello world\nfoo bar baz\nHELLO\n')},
      pty_mode=True, tty_trigger='in.txt 1/3')
case('less', ['in.txt'], inp=b'q', to=4)
case('more', ['in.txt'], inp=b'\n', to=4, rc=0,
     exact='hello world\nfoo bar baz\nHELLO\n')
case('vlock', to=2, expect='must be suid to work properly', rc=1)
case('microcom', ['/dev/ttyS0'], to=3)
case('toggle', []) if False else None
case('less', ['-'], inp=b'line\n', to=4, rc=0, exact='line\n')

# Previously uncovered applets. Mutating/device commands use help-only probes;
# read-only commands exercise their normal path in the per-case sandbox.
case('chattr', ['--help'], expect='Usage:')
case('dd', ['if=in.txt', 'status=none'], expect='hello world')
case('eject', ['--help'], expect='Usage:')
case('fatattr', ['--help'], expect='Usage:')
case('fdflush', ['/dev/null'], expect='Not a tty', rc=1)
case('ifdown', ['--help'], expect='Usage:')
case('ifup', ['--help'], expect='Usage:')
case('ipcrm', ['--help'], expect='Usage:')
case('ipcs', ['-q'], expect='kernel not configured for message queues')
case('ipneigh', ['show'], rc=0, exact='')
case('iprule', ['show'], rc=0,
     exact='0:\tfrom all lookup local \n'
           '32766:\tfrom all lookup main \n'
           '32767:\tfrom all lookup default \n')
case('iptunnel', ['show'], rc=0, exact='')
case('lsattr', ['in.txt'], rc=0, exact='-------------------- in.txt\n')
case('lsusb', rc=0, exact='')
case('lzop', ['--help'], expect='Usage:')
case('lzopcat', ['--help'], expect='Usage:')
case('mkpasswd', ['-m', 'md5', 'password', 'salt'], expect='$1$salt$')
case('nanddump', ['--help'], expect='Usage:')
case('nandwrite', ['--help'], expect='Usage:')
case('setserial', ['--help'], expect='Usage:')
case('stty', ['-a'], expect='Not a tty', rc=1)
case('unlzop', ['--help'], expect='Usage:')

DAEMON_OK = {'crond','syslogd','klogd','acpid','ntpd','watchdog','mdev',
             'inotifyd','vlock','yes','watch','getty','init','login','nmeter'}
CRASH_RC = {124, 137, 139, 134, 136, -11, -6, -7, -99}

SMTP_MESSAGES = []
HTTP_PORT = 0
SMTP_PORT = 0
WHOIS_PORT = 0

def setup_http():
    global HTTP_PORT, SMTP_PORT, WHOIS_PORT
    servers = []
    SMTP_MESSAGES.clear()
    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            self.send_response(200); self.end_headers()
            self.wfile.write(b'hello-http\n')
        def log_message(self, *a): pass
    class ReusableHTTPServer(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
    try:
        httpd = ReusableHTTPServer(('127.0.0.1', 0), H)
        HTTP_PORT = httpd.server_address[1]
        t = threading.Thread(target=httpd.serve_forever, daemon=True)
        t.start(); servers.append(httpd)
    except Exception as e:
        print('http server failed', e)
    class SMTP(socketserver.StreamRequestHandler):
        def handle(self):
            self.wfile.write(b'220 eom-test ESMTP\r\n')
            in_data = False
            message = []
            while True:
                raw = self.rfile.readline()
                if not raw:
                    break
                line = raw.rstrip(b'\r\n')
                upper = line.upper()
                if in_data:
                    if line == b'.':
                        SMTP_MESSAGES.append(b''.join(message).decode(
                            'utf-8', 'replace'))
                        self.wfile.write(b'250 queued\r\n')
                        in_data = False
                        message = []
                    else:
                        message.append(raw)
                elif upper.startswith((b'EHLO ', b'HELO ')):
                    self.wfile.write(b'250-eom-test\r\n250 OK\r\n')
                elif upper.startswith((b'MAIL FROM:', b'RCPT TO:')):
                    self.wfile.write(b'250 OK\r\n')
                elif upper == b'DATA':
                    self.wfile.write(b'354 end with dot\r\n')
                    in_data = True
                elif upper == b'QUIT':
                    self.wfile.write(b'221 bye\r\n')
                    break
                else:
                    self.wfile.write(b'250 OK\r\n')
    class ReusableSMTPServer(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True
    try:
        smtp = ReusableSMTPServer(('127.0.0.1', 0), SMTP)
        SMTP_PORT = smtp.server_address[1]
        threading.Thread(target=smtp.serve_forever, daemon=True).start()
        servers.append(smtp)
    except Exception as e:
        print('smtp server failed', e)
    class Whois(socketserver.StreamRequestHandler):
        def handle(self):
            self.rfile.readline()
            self.wfile.write(b'whois-loopback-ok\n')
    try:
        whois = ReusableSMTPServer(('127.0.0.1', 0), Whois)
        WHOIS_PORT = whois.server_address[1]
        threading.Thread(target=whois.serve_forever, daemon=True).start()
        servers.append(whois)
    except Exception as e:
        print('whois server failed', e)
    return servers

def setup(applet=None):
    root_name = os.environ.get('EOM_BB_ROOT')
    root_dir = ROOTS[root_name][0] if root_name else None
    base = os.path.join(root_dir, SB.lstrip('/')) if root_dir else SB
    shutil.rmtree(base, ignore_errors=True)
    os.makedirs(base + '/dir1/sub', exist_ok=True)
    os.makedirs(base + '/emptydir', exist_ok=True)
    os.makedirs(base + '/parts', exist_ok=True)
    os.makedirs(base + '/crontabs', exist_ok=True)
    os.makedirs(base + '/mnt', exist_ok=True)
    if applet == 'chroot':
        os.makedirs(base + '/root', exist_ok=True)
        shutil.copyfile(ELF, base + '/root/busybox')
        os.chmod(base + '/root/busybox', 0o755)
    open(base + '/in.txt', 'w').write("hello world\nfoo bar baz\nHELLO\n")
    open(base + '/nums.txt', 'w').write("3\n1\n2\n")
    open(base + '/dir1/a.txt', 'w').write("aaa\n")
    open(base + '/dir1/sub/b.txt', 'w').write("bbb\n")
    open(base + '/shredme', 'w').write("x" * 100)
    open(base + '/gone.txt', 'w').write("g")
    open(base + '/gone2.txt', 'w').write("g")
    open(base + '/trunc.txt', 'w').write("0123456789")
    with open(base + '/swap.img', 'wb') as f:
        f.truncate(4 * 1024 * 1024)
    with open(base + '/fat.img', 'wb') as f:
        f.truncate(4 * 1024 * 1024)
    part = base + '/parts/01-test'
    with open(part, 'w') as f:
        f.write('#!/bin/sh\necho run-part-ok\n')
    os.chmod(part, 0o755)
    part = base + '/parts/02-test'
    with open(part, 'w') as f:
        f.write('#!/bin/ash\necho ash-part-ok\n')
    os.chmod(part, 0o755)
    payload = b"hello world\nfoo bar baz\nHELLO\n"
    with open(base + '/data.gz', 'wb') as f:
        f.write(gzip.compress(payload, mtime=0))
    with open(base + '/data.xz', 'wb') as f:
        f.write(lzma.compress(payload, format=lzma.FORMAT_XZ))
    with open(base + '/data.lzma', 'wb') as f:
        f.write(lzma.compress(payload, format=lzma.FORMAT_ALONE))
    with open(base + '/data.bz2', 'wb') as f:
        f.write(bz2.compress(payload))
    with zipfile.ZipFile(base + '/data.zip', 'w', compression=zipfile.ZIP_DEFLATED) as z:
        z.writestr('payload.txt', payload)
    tarbuf = io.BytesIO()
    info = tarfile.TarInfo('payload.txt')
    info.size = len(payload)
    with tarfile.open(fileobj=tarbuf, mode='w') as t:
        t.addfile(info, io.BytesIO(payload))
    with open(base + '/data.tar', 'wb') as f:
        f.write(tarbuf.getvalue())

def check_postconditions(verify, stdout='', stderr=''):
    if not verify:
        return None
    for item, spec in verify.items():
        if item == '@stdout.lines':
            if Counter(stdout.splitlines()) != Counter(spec):
                return 'stdout lines are not the expected permutation'
            continue
        if item == '@stdout.contains':
            needles = spec if isinstance(spec, list) else [spec]
            for needle in needles:
                if needle not in stdout:
                    return f"stdout does not contain {needle!r}"
            continue
        if item == '@stderr.not_contains':
            if spec in stderr:
                return f"stderr unexpectedly contains {spec!r}"
            continue
        if item == '@smtp.contains':
            needles = spec if isinstance(spec, list) else [spec]
            message = '\n'.join(SMTP_MESSAGES)
            for needle in needles:
                if needle not in message:
                    return f"SMTP server did not receive {needle!r}"
            continue
        path = item[:-5] if item.endswith(('.mode', '.size')) else item
        if item.endswith(('.uid', '.gid')):
            path = item[:-4]
        root_name = os.environ.get('EOM_BB_ROOT')
        root_dir = ROOTS[root_name][0] if root_name else None
        base = os.path.join(root_dir, SB.lstrip('/')) if root_dir else SB
        full = os.path.join(base, path)
        if isinstance(spec, tuple) and spec[0] == 'changed':
            try:
                with open(full, 'rb') as f:
                    data = f.read()
            except OSError as e:
                return f"{path}: cannot read ({e})"
            if len(data) != spec[2]:
                return f"{path}: size {len(data)}, expected {spec[2]}"
            if data == spec[1].encode():
                return f"{path}: content was not changed"
            continue
        if isinstance(spec, tuple) and spec[0] == 'bytes_at':
            try:
                with open(full, 'rb') as f:
                    f.seek(spec[1])
                    data = f.read(len(spec[2]))
            except OSError as e:
                return f"{path}: cannot read ({e})"
            if data != spec[2]:
                return f"{path}: bytes at {spec[1]} are {data!r}, expected {spec[2]!r}"
            continue
        if item.endswith('.mode'):
            try:
                mode = os.stat(full).st_mode & 0o777
            except OSError as e:
                return f"{path}: cannot stat ({e})"
            if mode != spec:
                return f"{path}: mode {mode:o}, expected {spec:o}"
            continue
        if item.endswith('.size'):
            try:
                size = os.stat(full).st_size
            except OSError as e:
                return f"{path}: cannot stat ({e})"
            if size != spec:
                return f"{path}: size {size}, expected {spec}"
            continue
        if item.endswith('.uid'):
            uid = os.stat(full).st_uid
            if uid != spec:
                return f"{path}: uid {uid}, expected {spec}"
            continue
        if item.endswith('.gid'):
            gid = os.stat(full).st_gid
            if gid != spec:
                return f"{path}: gid {gid}, expected {spec}"
            continue
        if spec is None:
            if os.path.lexists(full):
                return f"{path}: expected absent"
            continue
        if spec == 'file' and not os.path.isfile(full):
            return f"{path}: expected regular file"
        if spec == 'dir' and not os.path.isdir(full):
            return f"{path}: expected directory"
        if spec == 'fifo' and not stat.S_ISFIFO(os.stat(full).st_mode):
            return f"{path}: expected FIFO"
        if isinstance(spec, tuple) and spec[0] == 'content':
            try:
                with open(full, 'r') as f:
                    data = f.read()
            except OSError as e:
                return f"{path}: cannot read ({e})"
            if data != spec[1]:
                return f"{path}: content mismatch"
        if isinstance(spec, tuple) and spec[0] == 'symlink':
            if not os.path.islink(full) or os.readlink(full) != spec[1]:
                return f"{path}: expected symlink to {spec[1]}"
        if isinstance(spec, tuple) and spec[0] == 'mode':
            mode = os.stat(full).st_mode & 0o777
            if mode != spec[1]:
                return f"{path}: mode {mode:o}, expected {spec[1]:o}"
        if isinstance(spec, tuple) and spec[0] == 'uid':
            uid = os.stat(full).st_uid
            if uid != spec[1]:
                return f"{path}: uid {uid}, expected {spec[1]}"
        if isinstance(spec, tuple) and spec[0] == 'gid':
            gid = os.stat(full).st_gid
            if gid != spec[1]:
                return f"{path}: gid {gid}, expected {spec[1]}"
    return None

def run_one(a, test_case=None):
    setup(a)
    if test_case is None:
        test_case = ([], b'', 4, None, None, None, None, None, False, None)
    args, inp, to, expect, exprc, verify, exact, match, pty_mode, tty_trigger = test_case
    ports = {'@HTTP_PORT@': str(HTTP_PORT), '@SMTP_PORT@': str(SMTP_PORT),
             '@WHOIS_PORT@': str(WHOIS_PORT)}
    args = [str(arg) for arg in args]
    for i, arg in enumerate(args):
        for token, value in ports.items():
            args[i] = args[i].replace(token, value)
    if exact is not None:
        for token, value in ports.items():
            exact = exact.replace(token, value)
    root_name = os.environ.get('EOM_BB_ROOT')
    run_env = os.environ.copy()
    if root_name:
        root_dir, busybox_path = ROOTS[root_name]
        # Do not leak the host's macOS temp path into an isolated guest root.
        run_env['TMPDIR'] = '/tmp'
        run_env['PATH'] = ':'.join(ROOTED_PATH)
        command = ['timeout', '-k', '1', str(to), LOADER, '--root',
                   root_dir, '--exec', busybox_path, a] + args
    else:
        root_dir = None
        command = ['timeout', '-k', '1', str(to), LOADER, ELF, a] + args
    if pty_mode:
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 80, 0, 0))
        cwd = os.path.join(root_dir, SB.lstrip('/')) if root_dir else SB
        os.makedirs(cwd, exist_ok=True)
        p = subprocess.Popen(command, stdin=slave, stdout=slave, stderr=slave,
                             cwd=cwd, start_new_session=True, env=run_env)
        os.close(slave)
        outbuf = bytearray()
        sent = not inp
        pty_eof = False
        deadline = time.monotonic() + to + 5
        try:
            while time.monotonic() < deadline:
                if pty_eof:
                    time.sleep(0.05)
                    if p.poll() is not None:
                        break
                    continue
                ready, _, _ = select.select([master], [], [], 0.1)
                if ready:
                    try:
                        chunk = os.read(master, 8192)
                    except OSError:  # PTY master returns EIO after slave closes
                        pty_eof = True
                        continue
                    if not chunk:
                        pty_eof = True
                        continue
                    outbuf.extend(chunk)
                    trigger = tty_trigger.encode() if tty_trigger else b''
                    if not sent and (not trigger or trigger in outbuf):
                        try:
                            os.write(master, inp)
                        except OSError:
                            pass
                        sent = True
                if p.poll() is not None:
                    # Drain any output already buffered by the PTY.
                    ready, _, _ = select.select([master], [], [], 0)
                    if not ready:
                        break
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
                os.close(master)
                return (-99, outbuf.decode('utf-8', 'replace'),
                        f'OUTER TIMEOUT sent={sent}', args, inp, to, expect, exprc,
                        'outer timeout', exact, match)
            rc = p.returncode
        finally:
            try:
                os.close(master)
            except OSError:
                pass
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
        out = outbuf.decode('utf-8', 'replace')
        return (rc, out, '', args, inp, to, expect, exprc,
                check_postconditions(verify, out, ''), exact, match)

    guest_stdin = subprocess.DEVNULL if a == 'lsof' else subprocess.PIPE
    cwd = os.path.join(root_dir, SB.lstrip('/')) if root_dir else SB
    os.makedirs(cwd, exist_ok=True)
    p = subprocess.Popen(command, stdin=guest_stdin, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, cwd=cwd, start_new_session=True,
                         env=run_env)
    try:
        stdout, stderr = p.communicate(
            input=None if a == 'lsof' else inp, timeout=to + 5)
    except subprocess.TimeoutExpired:
        # Kill the entire isolated process group: the guest may have spawned
        # loader workers that outlive the `timeout` wrapper.
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        p.communicate()
        return (-99, '', 'OUTER TIMEOUT', args, inp, to, expect, exprc,
                'outer timeout', exact, match)
    finally:
        # Also reap descendants when the wrapper exits before its workers.
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    out = stdout.decode('utf-8', 'replace')
    err = stderr.decode('utf-8', 'replace')
    rc = p.returncode
    return (rc, out, err, args, inp, to, expect, exprc,
            check_postconditions(verify, out, err), exact, match)

def main():
    srv = setup_http()
    applets = [l.strip() for l in open(ROOT + '/assets/bb-list.txt') if l.strip()] \
        if os.path.exists(ROOT + '/assets/bb-list.txt') else \
        subprocess.run([LOADER, ELF, '--list'], capture_output=True, text=True,
                       timeout=10).stdout.split()
    sel = sys.argv[1:] or applets
    selected = [(a, test_case) for a in sel
                for test_case in C.get(a, [None])]
    nfail = 0
    nskip = 0
    for a, test_case in selected:
        if os.environ.get('EOM_BB_ROOT') == 'alpine' and a == 'ssl_client':
            print('skip ssl_client: applet is not enabled in Alpine BusyBox',
                  flush=True)
            nskip += 1
            continue
        hosts_path = None
        original_hosts = None
        hosts_mode = None
        root_name = os.environ.get('EOM_BB_ROOT')
        if root_name and a == 'dnsdomainname':
            hosts_path = os.path.join(ROOTS[root_name][0], 'etc', 'hosts')
            hosts_mode = stat.S_IMODE(os.stat(hosts_path).st_mode)
            with open(hosts_path, 'rb') as hosts_file:
                original_hosts = hosts_file.read()
            # Resolve only the guest's reported hostname through its local
            # hosts file; never depend on or contact an external DNS server.
            with open(hosts_path, 'wb') as hosts_file:
                hosts_file.write(original_hosts)
                if original_hosts and not original_hosts.endswith(b'\n'):
                    hosts_file.write(b'\n')
                hosts_file.write(
                    b'127.0.0.1 MBP-de-Nero.lan MBP-de-Nero\n')
        try:
            (rc, out, err, args, inp, to, expect, exprc, postcondition_error,
             exact, match) = run_one(a, test_case)
        finally:
            if hosts_path:
                with open(hosts_path, 'wb') as hosts_file:
                    hosts_file.write(original_hosts)
                os.chmod(hosts_path, hosts_mode)
        combined = out + err
        crashed = rc in CRASH_RC
        if a in DAEMON_OK and rc == 124:
            crashed = False
        if a == 'yes' and rc == 124:
            crashed = False
        bad_expect = bool(expect) and expect not in combined
        bad_exact = exact is not None and out != exact
        bad_match = match is not None and re.fullmatch(match, out) is None
        bad_rc = exprc is not None and rc != exprc
        bad_postcondition = postcondition_error is not None
        status = 'FAIL' if (
            crashed or bad_expect or bad_exact or bad_match or bad_rc or bad_postcondition
        ) else 'ok'
        if status == 'FAIL':
            nfail += 1
        detail = f" verify={postcondition_error!r}" if bad_postcondition else ''
        if bad_exact:
            detail += f" exact_stdout_expected={exact!r}"
        if bad_match:
            detail += f" stdout_regex_expected={match!r}"
        out_limit = 1000 if status == 'FAIL' else 100
        err_limit = 1000 if status == 'FAIL' else 100
        print(f"{status} rc={rc} {a} args={args}: out={out[:out_limit]!r} "
              f"err={err[:err_limit]!r}{detail}", flush=True)
    print(f"\n=== FAIL {nfail}/{len(selected) - nskip}; SKIP {nskip}")
    for server in srv or []:
        server.shutdown()
        server.server_close()

if __name__ == '__main__':
    main()
