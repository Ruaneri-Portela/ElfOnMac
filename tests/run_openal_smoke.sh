#!/bin/sh
# Build and run the OpenAL shim smoke test under `ElfOnMac --gpu`.
# Requires the guest shims (`cmake --build build --target modules-gpu`) and a
# built ElfOnMac binary. Usage: tests/run_openal_smoke.sh [guest-rootfs] [out-dir]
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
GUEST_ROOT=${1:-"$ROOT/assets/eom-alpine"}
OUT=${2:-"$ROOT/build/openal-smoke"}
BIN=${ELFONMAC_BIN:-"$ROOT/build/ElfOnMac"}
SHIM_DIR=${ELFONMAC_LIB_PATH:-"$ROOT/build/modules/gpu"}

if [ ! -x "$BIN" ]; then
  echo "Build ElfOnMac first: $BIN not found." >&2
  exit 1
fi
if [ ! -f "$SHIM_DIR/libopenal.so.1" ]; then
  echo "Build the guest shims first: cmake --build build --target modules-gpu" >&2
  exit 1
fi
if [ ! -f "$GUEST_ROOT/usr/include/dlfcn.h" ]; then
  echo "Guest rootfs without musl-dev: $GUEST_ROOT" >&2
  exit 1
fi

mkdir -p "$OUT"
OUT=$(CDPATH= cd -- "$OUT" && pwd -P)
cp "$SHIM_DIR/libopenal.so.1" "$OUT/libopenal.so.1"

xcrun clang -target aarch64-linux-musl -O2 -ffreestanding \
  -isystem "$GUEST_ROOT/usr/include" \
  -c "$ROOT/tests/openal_smoke.c" -o "$OUT/openal_smoke.o"

timeout -k 1 30 "$BIN" --root "$GUEST_ROOT" --bind "$OUT:/mnt/eom-openal" \
  /usr/bin/ld.bfd -o /mnt/eom-openal/openal_smoke \
  -dynamic-linker /lib/ld-musl-aarch64.so.1 \
  /usr/lib/crt1.o /usr/lib/crti.o /mnt/eom-openal/openal_smoke.o \
  /mnt/eom-openal/libopenal.so.1 -lc /usr/lib/crtn.o

# --gpu puts the shim directory on the guest LD_LIBRARY_PATH.
ELFONMAC_LIB_PATH="$SHIM_DIR" timeout -k 1 60 "$BIN" --root "$GUEST_ROOT" --gpu \
  --bind "$OUT:/mnt/eom-openal" /mnt/eom-openal/openal_smoke
