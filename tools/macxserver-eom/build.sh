#!/bin/sh
# Build the ElfOnMac X server (eomxserver) from a pinned MacXServer checkout.
# Usage: sh tools/macxserver-eom/build.sh
# Environment: MACXSERVER_SRC (checkout dir), DEVELOPER_DIR (Xcode toolchain).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
src=${MACXSERVER_SRC:-"$here/MacXServer"}
patch="$here/patches/eom-xserver.patch"
rev=a8bae9f

if [ ! -d "$src/.git" ]; then
  git clone https://github.com/toddvernon/MacXServer.git "$src"
fi
git -C "$src" checkout "$rev"

if git -C "$src" apply --check "$patch" 2>/dev/null; then
  git -C "$src" apply "$patch"
  echo "applied $patch"
elif git -C "$src" apply --reverse --check "$patch" 2>/dev/null; then
  echo "patch already applied"
else
  echo "patch does not apply cleanly to $src (expected $rev)" >&2
  exit 1
fi

DEVELOPER_DIR=${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer} \
  swift build -c release --product eomxserver --package-path "$src"

echo "built: $src/.build/release/eomxserver"
