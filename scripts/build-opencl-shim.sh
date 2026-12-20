#!/bin/sh
# Build the Linux guest OpenCL ABI shim for one native guest ISA.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ARCH=${1:-}
case "$ARCH" in
  arm64) TARGET=aarch64-linux-musl ;;
  x86_64) TARGET=x86_64-linux-musl ;;
  *)
    echo "Usage: $0 arm64|x86_64 [output-directory]" >&2
    exit 2
    ;;
esac
ZIG=${ZIG:-/opt/local/bin/zig}
OUT=${2:-${ELFONMAC_LIB_PATH:-/tmp/elfonmac_opencl_$ARCH}}
mkdir -p "$OUT"
"$ZIG" cc -target "$TARGET" -nostdlib -shared -fPIC \
  -I "$ROOT/include" -O0 -fno-builtin -fno-sanitize=all \
  -Wl,-soname,libOpenCL.so.1 \
  -o "$OUT/libOpenCL.so.1" "$ROOT/src/lib/bind/opencl_shim.c"
ln -sf libOpenCL.so.1 "$OUT/libOpenCL.so"
file "$OUT/libOpenCL.so.1"
