"""Synthetic PIE + PT_INTERP + rootfs ABI test, not a glibc/musl test.

The PIC instruction sequences were assembled with Clang for the three ISAs
and extracted from .text; there are no object relocations. No legacy SDK or
cross compiler is needed at test time. The interpreter scans auxv for AT_BASE
and AT_ENTRY and jumps to the main program. The main opens a file in the
rootfs, checks its stat64/stat size, mmaps it privately and writes its five
bytes. The i386 main additionally checks set/get_thread_area and a GS load.
"""
import pathlib
import struct
import subprocess
import sys
import tempfile

INTERP = {
    'i386': '8b04248d74840c31ff31ed8b068b560483c60883f807750289d783f809750289d585c075e685ff740685ed7402ffe5b801000000bb07000000cd80f4',
    'ppc': '80a1000038a5000354a5103a7ca12a1438c0000038e00000810500008125000438a500082c080007408200087d264b782c080009408200087d274b782c0800004082ffd82c060000418200182c070000418200107cec3b787ce903a64e80042038600007380000014400000248000000',
    'ppc64': 'e8a1000038a5000378a51f247ca12a1438c0000038e00000e9050000e925000838a500102c080007408200087d264b782c080009408200087d274b782c0800004082ffd82c260000418200182c270000418200107cec3b787ce903a64e80042038600007380000014400000248000000',
}
MAIN = {
    'i386': 'e8000000005d8d85f700000083ec10c70424ffffffff89442404c7442408ffff0f00c744240c51000000b8f300000089e3cd8085c00f85b30000008b0424c1e00383c8038ee865a1000000003d785634120f8597000000b8f400000089e3cd8085c00f8586000000837c240c51757f83c4108d8dfb000000b827010000bb9cffffff31d2cd803d01f0ffff736189c781ec80000000b8c500000089fb89e1cd8085c0754a837c242c05754381c480000000b8c000000031dbb900100000ba01000000be0200000031edcd803d01f0ffff731c89c1b804000000bb01000000ba05000000cd8083f805750431dbeb05bb07000000b801000000cd80f490785634122f6c69622f6d65737361676500',
    'ppc': '480000057fc802a63bde00a83800011e3860ff9c7fc4f37838a00000440000024183007c7c7f1b783821ff00380000c57fe3fb787c240b78440000024183006080a100342c0500054082005438210100380000c0386000003880100038a0000138c000027fe7fb7839000000440000024183002c7c641b78380000043860000138a0000544000002418300142c0300054082000c3860000048000008386000073800000144000002480000002f6c69622f6d65737361676500',
    'ppc64': '480000057fc802a63bde00a83800011e3860ff9c7fc4f37838a00000440000024183007c7c7f1b783821ff003800006c7fe3fb787c240b784400000241830060e8a100302c25000540820054382101003800005a386000003880100038a0000138c000027fe7fb7839000000440000024183002c7c641b78380000043860000138a0000544000002418300142c0300054082000c3860000048000008386000073800000144000002480000002f6c69622f6d65737361676500',
}


def image(cpu, main):
    wide = cpu == 'ppc64'
    be = cpu != 'i386'
    order = '>' if be else '<'
    machine = {'i386': 3, 'ppc': 20, 'ppc64': 21}[cpu]
    ident = b'\x7fELF' + bytes([2 if wide else 1, 2 if be else 1, 1]) + bytes(9)
    name = b'/lib/eom-ld.so\0'
    if wide:
        header = ident + struct.pack('>HHIQQQIHHHHHH', 3, machine, 1, 0x200, 64, 0, 2, 64, 56, 2 if main else 1, 0, 0, 0)
        ph = struct.pack('>IIQQQQQQ', 1, 5, 0, 0, 0, 4096, 4096, 4096)
        if main:
            ph += struct.pack('>IIQQQQQQ', 3, 4, 0x700, 0x700, 0x700, len(name), len(name), 1)
    else:
        header = ident + struct.pack(order+'HHIIIIIHHHHHH', 3, machine, 1, 0x200, 52, 0, 0, 52, 32, 2 if main else 1, 0, 0, 0)
        ph = struct.pack(order+'IIIIIIII', 1, 0, 0, 0, 4096, 4096, 5, 4096)
        if main:
            ph += struct.pack(order+'IIIIIIII', 3, 0x700, 0x700, 0x700, len(name), len(name), 4, 1)
    code = bytes.fromhex((MAIN if main else INTERP)[cpu])
    out = bytearray(4096)
    out[:len(header+ph)] = header+ph
    out[0x200:0x200+len(code)] = code
    if main:
        out[0x700:0x700+len(name)] = name
    return out


def make_root(root, cpu):
    (root/'lib').mkdir()
    (root/'bin').mkdir()
    (root/'bin/app').write_bytes(image(cpu, True))
    (root/'lib/real-ld.so').write_bytes(image(cpu, False))
    (root/'lib/eom-ld.so').symlink_to('/lib/real-ld.so')
    (root/'lib/message').write_bytes(b'DYN!\n')


def main():
    exe, cpu = sys.argv[1:3]
    with tempfile.TemporaryDirectory() as tmp:
        root = pathlib.Path(tmp)
        make_root(root, cpu)
        args = [exe, '--backend', 'unicorn', '--root', str(root), '/bin/app']
        run = subprocess.run(args, capture_output=True, timeout=20)
        assert run.returncode == 0 and run.stdout == b'DYN!\n', run
        (root/'lib/eom-ld.so').unlink()
        run = subprocess.run(args, capture_output=True, timeout=20)
        assert run.returncode != 0 and not run.stdout, run


if __name__ == '__main__':
    main()
