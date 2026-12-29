"""Static ELF and i386 Mach-O execution fixtures without a cross-toolchain."""
import pathlib
import struct
import subprocess
import sys
import tempfile

def x86(base, macho=False):
    # eax syscall; ebx, ecx, edx args.
    return (b"\xb8" + struct.pack("<I", 0x2000004 if macho else 4)
            + b"\xbb\x01\x00\x00\x00\xb9" + struct.pack("<I", base+0x280)
            + b"\xba\x08\x00\x00\x00\xcd\x80"
            + b"\xb8" + struct.pack("<I", 0x2000001 if macho else 1)
            + b"\x31\xdb\xcd\x80\xf4")

def elf(cpu, vector=False):
    wide = cpu == "ppc64"
    be = cpu != "i386"
    order = ">" if be else "<"
    base = 0x100001000 if wide else 0x10000
    machine = {"i386":3, "ppc":20, "ppc64":21}[cpu]
    ident = b"\x7fELF" + bytes([2 if wide else 1, 2 if be else 1, 1]) + bytes(9)
    if wide:
        hdr = ident + struct.pack(">HHIQQQIHHHHHH", 2, machine, 1, base+0x200, 64, 0, 2, 64, 56, 1, 0, 0, 0)
        ph = struct.pack(">IIQQQQQQ", 1, 5, 0, base, base, 4096, 4096, 4096)
    else:
        hdr = ident + struct.pack(order+"HHIIIIIHHHHHH", 2, machine, 1, base+0x200, 52, 0, 0, 52, 32, 1, 0, 0, 0)
        ph = struct.pack(order+"IIIIIIII", 1, 0, base, base, 4096, 4096, 5, 4096)
    if vector:
        # Two guest iovecs at 0x290. Verify that writev returns eight bytes,
        # not a host-endian pointer/length or a silently ignored error.
        if be:
            code = struct.pack(">15I", 0x38000092, 0x38600001, 0x48000005,
                0x7c8802a6, 0x38840084, 0x38a00002, 0x44000002,
                0x2c030008, 0x40820010, 0x38600000, 0x38000001,
                0x44000002, 0x38600007, 0x38000001, 0x44000002)
        else:
            code = (b"\xb8\x92\x00\x00\x00\xbb\x01\x00\x00\x00\xb9"
                    + struct.pack("<I", base+0x290)
                    + b"\xba\x02\x00\x00\x00\xcd\x80\x83\xf8\x08\x75\x0a"
                    + b"\xb8\x01\x00\x00\x00\x31\xdb\xcd\x80\xf4"
                    + b"\xb8\x01\x00\x00\x00\xbb\x07\x00\x00\x00\xcd\x80\xf4")
        data = wrap(hdr+ph, code)
        fmt = order + ("QQQQ" if wide else "IIII")
        struct.pack_into(fmt, data, 0x290, base+0x280, 4, base+0x284, 4)
        return data
    if be:
        code = struct.pack(">10I", 0x38000004, 0x38600001, 0x48000005, 0x7c8802a6,
                           0x38840074, 0x38a00008, 0x44000002, 0x38000001,
                           0x38600000, 0x44000002)
    else:
        code = x86(base)
    return wrap(hdr+ph, code)

def wrap(header, code):
    data = bytearray(4096)
    data[:len(header)] = header
    data[0x200:0x200+len(code)] = code
    data[0x280:0x288] = b"EMU-OK!\n"
    return data

def macho():
    base = 0x1000
    seg = struct.pack("<II16sIIIIIIII", 1, 56, b"__TEXT", base, 4096, 0, 4096, 5, 5, 0, 0)
    state = [0]*16
    state[10] = base+0x200
    thread = struct.pack("<IIII16I", 5, 80, 1, 16, *state)
    hdr = struct.pack("<7I", 0xfeedface, 7, 3, 2, 2, len(seg)+len(thread), 1)
    return wrap(hdr+seg+thread, x86(base, True))

def main():
    exe, engine, cpu = sys.argv[1:4]
    with tempfile.TemporaryDirectory() as tmp:
        path = pathlib.Path(tmp)/cpu
        mom = "--macho" in sys.argv
        path.write_bytes(macho() if mom else elf(cpu, '--vector' in sys.argv))
        args = [exe,"run","--engine",engine,"--cpu",cpu,str(path)] if mom else [exe,"--backend",engine,str(path)]
        run = subprocess.run(args, capture_output=True, timeout=15)
        assert run.returncode == 0 and b"EMU-OK!\n" in run.stdout, run
if __name__ == "__main__":
    main()
