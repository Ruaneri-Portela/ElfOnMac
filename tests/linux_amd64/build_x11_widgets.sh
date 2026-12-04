#!/bin/sh
# Compila a aplicacao Linux X11 com widgets (Form/Label/Buttons/Status).
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ZIG=${ZIG:-/opt/local/bin/zig}
"$ZIG" cc -target x86_64-linux-musl -nostdlib -static -O0 \
  -fno-builtin -fno-jump-tables -fno-sanitize=all \
  -o /tmp/x11_widgets "$ROOT/tests/linux_amd64/x11_widgets.c"
file /tmp/x11_widgets
