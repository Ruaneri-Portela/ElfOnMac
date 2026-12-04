#!/bin/sh
# Compila a aplicacao X11 Linux nativa (protocolo X11 cru, sem libX11).
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ZIG=${ZIG:-/opt/local/bin/zig}
"$ZIG" cc -target x86_64-linux-musl -nostdlib -static -O2 \
  -fno-builtin -fno-sanitize=all \
  -o /tmp/x11_window "$ROOT/tests/linux_amd64/x11_window.c"
file /tmp/x11_window
