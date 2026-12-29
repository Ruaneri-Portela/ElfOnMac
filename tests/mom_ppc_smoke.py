"""Generate a big-endian PPC Mach-O without an obsolete Apple SDK."""
import pathlib
import struct
import subprocess
import sys
import tempfile

def image():
    # __TEXT at 0x1000, code at 0x1100, string at 0x1180.
    # write(1, msg, 7), skip failure exit, test EBADF path, exit(0).
    insns = [
        0x38000004, 0x38600001, 0x38801180, 0x38a00007, 0x44000002,
        0x48000020,  # unexpected write failure -> failure
        0x38000006, 0x38607fff, 0x44000002,
        0x48000008,  # expected failure -> exit success
        0x4800000c,  # unexpected success -> failure
        0x38600000, 0x48000008, 0x38600001,
        0x38000001, 0x44000002, 0x48000000,
    ]
    seg = struct.pack(">II16sIIIIIIII", 1, 56, b"__TEXT", 0x1000,
                      0x1000, 0, 0x1000, 5, 5, 0, 0)
    state = [0x1100, 0] + [0] * 38
    thread = struct.pack(">IIII40I", 5, 176, 1, 40, *state)
    header = struct.pack(">7I", 0xfeedface, 18, 0, 2, 2, len(seg)+len(thread), 1)
    data = bytearray(0x1000)
    data[:len(header+seg+thread)] = header+seg+thread
    struct.pack_into(">"+str(len(insns))+"I", data, 0x100, *insns)
    data[0x180:0x187] = b"PPC-OK\n"
    return data

def main():
    with tempfile.TemporaryDirectory() as tmp:
        p = pathlib.Path(tmp) / "ppc"
        p.write_bytes(image())
        out = subprocess.check_output([sys.argv[1], "inspect", "--cpu", "ppc", str(p)], text=True)
        assert "ppc" in out and "0x1100" in out, out
        if "--execute" in sys.argv:
            run = subprocess.run([sys.argv[1], "run", "--engine", "unicorn",
                                  "--cpu", "ppc", str(p)], capture_output=True, timeout=15)
            assert run.returncode == 0 and b"PPC-OK\n" in run.stdout, run
if __name__ == "__main__":
    main()
