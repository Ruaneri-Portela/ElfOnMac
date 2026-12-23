#!/bin/sh
# Compila o glxgears.c do mesa/demos (JoakimSoderberg) como ELF Linux.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ZIG=${ZIG:-/opt/local/bin/zig}
OUT=${ELFONMAC_LIB_PATH:-"$ROOT/build/modules/gpu"}
cmake --build "$ROOT/build" --target modules-gpu >/dev/null
"$ZIG" cc -target x86_64-linux-musl -nostdlib -O0 -fno-builtin \
  -fno-sanitize=all -I "$ROOT/include/eom/bind/include" \
  -L"$OUT" -Wl,-rpath,"$OUT" \
  -o /tmp/glxgears_up "$ROOT/tests/linux_amd64/glxgears_upstream.c" \
  -lGL -lX11 2>/dev/null
file /tmp/glxgears_up
