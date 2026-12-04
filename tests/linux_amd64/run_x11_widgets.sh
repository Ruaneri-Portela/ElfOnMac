#!/bin/sh
# Sobe o XQuartz (:0, -ac) e roda a aplicacao Linux com widgets X11.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
APP=/tmp/x11_widgets

[ -x "$APP" ] || "$ROOT/tests/linux_amd64/build_x11_widgets.sh" >/dev/null

X=/opt/local/bin/Xquartz
if [ ! -x "$X" ]; then
  echo "instale o servidor X: sudo port install xorg-server" >&2
  exit 1
fi

if [ ! -S /tmp/.X11-unix/X0 ]; then
  "$X" :0 -ac -nolisten tcp -noreset >/tmp/elfonmac_x.log 2>&1 &
  SRV=$!
  trap 'kill $SRV 2>/dev/null || true' EXIT INT TERM
  for i in $(seq 1 20); do
    [ -S /tmp/.X11-unix/X0 ] && break
    sleep 1
  done
fi

"$ROOT/build/ElfOnMac" "$APP"
