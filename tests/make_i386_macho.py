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
LC_SYMTAB = 0x2
LC_UNIXTHREAD = 0x5
LC_LOAD_DYLIB = 0xC
LC_DYSYMTAB = 0xB
CPU_TYPE_I386 = 7
CPU_SUBTYPE_I386_ALL = 3
MH_EXECUTE = 2
S_NON_LAZY_SYMBOL_POINTERS = 0x6
PAGE = 0x1000


def text_section(obj):
    with open(obj, "rb") as f:
        data = f.read()
    magic, _, _, _, ncmds, _, _ = struct.unpack_from("<IiiIIII", data, 0)
    if magic != MH_MAGIC:
        raise SystemExit("not a 32-bit Mach-O object")
    offset = 28
    code = None
    symbols = {}
    undefined = []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, offset)
        if cmd == LC_SEGMENT:
            nsects = struct.unpack_from("<I", data, offset + 48)[0]
            for s in range(nsects):
                base = offset + 56 + s * 68
                sectname = data[base:base + 16].rstrip(b"\0")
                if sectname == b"__text":
                    size, fileoff = struct.unpack_from("<II", data, base + 36)
                    code = data[fileoff:fileoff + size]
        elif cmd == LC_SYMTAB:
            symoff, nsyms, stroff, strsize = struct.unpack_from(
                "<IIII", data, offset + 8)
            for index in range(nsyms):
                entry = symoff + index * 12
                name_offset = struct.unpack_from("<I", data, entry)[0]
                if name_offset >= strsize:
                    continue
                end = data.find(b"\0", stroff + name_offset,
                                stroff + strsize)
                if end < 0:
                    continue
                name = data[stroff + name_offset:end].decode("ascii")
                n_type = data[entry + 4]
                n_value = struct.unpack_from("<I", data, entry + 8)[0]
                if n_type & 0x0E == 0x0E:
                    symbols[name] = n_value
                elif n_type & 0x01 and n_type & 0x0E == 0:
                    undefined.append(name)
        offset += cmdsize
    if code is None:
        raise SystemExit("__text section not found")
    return code, symbols, undefined


def main():
    clang, source, output = sys.argv[1:4]
    with tempfile.TemporaryDirectory() as work:
        obj = os.path.join(work, "hello.o")
        subprocess.run([clang, "-target", "i386-apple-macos10.13", "-c",
                        source, "-o", obj], check=True)
        code, symbols, _ = text_section(obj)
    if "_start" not in symbols or "_shim_value" not in symbols:
        raise SystemExit("i386 fixture must define _start and _shim_value")

    header_size = 28
    pagezero_size = 56
    text_size = 56 + 68
    data_size = 56 + 2 * 68
    thread_size = 16 + 16 * 4
    symtab_size = 24
    dysymtab_size = 80
    dylib_path = b"/usr/lib/libSystem.B.dylib\0"
    dylib_size = (24 + len(dylib_path) + 3) & ~3
    sizeofcmds = (pagezero_size + text_size + data_size + thread_size +
                  symtab_size + dysymtab_size + dylib_size)
    text_address = PAGE + header_size + sizeofcmds
    entry = text_address + symbols["_start"]
    total = text_address - PAGE + len(code)
    vmsize = (total + PAGE - 1) & ~(PAGE - 1)
    data_fileoff = 0x2000
    data_address = 0x3000
    undefined = ["_shim_value"]
    exports = list(symbols.items())
    nsyms = len(undefined) + len(exports)
    symoff = data_fileoff + 8
    stroff = symoff + nsyms * 12
    strings = bytearray(b"\0")
    string_offsets = {}
    for name in undefined + [name for name, _ in exports]:
        if name in string_offsets:
            continue
        string_offsets[name] = len(strings)
        strings += name.encode("ascii") + b"\0"
    indirectsymoff = (stroff + len(strings) + 3) & ~3

    out = bytearray()
    out += struct.pack("<IiiIIII", MH_MAGIC, CPU_TYPE_I386, CPU_SUBTYPE_I386_ALL,
                       MH_EXECUTE, 7, sizeofcmds, 0)
    # __PAGEZERO
    out += struct.pack("<II16sIIIIIIII", LC_SEGMENT, pagezero_size,
                       b"__PAGEZERO".ljust(16, b"\0"), 0, PAGE, 0, 0, 0, 0, 0, 0)
    # __TEXT with one __text section
    out += struct.pack("<II16sIIIIIIII", LC_SEGMENT, text_size,
                       b"__TEXT".ljust(16, b"\0"), PAGE, vmsize, 0, total,
                       7, 5, 1, 0)
    out += struct.pack("<16s16sIIIIIIIII", b"__text".ljust(16, b"\0"),
                       b"__TEXT".ljust(16, b"\0"), text_address, len(code),
                       header_size + sizeofcmds, 0, 0, 0, 0x80000400, 0, 0)
    # Writable data contains a pointer into __TEXT for 32-bit rebase tests.
    out += struct.pack("<II16sIIIIIIII", LC_SEGMENT, data_size,
                       b"__DATA".ljust(16, b"\0"), data_address, PAGE,
                       data_fileoff, 8, 3, 3, 2, 0)
    out += struct.pack("<16s16sIIIIIIIII", b"__data".ljust(16, b"\0"),
                       b"__DATA".ljust(16, b"\0"), data_address, 4,
                       data_fileoff, 0, 0, 0, 0, 0, 0)
    out += struct.pack("<16s16sIIIIIIIII",
                       b"__nl_symbol_ptr".ljust(16, b"\0"),
                       b"__DATA".ljust(16, b"\0"), data_address + 4, 4,
                       data_fileoff + 4, 0, 0, 0,
                       S_NON_LAZY_SYMBOL_POINTERS, 0, 0)
    # LC_UNIXTHREAD: i386_THREAD_STATE (flavor 1), 16 words, eip at index 10.
    state = [0] * 16
    state[10] = text_address + symbols["_start"]
    out += struct.pack("<IIII16I", LC_UNIXTHREAD, thread_size, 1, 16, *state)
    out += struct.pack("<IIIIII", LC_SYMTAB, symtab_size, symoff, nsyms,
                       stroff, len(strings))
    dysymtab = [0] * 18
    dysymtab[2] = len(undefined)
    dysymtab[3] = len(exports)
    dysymtab[5] = len(undefined)
    dysymtab[12] = indirectsymoff
    dysymtab[13] = 1
    out += struct.pack("<II18I", LC_DYSYMTAB, dysymtab_size, *dysymtab)
    out += struct.pack("<IIIIII", LC_LOAD_DYLIB, dylib_size, 24, 0, 0, 0)
    out += dylib_path
    out += b"\0" * (dylib_size - 24 - len(dylib_path))
    assert len(out) == entry - PAGE
    out += code
    out += b"\0" * (data_fileoff - len(out))
    out += struct.pack("<II", entry, 0)
    for name in undefined:
        out += struct.pack("<IBBHI", string_offsets[name], 0x01, 0, 0, 0)
    for name, value in exports:
        out += struct.pack("<IBBHI", string_offsets[name], 0x0F, 1, 0,
                           text_address + value)
    out += strings
    out += b"\0" * (indirectsymoff - len(out))
    out += struct.pack("<I", 0)
    with open(output, "wb") as f:
        f.write(out)


if __name__ == "__main__":
    main()
