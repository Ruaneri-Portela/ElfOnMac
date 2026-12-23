#!/usr/bin/env python3
"""Assemble an i386 Darwin object and wrap its __text in a minimal Mach-O.

Usage: make_i386_macho.py <clang> <source.s> <output>

Modern ld64 refuses to link i386, so this script emits the executable
directly: __PAGEZERO, __TEXT/__text and LC_UNIXTHREAD with the i386 state.
"""
import os
import struct
import subprocess
import sys
import tempfile

MH_MAGIC = 0xFEEDFACE
LC_SEGMENT = 0x1
LC_UNIXTHREAD = 0x5
CPU_TYPE_I386 = 7
CPU_SUBTYPE_I386_ALL = 3
MH_EXECUTE = 2
PAGE = 0x1000


def text_section(obj):
    with open(obj, "rb") as f:
        data = f.read()
    magic, _, _, _, ncmds, _, _ = struct.unpack_from("<IiiIIII", data, 0)
    if magic != MH_MAGIC:
        raise SystemExit("not a 32-bit Mach-O object")
    offset = 28
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, offset)
        if cmd == LC_SEGMENT:
            nsects = struct.unpack_from("<I", data, offset + 48)[0]
            for s in range(nsects):
                base = offset + 56 + s * 68
                sectname = data[base:base + 16].rstrip(b"\0")
                if sectname == b"__text":
                    size, fileoff = struct.unpack_from("<II", data, base + 36)
                    return data[fileoff:fileoff + size]
        offset += cmdsize
    raise SystemExit("__text section not found")


def main():
    clang, source, output = sys.argv[1:4]
    with tempfile.TemporaryDirectory() as work:
        obj = os.path.join(work, "hello.o")
        subprocess.run([clang, "-target", "i386-apple-macos10.13", "-c",
                        source, "-o", obj], check=True)
        code = text_section(obj)

    header_size = 28
    pagezero_size = 56
    text_size = 56 + 68
    thread_size = 16 + 16 * 4
    sizeofcmds = pagezero_size + text_size + thread_size
    entry = PAGE + header_size + sizeofcmds
    total = entry - PAGE + len(code)
    vmsize = (total + PAGE - 1) & ~(PAGE - 1)

    out = bytearray()
    out += struct.pack("<IiiIIII", MH_MAGIC, CPU_TYPE_I386, CPU_SUBTYPE_I386_ALL,
                       MH_EXECUTE, 3, sizeofcmds, 0)
    # __PAGEZERO
    out += struct.pack("<II16sIIIIIIII", LC_SEGMENT, pagezero_size,
                       b"__PAGEZERO".ljust(16, b"\0"), 0, PAGE, 0, 0, 0, 0, 0, 0)
    # __TEXT with one __text section
    out += struct.pack("<II16sIIIIIIII", LC_SEGMENT, text_size,
                       b"__TEXT".ljust(16, b"\0"), PAGE, vmsize, 0, total,
                       7, 5, 1, 0)
    out += struct.pack("<16s16sIIIIIIIII", b"__text".ljust(16, b"\0"),
                       b"__TEXT".ljust(16, b"\0"), entry, len(code),
                       header_size + sizeofcmds, 0, 0, 0, 0x80000400, 0, 0)
    # LC_UNIXTHREAD: i386_THREAD_STATE (flavor 1), 16 words, eip at index 10.
    state = [0] * 16
    state[10] = entry
    out += struct.pack("<IIII16I", LC_UNIXTHREAD, thread_size, 1, 16, *state)
    assert len(out) == entry - PAGE
    out += code
    with open(output, "wb") as f:
        f.write(out)


if __name__ == "__main__":
    main()
