#!/bin/sh
# Run the portable PrismLauncher build inside the Alpine guest root.
# The bundle ships its own glibc loader, so bind it as the guest ELF
# interpreter and use the bundle's shared libraries directly.
set -eu
cd "$(dirname "$0")/.."
root=assets/eom-alpine
bundle=${PRISM_BUNDLE:-assets/prism}

if [ ! -x "$bundle/shared/bin/prismlauncher" ]; then
  echo "PrismLauncher bundle not found in $bundle" >&2
  echo "Extract PrismLauncher-Linux-aarch64-Qt6-Portable-*.tar there first." >&2
  exit 2
fi

exec timeout -k 2 3600 ./build/ElfOnMac --root "$root" --net all --x11 \
  --bind "$PWD/$bundle:/opt/prism" \
  --bind "$PWD/$bundle/shared/lib/ld-linux-aarch64.so.1:/lib/ld-linux-aarch64.so.1" \
  /bin/sh -c '
    export LD_LIBRARY_PATH=/opt/prism/shared/lib:/opt/prism/shared/lib/home/runner/work/PrismLauncher/Qt/6.11.2/gcc_arm64/lib
    export QT_PLUGIN_PATH=/opt/prism/shared/lib/home/runner/work/PrismLauncher/Qt/6.11.2/gcc_arm64/plugins
    exec /opt/prism/shared/bin/prismlauncher -d /opt/prism "$@"
  ' prism "$@"
