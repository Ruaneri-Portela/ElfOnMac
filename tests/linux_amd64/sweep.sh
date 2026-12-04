#!/bin/sh
# Executa cada applet do busybox com --help e registra os que falham.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BB="$ROOT/tests/linux_amd64/busybox-linux-x64"
LOADER=${LOADER:-$ROOT/build/ElfOnMac}
OUT=${1:-/tmp/sweep.out}
: > "$OUT"
ok=0; fail=0
while read -r applet; do
  [ -z "$applet" ] && continue
  res=$(perl -e 'alarm 30; exec @ARGV' "$LOADER" "$BB" "$applet" --help 2>&1)
  rc=$?
  # applets que exigem argumentos, retornam 1 por design ou sao scripts
  case "$applet" in
    '['|'[['|'false'|'true'|'test'|'expr'|'fatattr'|'fbset'|'fbsplash') ok=$((ok+1)); continue ;;
  esac
  if [ $rc -eq 0 ] || echo "$res" | grep -qi 'usage\|Usage\|-h\|Options\|BusyBox'; then
    ok=$((ok+1))
  else
    fail=$((fail+1))
    printf '%s :: rc=%s :: %s\n' "$applet" "$rc" "$(echo "$res" | head -1)" >> "$OUT.fail"
  fi
done < /tmp/applets.txt
echo "OK=$ok FAIL=$fail"
cat "$OUT.fail" 2>/dev/null | head -50
