#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/build/network-policy-e2e"}
ZIG=${ZIG:-/opt/local/bin/zig}
LOADER=${ELFONMAC_LOADER:-"$ROOT/build/ElfOnMac"}
BACKEND_ARG=
if [ -n "${ELFONMAC_BACKEND:-}" ]; then
  BACKEND_ARG="--backend=$ELFONMAC_BACKEND"
fi

if [ ! -x "$LOADER" ]; then
  echo "ElfOnMac launcher not found: $LOADER (set ELFONMAC_LOADER)" >&2
  exit 2
fi

if [ -z "${EOM_NETWORK_POLICY_GUEST:-}" ]; then
  case "$(uname -m)" in
    arm64|aarch64) TARGET=aarch64-linux-musl ;;
    x86_64|amd64) TARGET=x86_64-linux-musl ;;
    *) echo "unsupported host ISA: $(uname -m)" >&2; exit 2 ;;
  esac
  if [ ! -x "$ZIG" ]; then
    ZIG=$(command -v zig) || {
      echo "zig is required (set ZIG or EOM_NETWORK_POLICY_GUEST)" >&2
      exit 2
    }
  fi
  mkdir -p "$OUT"
  EOM_NETWORK_POLICY_GUEST="$OUT/network-policy.elf"
  "$ZIG" cc -target "$TARGET" -static -O2 \
    -o "$EOM_NETWORK_POLICY_GUEST" "$ROOT/tests/network_policy_linux.c"
fi
if [ ! -f "$EOM_NETWORK_POLICY_GUEST" ]; then
  echo "Network policy guest not found: $EOM_NETWORK_POLICY_GUEST" >&2
  exit 2
fi

python3 "$ROOT/scripts/supervise.py" --wall-seconds 15 -- \
  "$LOADER" $BACKEND_ARG --net none "$EOM_NETWORK_POLICY_GUEST" none

host_ip=$(ifconfig -a | awk '
  $1 == "inet" && $2 != "127.0.0.1" && $2 != "0.0.0.0" { print $2; exit }
')
if [ -z "$host_ip" ]; then
  echo "no non-loopback IPv4 address available for the exclusion test" >&2
  exit 2
fi
host_ipv6=$(ifconfig -a | awk '
  /^[A-Za-z0-9]/ { iface=$1; sub(/:$/, "", iface) }
  $1 == "inet6" && iface != "lo0" {
    address=$2
    sub(/%.*/, "", address)
    if (address != "::1") { print address; exit }
  }
')
if [ -z "$host_ipv6" ]; then
  echo "no non-loopback IPv6 address available for the exclusion test" >&2
  exit 2
fi
python3 "$ROOT/scripts/supervise.py" --wall-seconds 15 -- \
  "$LOADER" $BACKEND_ARG --net lo "$EOM_NETWORK_POLICY_GUEST" loopback "$host_ip" "$host_ipv6"
