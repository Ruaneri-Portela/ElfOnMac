#!/bin/sh
# Roda a aplicacao X11 Linux nativa no XQuartz (ou Xvfb) do MacPorts.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
APP=/tmp/x11_window

if [ ! -x "$APP" ]; then
  "$ROOT/tests/linux_amd64/build_x11.sh" >/dev/null
fi

# Escolhe o servidor: Xquartz (grafico) ou Xvfb (headless).
X=/opt/local/bin/Xquartz
[ -x "$X" ] || X=/opt/local/bin/Xvfb

if [ ! -x "$X" ]; then
  echo "servidor X nao encontrado: instale xorg-server (sudo port install xorg-server)" >&2
  exit 1
fi

cleanup() { kill "$SRV" 2>/dev/null || true; }
trap cleanup EXIT INT TERM

"$X" :0 -ac -nolisten tcp -noreset >/tmp/elfonmac_x.log 2>&1 &
SRV=$!
sleep 2

"$ROOT/build/ElfOnMac" "$APP"
