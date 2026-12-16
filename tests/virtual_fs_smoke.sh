#!/bin/sh
# Smoke-check Linux pseudo-filesystems synthesized by ElfOnMac.
set -e

grep -q '^Linux version ' /proc/version
grep -q '^MemTotal:' /proc/meminfo
grep -q '^processor[[:space:]]*:' /proc/cpuinfo
grep -q '^Name:' /proc/self/status
test "$(awk '{print NF}' /proc/self/stat)" -eq 52
test -r /proc/self/mounts
grep -q '^Inter-' /proc/net/dev
grep -q '^Iface' /proc/net/route
test -r /proc/net/arp
test -r /proc/net/tcp
test -r /proc/net/tcp6
test -r /proc/net/udp
test -r /proc/net/udp6
test -r /proc/net/raw
test -r /proc/net/raw6
test -r /proc/modules
test -r /proc/diskstats
test -r /proc/sys/kernel/hostname
test "$(cat /proc/sys/kernel/ostype)" = Linux
grep -q '^6\.' /proc/sys/kernel/osrelease
test -n "$(cat /proc/sys/kernel/hostname)"

grep -q '^[0-9].*' /sys/devices/system/cpu/online
test -d /sys/class/net
test -r /sys/class/net/lo0/operstate
test "$(cat /sys/class/net/lo0/operstate)" = up
(cd /sys/class/net && test -d lo0 && test "$(cat lo0/operstate)" = up)
test -d /sys/bus/usb/devices

printf x > /dev/null
test -c /dev/null
test -e /dev/random
test -e /dev/urandom
test "$(dd if=/dev/zero bs=4 count=1 2>/dev/null | wc -c)" -eq 4
test "$(dd if=/dev/urandom bs=4 count=1 2>/dev/null | wc -c)" -eq 4
if printf x > /dev/full 2>/dev/null; then
    echo 'ERROR: /dev/full accepted a write' >&2
    exit 1
fi

echo 'virtual-fs-smoke: PASS'
