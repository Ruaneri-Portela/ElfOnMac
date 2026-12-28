#!/usr/bin/env python3
"""Check Linux sendfile/copy_file_range ABI using real regular files."""
import errno
import os
import sys
import tempfile


def expect_errno(expected, operation):
    try:
        operation()
    except OSError as exc:
        assert exc.errno == expected, (expected, exc.errno)
    else:
        raise AssertionError(f"expected errno {expected}")


def main():
    payload = bytes(range(256)) * 512
    with tempfile.TemporaryDirectory() as directory:
        with open(os.path.join(directory, "input"), "w+b", buffering=0) as src, \
             open(os.path.join(directory, "output"), "w+b", buffering=0) as dst:
            src.write(payload)
            src.seek(7)
            assert os.sendfile(dst.fileno(), src.fileno(), 11, 4096) == 4096
            assert src.tell() == 7
            assert dst.tell() == 4096
            dst.seek(0)
            assert dst.read() == payload[11:4107]
            dst.seek(0)
            dst.truncate()
            assert os.sendfile(dst.fileno(), src.fileno(), None, 31) == 31
            assert src.tell() == 38
            dst.seek(0)
            assert dst.read() == payload[7:38]
            expect_errno(errno.EBADF,
                         lambda: os.sendfile(dst.fileno(), -1, 0, 0))

            if hasattr(os, "copy_file_range"):
                dst.seek(0)
                dst.truncate()
                assert os.copy_file_range(src.fileno(), dst.fileno(), 65537,
                                          offset_src=3, offset_dst=0) == 65537
                assert src.tell() == 38
                assert dst.tell() == 0
                assert dst.read() == payload[3:65540]
                dst.seek(0)
                dst.truncate()
                assert os.copy_file_range(src.fileno(), dst.fileno(), 63) == 63
                assert src.tell() == 101
                assert dst.tell() == 63
                dst.seek(0)
                assert dst.read() == payload[38:101]
                print("copy_file_range: PASS")
            else:
                print("copy_file_range: unavailable in guest Python")
    print("sendfile: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
