#!/bin/sh
# Compila o busybox 1.36.1 como binario Linux x86-64 real (musl estatico)
# usando o cross toolchain do MacPorts (zig + binutils).
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SRC="$ROOT/.cache/busybox-1.36.1"
OUT="$ROOT/tests/linux_amd64/busybox-linux-x64"

if [ ! -d "$SRC" ]; then
  echo "execute: curl -o .cache/busybox-src.tar.bz2 https://busybox.net/downloads/busybox-1.36.1.tar.bz2"
  echo "         tar -xjf .cache/busybox-src.tar.bz2 -C .cache"
  exit 1
fi

cd "$SRC"
# CONFIG_TC usa defines removidos nos headers musl atuais
sed -i '' 's/^CONFIG_TC=y/# CONFIG_TC is not set/' .config 2>/dev/null || true
gmake oldconfig >/dev/null 2>&1
# lld nao aceita --warn-common / -Map; nao consumir a aspa final do INFO_OPTS
sed -i '' 's/-Wl,--warn-common//g; s/ -Wl,--verbose//g; s/-Wl,-Map,[^ "]*//g' scripts/trylink

gmake -j8 \
  CC="/opt/local/bin/zig cc -target x86_64-linux-musl" \
  AR=x86_64-linux-ar \
  STRIP=x86_64-linux-strip \
  CFLAGS="-O2 -fPIC" \
  LDFLAGS="-static-pie" >/dev/null

cp busybox "$OUT"
echo "gerado: $OUT"
