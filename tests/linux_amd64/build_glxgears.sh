#!/bin/sh
# Compila o glxgears Linux (ELF dinamico) contra os shims de src/lib/eom/bind/.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ZIG=${ZIG:-/opt/local/bin/zig}
OUT=${ELFONMAC_LIB_PATH:-"$ROOT/build/modules/gpu"}

cmake --build "$ROOT/build" --target modules-gpu >/dev/null

"$ZIG" cc -target x86_64-linux-musl -nostdlib -O0 -fno-builtin \
  -fno-sanitize=all -I "$ROOT/include/eom/bind/include" \
  -L"$OUT" -Wl,-rpath,"$OUT" \
  -o /tmp/glxgears "$ROOT/tests/linux_amd64/glxgears_linux.c" \
  -lGL -lX11
file /tmp/glxgears
