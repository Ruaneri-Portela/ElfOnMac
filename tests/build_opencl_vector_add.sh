#!/bin/sh
# Build the native-ISA Linux guest fixture and its OpenCL shim.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ARCH=${1:-}
OUT=${2:-"$ROOT/build/opencl-$ARCH"}
ZIG=${ZIG:-/opt/local/bin/zig}
case "$ARCH" in
  arm64) TARGET=aarch64-linux-musl ;;
  x86_64) TARGET=x86_64-linux-musl ;;
  *)
    echo "Usage: $0 arm64|x86_64 [output-directory]" >&2
    exit 2
    ;;
esac
mkdir -p "$OUT/lib"
# The guest OpenCL shim is part of the CMake GPU module (modules-gpu).
SHIM_DIR=${ELFONMAC_LIB_PATH:-"$ROOT/build/modules/gpu"}
cp "$SHIM_DIR/libOpenCL.so.1" "$OUT/lib/"
"$ZIG" cc -target "$TARGET" -nostdlib -O0 -fno-builtin \
  -fno-sanitize=all -I "$ROOT/include" -L"$OUT/lib" \
  -Wl,-e,main -Wl,-rpath,'$ORIGIN/lib' \
  -o "$OUT/opencl-vector-add.elf" "$ROOT/tests/opencl_vector_add_linux.c" \
  -lOpenCL
file "$OUT/opencl-vector-add.elf"
