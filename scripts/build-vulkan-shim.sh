#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ARCH=${1:-}
OUT=${2:-${ELFONMAC_LIB_PATH:-/tmp/elfonmac_vulkan_$ARCH}}
ZIG=${ZIG:-/opt/local/bin/zig}
case "$ARCH" in
  arm64) TARGET=aarch64-linux-musl ;;
  x86_64) TARGET=x86_64-linux-musl ;;
  *)
    echo "Usage: $0 arm64|x86_64 [output-directory]" >&2
    exit 2
    ;;
esac
if [ ! -x "$ZIG" ]; then
  command -v zig >/dev/null 2>&1 || {
    echo "zig is required (set ZIG=/path/to/zig)" >&2
    exit 2
  }
  ZIG=$(command -v zig)
fi
mkdir -p "$OUT/lib"
"$ZIG" cc -target "$TARGET" -nostdlib -shared -fPIC \
  -I "$ROOT/include" -O0 -fno-builtin -fno-sanitize=all \
  -Wl,-soname,libvulkan.so.1 -o "$OUT/lib/libvulkan.so.1" \
  "$ROOT/src/lib/eom/bind/vulkan_shim.c"
ln -sf libvulkan.so.1 "$OUT/lib/libvulkan.so"
"$ZIG" cc -target "$TARGET" -nostdlib -shared -fPIC \
  -I "$ROOT/include" -O0 -fno-builtin -fno-sanitize=all \
  -Wl,-soname,libX11.so.6 -o "$OUT/lib/libX11.so.6" \
  "$ROOT/src/lib/eom/bind/x11_shim.c"
ln -sf libX11.so.6 "$OUT/lib/libX11.so"
"$ZIG" cc -target "$TARGET" -nostdlib -shared -fPIC \
  -I "$ROOT/include" -O0 -fno-builtin -fno-sanitize=all \
  -Wl,-soname,libGL.so.1 -o "$OUT/lib/libGL.so.1" "$ROOT/src/lib/eom/bind/gl_shim.c"
ln -sf libGL.so.1 "$OUT/lib/libGL.so"
"$ZIG" cc -target "$TARGET" -nostdlib -fno-builtin -fno-sanitize=all \
  -I "$ROOT/include" -L"$OUT/lib" -Wl,-e,main -Wl,-rpath,'$ORIGIN/lib' \
  -o "$OUT/x11-graphics-demo.elf" "$ROOT/tests/vulkan_guest_probe.c" \
  -l:libvulkan.so.1 -l:libGL.so.1 -l:libX11.so.6
file "$OUT/lib/libvulkan.so.1" "$OUT/lib/libGL.so.1" "$OUT/lib/libX11.so.6" \
  "$OUT/x11-graphics-demo.elf"
