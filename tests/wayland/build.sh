#!/bin/sh
# Cross-compile the Wayland wl_shm probe for the Alpine guest root.
# Requires zig (or CC) and assets/eom-alpine.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH= cd -- "$here/../.." && pwd)
root=${ROOT:-"$repo/assets/eom-alpine"}
out=${OUT:-"$repo/build/wayland"}
mkdir -p "$out"
CC=${CC:-zig cc -target aarch64-linux-musl}
# shellcheck disable=SC2086
$CC -O1 -o "$out/wl_shm_probe" \
  "$here/wl_shm_probe.c" "$here/xdg-shell-protocol.c" \
  -I"$here" -I"$root/usr/include" -L"$root/usr/lib" -lwayland-client
# shellcheck disable=SC2086
$CC -O1 -o "$out/gles2_probe" \
  "$here/gles2_probe.c" "$here/xdg-shell-protocol.c" \
  -I"$here" -I"$root/usr/include" -L"$root/usr/lib" \
  -lwayland-client -lwayland-egl -lEGL -lGLESv2
printf '%s\n' "$out/wl_shm_probe" "$out/gles2_probe"
