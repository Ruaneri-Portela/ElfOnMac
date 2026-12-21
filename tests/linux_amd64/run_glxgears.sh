#!/bin/sh
# Roda o glxgears Linux no XQuartz via ElfOnMac, com limite de tempo.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BIN=${ELFONMAC_BIN:-"$ROOT/build/ElfOnMac"}
WALL_SECONDS=${EOM_GLX_WALL_SECONDS:-20}
XQUARTZ=${EOM_XQUARTZ_BIN:-/opt/local/bin/Xquartz}
XDPYINFO=${EOM_XDPYINFO_BIN:-/opt/local/bin/xdpyinfo}
ROOTFS=${EOM_GUEST_ROOT:-}
if [ -n "$ROOTFS" ]; then
  ROOTFS=$(cd "$ROOTFS" && pwd)
  GUEST_APP=${EOM_GUEST_APP:-/usr/bin/glxgears}
else
  [ -x /tmp/glxgears ] || sh "$ROOT/tests/linux_amd64/build_glxgears.sh" >/dev/null
fi

if [ ! -S /tmp/.X11-unix/X0 ]; then
  nohup "$XQUARTZ" :0 -ac -nolisten tcp -noreset \
    >/tmp/elfonmac_x.log 2>&1 </dev/null &
  SRV=$!
  trap 'kill $SRV 2>/dev/null || true' EXIT INT TERM
fi

ready=0
for i in $(seq 1 20); do
  if "$XDPYINFO" -display :0 >/dev/null 2>&1; then
    ready=1
    break
  fi
  sleep 1
done
if [ "$ready" -ne 1 ]; then
  echo "XQuartz :0 did not become ready" >&2
  [ ! -e /tmp/elfonmac_x.log ] || tail -40 /tmp/elfonmac_x.log >&2
  exit 1
fi

if [ -n "$ROOTFS" ]; then
  set -- "$BIN" --root "$ROOTFS" "$GUEST_APP"
else
  set -- "$BIN" /tmp/glxgears
fi
DISPLAY=:0 ELFONMAC_LIB_PATH=${ELFONMAC_LIB_PATH:-"$ROOT/build/modules/gpu"} \
  python3 "$ROOT/scripts/supervise.py" --wall-seconds "$WALL_SECONDS" -- \
  "$@"
