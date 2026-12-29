"""Generate thin/universal PPC Mach-O without a legacy SDK."""
import pathlib
import struct
import subprocess
import sys
import tempfile

def image(wide):
    insns = [0x38000004, 0x38600001, 0x38801280, 0x38a00007, 0x44000002,
             0x48000020, 0x38000006, 0x38607fff, 0x44000002,
             0x48000008, 0x4800000c, 0x38600000, 0x48000008,
             0x38600001, 0x38000001, 0x44000002, 0x48000000]
    if wide:
        seg = struct.pack(">II16sQQQQIIII", 0x19, 72, b"__TEXT", 0x1000,
                          0x1000, 0, 0x1000, 5, 5, 0, 0)
        thread = struct.pack(">IIIIQ", 5, 320, 5, 76, 0x1200) + bytes(296)
        header = struct.pack(">8I", 0xfeedfacf, 0x01000012, 0, 2, 2, len(seg)+len(thread), 1, 0)
    else:
        seg = struct.pack(">II16sIIIIIIII", 1, 56, b"__TEXT", 0x1000,
                          0x1000, 0, 0x1000, 5, 5, 0, 0)
        thread = struct.pack(">IIII40I", 5, 176, 1, 40, 0x1200, *([0]*39))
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
        p.write_bytes(image(wide))
        out = subprocess.check_output([sys.argv[1], "inspect", "--cpu", cpu, str(p)], text=True)
        assert cpu in out and "0x1200" in out, out
        if "--execute" in sys.argv:
            run = subprocess.run([sys.argv[1], "run", "--engine", "unicorn",
                                  "--cpu", cpu, str(p)], capture_output=True, timeout=15)
            assert run.returncode == 0 and b"PPC-OK\n" in run.stdout, run
if __name__ == "__main__":
    main()
