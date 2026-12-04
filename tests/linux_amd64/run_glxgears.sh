#!/bin/sh
# Roda o glxgears Linux no XQuartz via ElfOnMac.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
[ -x /tmp/glxgears ] || sh "$ROOT/tests/linux_amd64/build_glxgears.sh" >/dev/null

if [ ! -S /tmp/.X11-unix/X0 ]; then
  /opt/local/bin/Xquartz :0 -ac -nolisten tcp -noreset >/tmp/elfonmac_x.log 2>&1 &
  SRV=$!
  trap 'kill $SRV 2>/dev/null || true' EXIT INT TERM
  for i in $(seq 1 20); do
    [ -S /tmp/.X11-unix/X0 ] && break
    sleep 1
  done
fi

DISPLAY=:0 ELFONMAC_LIB_PATH=${ELFONMAC_LIB_PATH:-/tmp/elfonmac_lib} \
  "$ROOT/build/ElfOnMac" /tmp/glxgears
