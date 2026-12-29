"""Generate thin/universal PPC Mach-O without a legacy SDK."""
import pathlib
import struct
import subprocess
import sys
import tempfile

def image(wide):
    # PC-relative string pointer, Darwin success skips the cerror branch.
    insns = [0x38000004, 0x38600001, 0x48000005, 0x7c8802a6,
             0x38840074, 0x38a00007, 0x44000002, 0x48000040,
             0x38000006, 0x38607fff, 0x44000002, 0x48000008,
             0x4800002c, 0x3800ffe4, 0x44000002, 0x2c030000,
             0x4182001c, 0x3800ffe3, 0x44000002, 0x2c030000,
             0x4182000c, 0x38600000, 0x48000008, 0x38600001,
             0x38000001, 0x44000002, 0x48000000]
    base = 0x100001000 if wide else 0x1000
    if wide:
        seg = struct.pack(">II16sQQQQIIII", 0x19, 72, b"__TEXT", base,
                          0x1000, 0, 0x1000, 5, 5, 0, 0)
        thread = struct.pack(">IIIIQ", 5, 320, 5, 76, base+0x200) + bytes(296)
        header = struct.pack(">8I", 0xfeedfacf, 0x01000012, 0, 2, 2, len(seg)+len(thread), 1, 0)
    else:
        seg = struct.pack(">II16sIIIIIIII", 1, 56, b"__TEXT", base,
                          0x1000, 0, 0x1000, 5, 5, 0, 0)
        thread = struct.pack(">IIII40I", 5, 176, 1, 40, base+0x200, *([0]*39))
        header = struct.pack(">7I", 0xfeedface, 18, 0, 2, 2, len(seg)+len(thread), 1)
    data = bytearray(0x1000)
    data[:len(header+seg+thread)] = header+seg+thread
    struct.pack_into(">"+str(len(insns))+"I", data, 0x200, *insns)
    data[0x280:0x287] = b"PPC-OK\n"
    return data

def main():
    with tempfile.TemporaryDirectory() as tmp:
        wide = "--ppc64" in sys.argv
        cpu = "ppc64" if wide else "ppc"
        p = pathlib.Path(tmp) / cpu
        thin = image(wide)
        p.write_bytes(thin)
        fat = pathlib.Path(tmp) / "fat"
        fat.write_bytes(struct.pack(">7I", 0xcafebabe, 1, 0x01000012 if wide else 18, 0, 4096, len(thin), 12).ljust(4096, b"\0") + thin)
        for path in (p, fat):
            out = subprocess.check_output([sys.argv[1], "inspect", "--cpu", cpu, str(path)], text=True)
            assert cpu in out and ("0x100001200" if wide else "0x1200") in out, out
        if "--execute" in sys.argv:
            run = subprocess.run([sys.argv[1], "run", "--engine", "unicorn",
                                  "--cpu", cpu, str(p)], capture_output=True, timeout=15)
            assert run.returncode == 0 and b"PPC-OK\n" in run.stdout, run
if __name__ == "__main__":
    main()
