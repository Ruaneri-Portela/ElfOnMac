#!/bin/sh
# Run the OpenJ9 JRE shipped with the Prism portable tree inside the Alpine
# guest. The current ElfOnMac W^X/compressed-refs emulation limits require
# -Xint -Xnocompressedrefs.
set -eu
cd "$(dirname "$0")/.."
root=assets/eom-alpine
bundle=${PRISM_BUNDLE:-assets/prism}

if [ ! -x "$bundle/java-openj9/bin/java" ]; then
  echo "OpenJ9 JRE not found in $bundle/java-openj9" >&2
  exit 2
fi

exec timeout -k 2 3600 ./build/ElfOnMac --root "$root" \
  --bind "$PWD/$bundle:/opt/prism" \
  /bin/sh -c '
    L=/opt/prism/shared/lib
    Q=$L/home/runner/work/PrismLauncher/Qt/6.11.2/gcc_arm64/lib
    S=/opt/prism/java-openj9
    exec $L/ld-linux-aarch64.so.1 --library-path $S/lib:$S/lib/default:$S/lib/j9vm:$L:$Q \
      $S/bin/java -Xint -Xnocompressedrefs "$@"
  ' java "$@"
