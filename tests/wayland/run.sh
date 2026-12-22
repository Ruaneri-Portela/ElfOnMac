#!/bin/sh
# Run the Wayland probes through ElfOnMac --wayland.
# Cocoa-Way is reused when one of its sockets is already present; otherwise
# COCOA_WAY (default: /Applications/Cocoa-Way.app) is started for the run.
# GPU=1 adds --gpu so GLES2 renders through the Apple CGL/Metal shim.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH= cd -- "$here/../.." && pwd)
root=${ROOT:-"$repo/assets/eom-alpine"}
bin=${ELFONMAC:-"$repo/build/ElfOnMac"}
probe=${PROBE:-"$repo/build/wayland/wl_shm_probe"}
gles=${GLES_PROBE:-"$repo/build/wayland/gles2_probe"}
[ -x "$probe" ] && [ -x "$gles" ] || sh "$here/build.sh" >/dev/null

socket_dir=${COCOA_WAY_RUNTIME_DIR:-${TMPDIR:-/tmp}/cocoa-way}
have_socket() {
  for n in 0 1 2 3 4 5 6 7 8 9; do
    [ -S "$socket_dir/wayland-$n" ] && return 0
  done
  return 1
}
started=
if ! have_socket; then
  cocoa=${COCOA_WAY:-/Applications/Cocoa-Way.app/Contents/MacOS/cocoa-way}
  if [ -x "$cocoa" ]; then
    "$cocoa" >/dev/null 2>&1 &
    started=$!
    trap '[ -z "$started" ] || kill "$started" 2>/dev/null || true' EXIT INT TERM
    for _ in $(seq 1 100); do
      have_socket && break
      sleep 0.1
    done
  fi
fi
if ! have_socket; then
  echo "no Cocoa-Way Wayland socket in $socket_dir (start Cocoa-Way first)" >&2
  exit 2
fi

gpu=
[ "${GPU:-0}" = 1 ] && gpu=--gpu
"$bin" --root "$root" --wayland $gpu \
  --bind "$(dirname "$probe"):/tmp/eom-wl" /tmp/eom-wl/wl_shm_probe
"$bin" --root "$root" --wayland $gpu \
  --bind "$(dirname "$probe"):/tmp/eom-wl" /tmp/eom-wl/gles2_probe
if [ -x "$root/usr/bin/vkcube" ]; then
  "$bin" --root "$root" --wayland $gpu \
    --bind "$(dirname "$probe"):/tmp/eom-wl" /usr/bin/vkcube --wsi wayland --c 5
fi
