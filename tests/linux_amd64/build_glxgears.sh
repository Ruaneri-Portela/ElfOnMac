#!/bin/sh
# Compila o glxgears Linux (ELF dinamico) contra os shims de modules/.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ZIG=${ZIG:-/opt/local/bin/zig}
OUT=${ELFONMAC_LIB_PATH:-/tmp/elfonmac_lib}

sh "$ROOT/modules/build.sh" >/dev/null

"$ZIG" cc -target x86_64-linux-musl -nostdlib -O0 -fno-builtin \
  -fno-sanitize=all -I "$ROOT/modules/include" \
  -L"$OUT" -Wl,-rpath,"$OUT" \
  -o /tmp/glxgears "$ROOT/tests/linux_amd64/glxgears_linux.c" \
  -lGL -lX11
file /tmp/glxgears
