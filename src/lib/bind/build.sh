#!/bin/sh
# Compila os shims X11 e OpenGL como bibliotecas compartilhadas Linux x86-64.
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
BIND_DIR=$(cd "$(dirname "$0")" && pwd)
ZIG=${ZIG:-/opt/local/bin/zig}
OUT=${ELFONMAC_LIB_PATH:-/tmp/elfonmac_lib}
mkdir -p "$OUT"

"$ZIG" cc -target x86_64-linux-musl -nostdlib -shared -fPIC -I "$BIND_DIR" \
  -O0 -fno-builtin -fno-sanitize=all \
  -Wl,-soname,libGL.so.1 -o "$OUT/libGL.so.1" "$BIND_DIR/gl_shim.c"

"$ZIG" cc -target x86_64-linux-musl -nostdlib -shared -fPIC -I "$BIND_DIR" \
  -O0 -fno-builtin -fno-sanitize=all \
  -Wl,-soname,libX11.so.6 -o "$OUT/libX11.so.6" "$BIND_DIR/x11_shim.c"

"$ZIG" cc -target x86_64-linux-musl -nostdlib -shared -fPIC -I "$BIND_DIR" \
  -I "$ROOT/include" \
  -O0 -fno-builtin -fno-sanitize=all \
  -Wl,-soname,libopenal.so.1 -o "$OUT/libopenal.so.1" "$BIND_DIR/openal_shim.c"

ln -sf libGL.so.1 "$OUT/libGL.so"
ln -sf libX11.so.6 "$OUT/libX11.so"
ln -sf libopenal.so.1 "$OUT/libopenal.so"
file "$OUT/libGL.so.1" "$OUT/libX11.so.6" "$OUT/libopenal.so.1"
