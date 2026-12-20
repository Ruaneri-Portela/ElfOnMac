#!/bin/sh
# Build the opt-in guest VA-API driver and the headless display shim.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
GUEST_ROOT=${1:-"$ROOT/assets/eom-alpine"}
OUT=${2:-"$ROOT/build/vaapi-shim"}
BIN=${ELFONMAC_BIN:-"$ROOT/build/ElfOnMac"}
VA_INCLUDE=${EOM_VA_INCLUDE:-"$GUEST_ROOT/usr/include"}

if [ -n "${EOM_TARGET:-}" ]; then
  TARGET=$EOM_TARGET
else
  case "$(uname -m)" in
    arm64) TARGET=aarch64-linux-musl ;;
    x86_64) TARGET=x86_64-linux-musl ;;
    *) echo "Unsupported host architecture." >&2; exit 1 ;;
  esac
fi

if [ ! -f "$VA_INCLUDE/va/va_backend.h" ] ||
   [ ! -f "$GUEST_ROOT/usr/include/stdlib.h" ] ||
   [ ! -x "$GUEST_ROOT/usr/bin/ld.bfd" ] ||
   [ ! -r "$GUEST_ROOT/usr/lib/libva.so.2" ]; then
  echo "This build needs Alpine libva-dev, musl-dev and binutils (or set EOM_VA_INCLUDE)." >&2
  exit 1
fi

mkdir -p "$OUT"
OUT=$(CDPATH= cd -- "$OUT" && pwd -P)
WORK=$(mktemp -d "$OUT/.build.XXXXXX")
trap 'rm -rf "$WORK"' EXIT

for name in vaapi_shim vaapi_drm_shim vaapi_h264 vaapi_hevc vaapi_vp9 vaapi_av1 vaapi_jpeg; do
  xcrun clang -target "$TARGET" -fPIC -ffreestanding -O2 -Wall -Wextra \
    -isystem "$GUEST_ROOT/usr/include" -isystem "$VA_INCLUDE" \
    -I "$ROOT/include" -I "$ROOT/src/lib/bind" \
    -c "$ROOT/src/lib/bind/$name.c" -o "$WORK/$name.o"
done

GUEST_WORK=/mnt/eom-vaapi-build
timeout -k 1 30 "$BIN" --root "$GUEST_ROOT" --bind "$WORK:$GUEST_WORK" \
  /usr/bin/ld.bfd -shared -z max-page-size=16384 \
  -o "$GUEST_WORK/elfonmac_drv_video.so" "$GUEST_WORK/vaapi_shim.o" \
  "$GUEST_WORK/vaapi_h264.o" "$GUEST_WORK/vaapi_hevc.o" "$GUEST_WORK/vaapi_vp9.o" \
  "$GUEST_WORK/vaapi_av1.o" "$GUEST_WORK/vaapi_jpeg.o"
timeout -k 1 30 "$BIN" --root "$GUEST_ROOT" --bind "$WORK:$GUEST_WORK" \
  /usr/bin/ld.bfd -shared -z max-page-size=16384 -soname libva-drm.so.2 \
  -o "$GUEST_WORK/libva-drm.so.2" "$GUEST_WORK/vaapi_drm_shim.o" /usr/lib/libva.so.2
mv "$WORK/elfonmac_drv_video.so" "$WORK/libva-drm.so.2" "$OUT/"
printf '%s\n' "$OUT"
