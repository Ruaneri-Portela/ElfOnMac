#!/bin/sh
# Build per-ISA launchers and merge them into a universal macOS app bundle.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/dist/ElfOnDarwin.app"}
ARM_PREFIX=${EOM_ARM64_PREFIX:-}
X86_PREFIX=${EOM_X86_64_PREFIX:-}
ARM_BUILD=${EOM_ARM64_BUILD_DIR:-"$ROOT/build-universal-arm64"}
X86_BUILD=${EOM_X86_64_BUILD_DIR:-"$ROOT/build-universal-x86_64"}

for tool in cmake lipo otool; do
  command -v "$tool" >/dev/null 2>&1 || {
    echo "Required tool not found: $tool" >&2
    exit 2
  }
done

validate_prefix() {
  arch=$1
  prefix=$2
  for path in \
    "$prefix/include/X11/Xlib.h" \
    "$prefix/include/X11/X.h" \
    "$prefix/include/capstone/capstone.h" \
    "$prefix/lib/libX11.dylib" \
    "$prefix/lib/libcapstone.dylib"; do
    if [ ! -e "$path" ]; then
      echo "Missing $arch dependency: $path" >&2
      return 1
    fi
  done
  for dylib in "$prefix/lib/libX11.dylib" "$prefix/lib/libcapstone.dylib"; do
    if ! lipo -verify_arch "$arch" "$dylib" >/dev/null 2>&1; then
      echo "Dependency lacks $arch slice: $dylib" >&2
      lipo -info "$dylib" >&2 || true
      return 1
    fi
  done
}

STAGE=$(mktemp -d "${TMPDIR:-/tmp}/eom-universal.XXXXXX")
trap 'rm -rf "$STAGE"' EXIT HUP INT TERM
APP="$STAGE/ElfOnDarwin.app"
MACOS="$APP/Contents/MacOS"
mkdir -p "$MACOS/lib"

if [ -n "${EOM_ARM64_BUILD_DIR:-}" ] || [ -n "${EOM_X86_64_BUILD_DIR:-}" ]; then
  if [ -z "${EOM_ARM64_BUILD_DIR:-}" ] || [ -z "${EOM_X86_64_BUILD_DIR:-}" ]; then
    echo "Set both EOM_ARM64_BUILD_DIR and EOM_X86_64_BUILD_DIR for prebuilt slices." >&2
    exit 2
  fi
  for item in "$ARM_BUILD/ElfOnMac" "$X86_BUILD/ElfOnMac"; do
    if [ ! -x "$item" ]; then
      echo "Missing executable build slice: $item" >&2
      exit 1
    fi
  done
else
  if [ -z "$ARM_PREFIX" ] || [ -z "$X86_PREFIX" ]; then
    echo "Set dependency prefixes or both EOM_ARM64_BUILD_DIR and EOM_X86_64_BUILD_DIR." >&2
    exit 2
  fi

  validate_prefix arm64 "$ARM_PREFIX"
  validate_prefix x86_64 "$X86_PREFIX"

  build_arch() {
    arch=$1
    prefix=$2
    dir=$3
    cmake -S "$ROOT" -B "$dir" \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_OSX_ARCHITECTURES="$arch" \
      -DCMAKE_PREFIX_PATH="$prefix" \
      -DX11_INCLUDE_DIR="$prefix/include" \
      -DX11_PROTO_INCLUDE_DIR="$prefix/include" \
      -DX11_LIBRARY="$prefix/lib/libX11.dylib" \
      -DEOM_ENABLE_HVF=OFF
    cmake --build "$dir" --parallel
  }

  build_arch arm64 "$ARM_PREFIX" "$ARM_BUILD"
  build_arch x86_64 "$X86_PREFIX" "$X86_BUILD"
fi

for arch in arm64 x86_64; do
  case "$arch" in
    arm64) bin="$ARM_BUILD/ElfOnMac" ;;
    x86_64) bin="$X86_BUILD/ElfOnMac" ;;
  esac
  if ! lipo -verify_arch "$arch" "$bin" >/dev/null 2>&1; then
    echo "Executable does not contain expected $arch slice: $bin" >&2
    exit 1
  fi
done
lipo -create "$ARM_BUILD/ElfOnMac" "$X86_BUILD/ElfOnMac" \
  -output "$MACOS/ElfOnMac"

# Merge each bundled dylib; reject dependency sets that differ by architecture.
for arm_lib in "$ARM_BUILD"/lib/*.dylib; do
  [ -e "$arm_lib" ] || continue
  name=$(basename "$arm_lib")
  intel_lib="$X86_BUILD/lib/$name"
  [ -e "$intel_lib" ] || {
    echo "Missing x86_64 dependency: $name" >&2
    exit 1
  }
  lipo -verify_arch arm64 "$arm_lib" >/dev/null 2>&1 || {
    echo "Dependency lacks arm64 slice: $arm_lib" >&2
    exit 1
  }
  lipo -verify_arch x86_64 "$intel_lib" >/dev/null 2>&1 || {
    echo "Dependency lacks x86_64 slice: $intel_lib" >&2
    exit 1
  }
  lipo -create "$arm_lib" "$intel_lib" -output "$MACOS/lib/$name"
done
for intel_lib in "$X86_BUILD"/lib/*.dylib; do
  [ -e "$intel_lib" ] || continue
  [ -e "$MACOS/lib/$(basename "$intel_lib")" ] || {
    echo "Missing arm64 dependency: $(basename "$intel_lib")" >&2
    exit 1
  }
done

if [ -e "$OUT" ]; then
  echo "Output already exists: $OUT" >&2
  exit 1
fi
mkdir -p "$(dirname "$OUT")"
cat > "$APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>ElfOnMac</string>
  <key>CFBundleIdentifier</key><string>org.elfondarwin.runtime</string>
  <key>CFBundleName</key><string>ElfOnDarwin</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleVersion</key><string>0.2.0</string>
  <key>LSMinimumSystemVersion</key><string>12.0</string>
</dict>
</plist>
PLIST
ditto "$APP" "$OUT"
for lib in "$OUT"/Contents/MacOS/lib/*.dylib; do
  [ -e "$lib" ] && codesign --force --sign - "$lib"
done
codesign --force --deep --sign - "$OUT"

echo "Universal app bundle: $OUT"
file "$OUT/Contents/MacOS/ElfOnMac"
otool -L "$OUT/Contents/MacOS/ElfOnMac"
