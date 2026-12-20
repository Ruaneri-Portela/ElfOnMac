#!/bin/sh
# Build the Linux AArch64 guest GL/EGL/Vulkan shims used by `ElfOnMac --gl`.
# Output: <out>/libGL.so.1, <out>/libEGL.so.1 and <out>/libvulkan.so.1 (plus
# dev symlinks).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
GUEST_ROOT=${1:-"$ROOT/assets/eom-alpine"}
OUT=${2:-"$ROOT/build/gl-shim"}
BIN=${ELFONMAC_BIN:-"$ROOT/build/ElfOnMac"}

if [ ! -f "$GUEST_ROOT/usr/include/dlfcn.h" ] || [ ! -x "$GUEST_ROOT/usr/bin/ld.bfd" ]; then
  echo "Install musl-dev and binutils in the Alpine ARM64 rootfs first." >&2
  exit 1
fi
if [ ! -x "$BIN" ]; then
  echo "Build ElfOnMac first: $BIN not found." >&2
  exit 1
fi

mkdir -p "$OUT"
OUT=$(CDPATH= cd -- "$OUT" && pwd -P)
WORK=$(mktemp -d "$OUT/.build.XXXXXX")
trap 'rm -rf "$WORK"' EXIT

xcrun clang -target aarch64-linux-musl -fPIC -ffreestanding -O2 \
  -isystem "$GUEST_ROOT/usr/include" -I "$ROOT/include" -I "$ROOT/src/lib/bind" \
  -c "$ROOT/src/lib/bind/gl_shim.c" -o "$WORK/gl_shim.o"
xcrun clang -target aarch64-linux-musl -fPIC -ffreestanding -O2 \
  -isystem "$GUEST_ROOT/usr/include" -I "$ROOT/include" -I "$ROOT/src/lib/bind" \
  -c "$ROOT/src/lib/bind/vulkan_shim.c" -o "$WORK/vulkan_shim.o"
xcrun clang -target aarch64-linux-musl -fPIC -ffreestanding -O2 \
  -isystem "$GUEST_ROOT/usr/include" -I "$ROOT/include" -I "$ROOT/src/lib/bind" \
  -c "$ROOT/src/lib/bind/egl_shim.c" -o "$WORK/egl_shim.o"
xcrun clang -target aarch64-linux-musl -fPIC -ffreestanding -O2 \
  -isystem "$GUEST_ROOT/usr/include" -I "$ROOT/include" -I "$ROOT/src/lib/bind" \
  -c "$ROOT/src/lib/bind/openal_shim.c" -o "$WORK/openal_shim.o"

timeout -k 1 30 "$BIN" --root "$GUEST_ROOT" --bind "$WORK:/mnt/eom-gl-build" \
  /usr/bin/ld.bfd -shared -z max-page-size=16384 -soname libGL.so.1 \
  -o /mnt/eom-gl-build/libGL.so.1 /mnt/eom-gl-build/gl_shim.o
timeout -k 1 30 "$BIN" --root "$GUEST_ROOT" --bind "$WORK:/mnt/eom-gl-build" \
  /usr/bin/ld.bfd -shared -z max-page-size=16384 -soname libEGL.so.1 \
  -o /mnt/eom-gl-build/libEGL.so.1 /mnt/eom-gl-build/gl_shim.o
timeout -k 1 30 "$BIN" --root "$GUEST_ROOT" --bind "$WORK:/mnt/eom-gl-build" \
  /usr/bin/ld.bfd -shared -z max-page-size=16384 -soname libvulkan.so.1 \
  -o /mnt/eom-gl-build/libvulkan.so.1 /mnt/eom-gl-build/vulkan_shim.o
timeout -k 1 30 "$BIN" --root "$GUEST_ROOT" --bind "$WORK:/mnt/eom-gl-build" \
  /usr/bin/ld.bfd -shared -z max-page-size=16384 -soname libEGL.so.1 \
  -o /mnt/eom-gl-build/libEGL.so.1 /mnt/eom-gl-build/egl_shim.o
timeout -k 1 30 "$BIN" --root "$GUEST_ROOT" --bind "$WORK:/mnt/eom-gl-build" \
  /usr/bin/ld.bfd -shared -z max-page-size=16384 -soname libopenal.so.1 \
  -o /mnt/eom-gl-build/libopenal.so.1 /mnt/eom-gl-build/openal_shim.o

mv "$WORK/libGL.so.1" "$WORK/libEGL.so.1" "$WORK/libvulkan.so.1" \
   "$WORK/libopenal.so.1" "$OUT/"
ln -sf libGL.so.1 "$OUT/libGL.so"
ln -sf libEGL.so.1 "$OUT/libEGL.so"
ln -sf libvulkan.so.1 "$OUT/libvulkan.so"
ln -sf libopenal.so.1 "$OUT/libopenal.so"
ln -sf libGL.so.1 "$OUT/libGLESv2.so.2"
printf '%s\n' "$OUT"
