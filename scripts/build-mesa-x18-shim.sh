#!/bin/sh
# Build the Linux AArch64 preload shim with Clang and Alpine's linker.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
GUEST_ROOT=${1:-"$ROOT/assets/eom-alpine"}
OUT=${2:-"$ROOT/build/mesa-x18"}
BIN=${ELFONMAC_BIN:-"$ROOT/build/ElfOnMac"}

if [ ! -f "$GUEST_ROOT/usr/include/dlfcn.h" ] || [ ! -x "$GUEST_ROOT/usr/bin/ld.bfd" ]; then
  echo "Install musl-dev and binutils in the Alpine ARM64 rootfs first." >&2
  exit 1
fi
mkdir -p "$OUT"
OUT=$(CDPATH= cd -- "$OUT" && pwd -P)
WORK=$(mktemp -d "$OUT/.build.XXXXXX")
trap 'rm -f "$WORK/shim.o" "$WORK/mesa_x18_shim.so"; rmdir "$WORK"' EXIT

xcrun clang -target aarch64-linux-musl -fPIC -ffreestanding -O2 \
  -isystem "$GUEST_ROOT/usr/include" \
  -c "$ROOT/src/lib/eom/bind/graphics/mesa_x18_shim.c" -o "$WORK/shim.o"
timeout -k 1 20 "$BIN" --root "$GUEST_ROOT" --bind "$WORK:/mnt/mesa-x18-build" \
  /usr/bin/ld.bfd -shared -z max-page-size=16384 \
  -o /mnt/mesa-x18-build/mesa_x18_shim.so /mnt/mesa-x18-build/shim.o
mv "$WORK/mesa_x18_shim.so" "$OUT/mesa_x18_shim.so"
printf '%s\n' "$OUT/mesa_x18_shim.so"
