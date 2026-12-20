#!/usr/bin/env python3
"""Hand-assembled AArch64 guest exercising HVF clone(CLONE_VM|CLONE_THREAD),
thread exit and futex wait/wake via CLONE_CHILD_CLEARTID.

The guest:
  clone(CLONE_VM|CLONE_SIGHAND|CLONE_THREAD|CLONE_CHILD_CLEARTID,
        child_stack=0x600000, ..., child_tid=&shared)
  child:  shared.flag = 1; exit(7)          # clears child_tid and wakes
  parent: futex_wait(&shared.child_tid, tid)
          require flag == 1 and child_tid == 0; exit_group(0)
"""
import argparse
import pathlib
import struct
import subprocess
import tempfile

BASE = 0x400000
DATA = 0x500000
CHILD_STACK = 0x600000
CODE_OFF = 0x1000
DATA_OFF = 0x2000


def movz(rd, imm, shift=0, width=64):
    base = 0xD2800000 if width == 64 else 0x52800000
    return base | ((shift // 16) << 21) | ((imm & 0xFFFF) << 5) | rd


def movk(rd, imm, shift=0):
    return 0xF2800000 | ((shift // 16) << 21) | ((imm & 0xFFFF) << 5) | rd


MOV_XZR = {1: 0xAA1F03E1, 2: 0xAA1F03E2, 3: 0xAA1F03E3, 4: 0xAA1F03E4, 5: 0xAA1F03E5}
SVC = 0xD4000001


def build_code():
    items = []
    labels = {}
    patches = []

    def insn(word):
        items.append(word)

    def label(name):
        labels[name] = len(items)

    def branch(opcode, target, rt):
        patches.append((len(items), opcode, target, rt))
        insn(0)

    insn(movz(19, 0x50, 16))          # x19 = shared page
    # CLONE_VM|CLONE_SIGHAND|CLONE_THREAD|CLONE_PARENT_SETTID|CLONE_CHILD_CLEARTID
    insn(movz(0, 0x31, 16))
    insn(movk(0, 0x900))
    insn(movz(1, 0x60, 16))           # child stack
    insn(0xAA1303E2)                  # mov x2, x19 (parent_tid)
    insn(MOV_XZR[3])
    insn(0xAA1303E4)                  # mov x4, x19 (child_tid)
    insn(movz(8, 220))                # clone
    insn(SVC)
    branch(0xB5000000, 'parent', 0)   # cbnz x0, parent
    # child: shared flag, SIG_IGN, tgkill, pidfd
    insn(movz(5, 1, width=32))
    insn(0xB9002265)                  # str w5, [x19, #32]
    insn(0x91040261)                  # add x1, x19, #0x100
    insn(movz(5, 1, width=32))
    insn(0xB9000025)                  # str w5, [x1]  (sa_handler = SIG_IGN)
    insn(movz(0, 10))                 # SIGUSR1
    insn(movz(3, 8))                  # sigsetsize
    insn(movz(8, 134))                # rt_sigaction
    insn(SVC)
    branch(0xB5000000, 'fail_action', 0)
    insn(movz(8, 172))                # getpid
    insn(SVC)
    insn(0xAA0003E9)                  # mov x9, x0
    insn(movz(8, 178))                # gettid
    insn(SVC)
    insn(0xAA0003EA)                  # mov x10, x0
    insn(0xAA0903E0)                  # mov x0, x9
    insn(0xAA0A03E1)                  # mov x1, x10
    insn(movz(2, 10, width=32))       # SIGUSR1
    insn(movz(8, 131))                # tgkill
    insn(SVC)
    branch(0xB5000000, 'fail_sig', 0)
    insn(0xAA0A03E0)                  # mov x0, x10
    insn(MOV_XZR[1])
    insn(movz(8, 434))                # pidfd_open
    insn(SVC)
    branch(0x37F80000, 'fail_pidfd', 0)  # tbnz x0, #63 (fd negativo)
    insn(0xAA0003EB)                  # mov x11, x0
    insn(0xAA0B03E0)                  # mov x0, x11
    insn(MOV_XZR[1])
    insn(MOV_XZR[2])
    insn(MOV_XZR[3])
    insn(movz(8, 424))                # pidfd_send_signal
    insn(SVC)
    branch(0xB5000000, 'fail_pidfd', 0)
    insn(0xAA0B03E0)                  # mov x0, x11
    insn(movz(8, 57))                 # close
    insn(SVC)
    insn(movz(0, 7))
    insn(movz(8, 93))                 # exit (thread)
    insn(SVC)
    label('fail_action')
    insn(movz(0, 8))
    insn(movz(8, 94))
    insn(SVC)
    label('fail_sig')
    insn(movz(0, 5))
    insn(movz(8, 94))
    insn(SVC)
    label('fail_pidfd')
    insn(movz(0, 6))
    insn(movz(8, 94))
    insn(SVC)
    label('parent')
    insn(0xAA0003E2)                  # mov x2, x0 (expected tid)
    insn(0xAA1303E0)                  # mov x0, x19 (uaddr)
    insn(movz(1, 0, width=32))        # FUTEX_WAIT
    insn(MOV_XZR[3])                  # timeout NULL
    insn(MOV_XZR[4])
    insn(MOV_XZR[5])
    insn(movz(8, 98))                 # futex
    insn(SVC)
    insn(0xB9402265)                  # ldr w5, [x19, #32]
    branch(0x34000000, 'fail_flag', 5)
    insn(0xB9400265)                  # ldr w5, [x19]
    branch(0x35000000, 'fail_tid', 5)
    insn(movz(0, 0))
    insn(movz(8, 94))                 # exit_group(0)
    insn(SVC)
    label('fail_flag')
    insn(movz(0, 3))
    insn(movz(8, 94))
    insn(SVC)
    label('fail_tid')
    insn(movz(0, 4))
    insn(movz(8, 94))
    insn(SVC)
    for at, opcode, target, rt in patches:
        offset = labels[target] - at
        items[at] = opcode | ((offset & 0x7FFFF) << 5) | rt
    return b''.join(struct.pack('<I', word) for word in items)


def build_elf():
    code = build_code()
    entry = BASE + CODE_OFF
    ident = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9)
    ehdr = struct.pack('<16sHHIQQQIHHHHHH', ident, 2, 183, 1, entry, 64, 0, 0,
                      64, 56, 2, 0, 0, 0)
    code_phdr = struct.pack('<IIQQQQQQ', 1, 5, 0, BASE, BASE,
                           CODE_OFF + len(code), CODE_OFF + len(code), 0x1000)
    data_phdr = struct.pack('<IIQQQQQQ', 1, 6, DATA_OFF, DATA, DATA,
                           16, 0x200000, 0x1000)
    image = bytearray(ehdr + code_phdr + data_phdr)
    image.extend(b'\0' * (CODE_OFF - len(image)))
    image.extend(code)
    image.extend(b'\0' * (DATA_OFF - len(image)))
    image.extend(b'\0' * 16)
    return bytes(image)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('launcher', type=pathlib.Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='eom-hvf-thread-') as tmp:
        guest = pathlib.Path(tmp) / 'thread.elf'
        guest.write_bytes(build_elf())
        result = subprocess.run(
            [str(args.launcher.resolve()), '--backend=hvf', str(guest)],
            capture_output=True, text=True, timeout=30)
        if result.returncode != 0:
            raise SystemExit(
                f'HVF clone/futex fixture failed: exit={result.returncode} '
                f'stdout={result.stdout!r} stderr={result.stderr!r}')
    print('PASS: HVF clone(CLONE_VM|CLONE_THREAD) + futex + thread exit')


if __name__ == '__main__':
    main()
