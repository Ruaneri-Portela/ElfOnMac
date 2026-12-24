#!/bin/sh
# Native macOS chroot(2) validation for --chroot-hard macos.
# Requires root: sudo sh tests/chroot_hard_privileged.sh
set -eu

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN=${ELFONMAC_BIN:-"$ROOT_DIR/build/eom"}
GUEST=${EOM_GUEST:-"$ROOT_DIR/assets/busybox.elf"}

if [ "$(id -u)" -ne 0 ]; then
  echo "requires root; run: sudo sh $0" >&2
  exit 2
fi
[ -n "${SUDO_UID:-}" ] && [ -n "${SUDO_GID:-}" ] || {
  echo "requires sudo with SUDO_UID/SUDO_GID; run: sudo sh $0" >&2
  exit 2
}
[ -x "$BIN" ] || { echo "launcher not found: $BIN" >&2; exit 2; }
[ -f "$GUEST" ] || { echo "guest not found: $GUEST" >&2; exit 2; }

ROOT_A=$(mktemp -d "${TMPDIR:-/tmp}/eom-chroot-a.XXXXXX")
ROOT_B=$(mktemp -d "${TMPDIR:-/tmp}/eom-chroot-b.XXXXXX")
LEADER=""
WRITER_OPEN=""

cleanup() {
  [ -n "$LEADER" ] && kill "$LEADER" 2>/dev/null && wait "$LEADER" 2>/dev/null || true
  [ -n "$WRITER_OPEN" ] && exec 9>&-
  rm -rf "$ROOT_A" "$ROOT_B"
}
trap cleanup EXIT HUP INT TERM

for root in "$ROOT_A" "$ROOT_B"; do
  mkdir -p "$root/tmp"
  cp "$GUEST" "$root/busybox.elf"
  chmod 755 "$root/busybox.elf"
done

echo "== macOS userland hidden inside the chroot"
listing=$("$BIN" --chroot-hard macos --root "$ROOT_A" /busybox.elf ls /)
printf '%s\n' "$listing"
printf '%s\n' "$listing" | grep -qx busybox.elf ||
  { echo "FAIL: rootfs content missing"; exit 1; }
for hidden in System Applications Users Library; do
  if printf '%s\n' "$listing" | grep -qx "$hidden"; then
    echo "FAIL: host /$hidden is visible after chroot"
    exit 1
  fi
done
echo "PASS: host userland hidden"

echo "== --no-root forwards the invoking sudo user"
uid=$("$BIN" --chroot-hard macos --root "$ROOT_A" --no-root /busybox.elf id -u)
gid=$("$BIN" --chroot-hard macos --root "$ROOT_A" --no-root /busybox.elf id -g)
[ "$uid" = "$SUDO_UID" ] ||
  { echo "FAIL: guest uid $uid != SUDO_UID $SUDO_UID"; exit 1; }
[ "$gid" = "$SUDO_GID" ] ||
  { echo "FAIL: guest gid $gid != SUDO_GID $SUDO_GID"; exit 1; }
echo "PASS: --no-root forwarded SUDO_UID=$uid SUDO_GID=$gid"

echo "== two launchers in the same chroot share the process view"
FIFO="$ROOT_A/tmp/stdin"
mkfifo "$FIFO"
rm -f "$ROOT_A/tmp/guest.pid"
"$BIN" --chroot-hard macos --root "$ROOT_A" /busybox.elf sh -c \
  'echo $$ > /tmp/guest.pid; read line' <"$FIFO" >/dev/null 2>&1 &
LEADER=$!
exec 9>"$FIFO"
WRITER_OPEN=1
tries=0
while [ ! -s "$ROOT_A/tmp/guest.pid" ] && [ "$tries" -lt 100 ]; do
  sleep 0.1
  tries=$((tries + 1))
done
[ -s "$ROOT_A/tmp/guest.pid" ] || { echo "FAIL: guest did not publish its PID"; exit 1; }
PID=$(cat "$ROOT_A/tmp/guest.pid")
echo "leader host PID $LEADER; guest \$\$ PID $PID"

comm=$("$BIN" --chroot-hard macos --root "$ROOT_A" /busybox.elf cat "/proc/$PID/comm")
echo "same root sees PID $PID: $comm"
[ -n "$comm" ] || { echo "FAIL: same-root process not visible"; exit 1; }

if "$BIN" --chroot-hard macos --root "$ROOT_B" /busybox.elf cat "/proc/$PID/comm" 2>/dev/null; then
  echo "FAIL: different root saw the process"
  exit 1
fi
echo "PASS: different root hides the process"

kill "$LEADER" 2>/dev/null || true
wait "$LEADER" 2>/dev/null || true
LEADER=""
exec 9>&-
WRITER_OPEN=""
echo "PASS: privileged native chroot validation"
