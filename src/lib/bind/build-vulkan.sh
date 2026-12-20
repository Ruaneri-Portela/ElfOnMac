#!/bin/sh
# Build a Linux ELF shim, not a Mach-O library or a Linux Vulkan ICD.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
case "${1:-$(uname -m)}" in
  arm64|aarch64) target=aarch64-linux-musl ;;
  x86_64|amd64) target=x86_64-linux-musl ;;
  *) echo "Unsupported guest architecture" >&2; exit 1 ;;
esac
ZIG=${ZIG:-zig}
OUT=${ELFONMAC_LIB_PATH:-/tmp/elfonmac_lib}
if [ -z "${VULKAN_HEADERS:-}" ]; then
  for dir in "${VULKAN_SDK:-/nonexistent}/include" /opt/homebrew/include /usr/local/include /opt/local/include /usr/include; do
    if [ -f "$dir/vulkan/vulkan.h" ]; then VULKAN_HEADERS=$dir; break; fi
  done
fi
if [ ! -f "${VULKAN_HEADERS:-/nonexistent}/vulkan/vulkan.h" ]; then
  echo "Set VULKAN_HEADERS to the Vulkan-Headers include directory" >&2
  exit 1
fi
mkdir -p "$OUT"
"$ZIG" cc -target "$target" -I "$VULKAN_HEADERS" -nostdlib -shared -fPIC \
  -O0 -fno-builtin -fno-stack-protector -fno-sanitize=all \
  -Wl,--hash-style=both -Wl,-Bsymbolic -Wl,-soname,libvulkan.so.1 \
  -o "$OUT/libvulkan.so.1" "$HERE/vulkan_shim.c"
ln -sf libvulkan.so.1 "$OUT/libvulkan.so"
file "$OUT/libvulkan.so.1"
