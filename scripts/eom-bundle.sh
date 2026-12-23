#!/bin/sh
# Build the eom runtime bundle with its shared X server (eomxserver), guest
# graphics modules and the host MoltenVK /
# guest Mesa staging trees.
#
# Usage: sh scripts/eom-bundle.sh [OUT.app]
# Env:   EOM_XSERVER     path to eomxserver (default: tools/macxserver-eom
#                        checkout's release build)
#        EOM_BUNDLE_MESA 0 to skip the guest Mesa staging tree (default 1)
#        EOM_BUNDLE_LLVM 1 to include Mesa's 169 MB libLLVM (default 0)
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$ROOT/dist/eom.app}
BUILD="$ROOT/build"
ROOTFS="$ROOT/assets/eom-alpine"
XSERVER=${EOM_XSERVER:-$ROOT/tools/macxserver-eom/MacXServer/.build/release/eomxserver}

case "$OUT" in
  *.app) ;;
  *) echo "output must be an .app bundle path: $OUT" >&2; exit 2 ;;
esac

[ -x "$BUILD/eom" ] || { echo "missing $BUILD/eom (build first)" >&2; exit 1; }
[ -x "$XSERVER" ] || { echo "missing eomxserver at $XSERVER (run tools/macxserver-eom/build.sh)" >&2; exit 1; }

cmake --build "$BUILD" --target modules

case $(uname -m) in
  arm64) ISA=aarch64 ;;
  *)     ISA=x86_64 ;;
esac

OUT_PARENT=$(dirname "$OUT")
mkdir -p "$OUT_PARENT"
OUT_PARENT=$(CDPATH= cd -- "$OUT_PARENT" && pwd -P)
OUT_NAME=$(basename "$OUT")
case "$OUT_NAME" in
  ""|.|..) echo "invalid bundle output path: $OUT" >&2; exit 2 ;;
esac
OUT="$OUT_PARENT/$OUT_NAME"
if [ "$OUT" = / ] || [ "$OUT" = "$ROOT" ] ||
   { [ -n "${HOME:-}" ] && [ "$OUT" = "$HOME" ]; }; then
  echo "refusing to replace unsafe output path: $OUT" >&2
  exit 2
fi

[ -d "$BUILD/modules/gpu" ] || {
  echo "missing guest modules at $BUILD/modules/gpu" >&2
  exit 1
}

CONTENTS="$OUT/Contents"
MACOS="$CONTENTS/MacOS"
LIBDIR="$MACOS/lib"
FRAMEWORKS="$CONTENTS/Frameworks"
RESOURCES="$CONTENTS/Resources"
MODULES="$RESOURCES/modules/$ISA"

rm -rf "$OUT"
mkdir -p "$MACOS" "$LIBDIR" "$FRAMEWORKS" "$MODULES/gpu" "$MODULES/va"

# --- launcher + X server -----------------------------------------------------
# The bundle's executable is `eom`.
cp -f "$BUILD/eom" "$MACOS/eom"
chmod u+w "$MACOS/eom"
cp -f "$XSERVER" "$MACOS/eomxserver"
chmod u+w "$MACOS/eomxserver"

# --- guest graphics modules -------------------------------------------------
cp -Rf "$BUILD/modules/gpu/." "$MODULES/gpu/"
if [ -d "$BUILD/modules/va" ]; then
  cp -Rf "$BUILD/modules/va/." "$MODULES/va/"
fi

# --- host dylibs (X11, capstone, ...) ---------------------------------------
# Recursively copy non-system dependencies into Contents/MacOS/lib, then
# rewrite every install name to @loader_path so the bundle is relocatable.
copy_dylib() {
  src=$1
  [ -e "$src" ] || { echo "missing dependency: $src" >&2; return 1; }
  dst="$LIBDIR/$(basename "$src")"
  [ -e "$dst" ] && return 0
  cp -f "$src" "$dst"
  chmod u+w "$dst"
  for dep in $(otool -L "$dst" 2>/dev/null | awk 'NR > 1 { print $1 }'); do
    case $dep in
      /opt/*|/usr/local/*) copy_dylib "$dep" ;;
      @rpath/*|@loader_path/lib/*)
        base=${dep##*/}
        copy_dylib "$BUILD/lib/$base"
        ;;
    esac
  done
}

for dep in $(otool -L "$MACOS/eom" | awk 'NR > 1 { print $1 }'); do
  case $dep in
    /opt/*|/usr/local/*) copy_dylib "$dep" ;;
    @rpath/*|@loader_path/lib/*)
      base=${dep##*/}
      copy_dylib "$BUILD/lib/$base"
      ;;
  esac
done

for dylib in "$LIBDIR"/*.dylib; do
  [ -e "$dylib" ] || continue
  install_name_tool -id "@loader_path/$(basename "$dylib")" "$dylib"
  for dep in $(otool -L "$dylib" 2>/dev/null | awk 'NR > 1 { print $1 }'); do
    case $dep in
      /opt/*|/usr/local/*)
        install_name_tool -change "$dep" "@loader_path/$(basename "$dep")" "$dylib"
        ;;
    esac
  done
done

for dep in $(otool -L "$MACOS/eom" | awk 'NR > 1 { print $1 }'); do
  case $dep in
    /opt/*|/usr/local/*)
      install_name_tool -change "$dep" "@loader_path/lib/$(basename "$dep")" "$MACOS/eom"
      ;;
  esac
done

# --- MoltenVK ---------------------------------------------------------------
MVK=""
for candidate in \
  "${ELFONMAC_VULKAN_LIBRARY:-}" \
  /opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib \
  /usr/local/opt/molten-vk/lib/libMoltenVK.dylib \
  /opt/local/lib/libMoltenVK.dylib; do
  if [ -n "$candidate" ] && [ -e "$candidate" ]; then
    MVK=$candidate
    break
  fi
done
if [ -n "$MVK" ]; then
  cp -f "$MVK" "$FRAMEWORKS/libMoltenVK.dylib"
  chmod u+w "$FRAMEWORKS/libMoltenVK.dylib"
  install_name_tool -id "@loader_path/../Frameworks/libMoltenVK.dylib" \
    "$FRAMEWORKS/libMoltenVK.dylib" 2>/dev/null || true
  echo "MoltenVK: $MVK"
else
  echo "MoltenVK: not found (set ELFONMAC_VULKAN_LIBRARY to bundle it)"
fi

# --- guest Mesa staging -----------------------------------------------------
# These are Linux ELF libraries for the guest, kept separate from the EOM
# shims so either stack can be selected at run time. LLVM is optional because
# it dominates the bundle size.
if [ "${EOM_BUNDLE_MESA:-1}" != 0 ] && [ -d "$ROOTFS/usr/lib" ]; then
  MESA="$RESOURCES/guest-mesa"
  mkdir -p "$MESA/lib" "$MESA/share/vulkan/icd.d"
  copy_guest_lib() {
    name=$1
    src=$(find "$ROOTFS/usr/lib" -maxdepth 1 -name "$name" 2>/dev/null | head -1)
    if [ -n "$src" ]; then cp -Lf "$src" "$MESA/lib/$name"; fi
  }
  for name in libGL.so.1 libEGL.so.1 libGLESv2.so.2 libglapi.so.0 \
              libgbm.so.1 libvulkan.so.1 libdrm.so.2 libxshmfence.so.1; do
    copy_guest_lib "$name"
  done
  if [ -d "$ROOTFS/usr/lib/dri" ]; then
    cp -Rf "$ROOTFS/usr/lib/dri" "$MESA/lib/dri"
  fi
  for icd in "$ROOTFS"/usr/share/vulkan/icd.d/*.json; do
    [ -e "$icd" ] || continue
    cp -f "$icd" "$MESA/share/vulkan/icd.d/"
  done
  for driver in "$ROOTFS"/usr/lib/libvulkan_lvp.so "$ROOTFS"/usr/lib/libvk_swiftshader.so; do
    if [ -e "$driver" ]; then cp -Lf "$driver" "$MESA/lib/"; fi
  done
  # KosmicKrisp is not shipped in the current Alpine rootfs; pick it up if a
  # future rootfs provides it.
  for driver in "$ROOTFS"/usr/lib/libvulkan_kosmic*.so; do
    if [ -e "$driver" ]; then cp -Lf "$driver" "$MESA/lib/"; fi
  done
  if [ "${EOM_BUNDLE_LLVM:-0}" = 1 ]; then
    for llvm in "$ROOTFS"/usr/lib/libLLVM.so.*; do
      if [ -e "$llvm" ]; then cp -Lf "$llvm" "$MESA/lib/"; fi
    done
  fi
fi

# --- Info.plist -------------------------------------------------------------
cat > "$CONTENTS/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>eom</string>
  <key>CFBundleIdentifier</key><string>com.elfonmac.eom</string>
  <key>CFBundleName</key><string>eom</string>
  <key>CFBundleDisplayName</key><string>eom</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>LSMinimumSystemVersion</key><string>14.0</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSPrincipalClass</key><string>NSApplication</string>
</dict>
</plist>
PLIST

# --- manifest --------------------------------------------------------------
# Written before signing: anything added to the bundle afterwards breaks the
# code signature seal.
{
  echo "eom bundle: $(basename "$OUT")"
  echo "launcher:   Contents/MacOS/eom"
  echo "xserver:    Contents/MacOS/eomxserver"
  echo "host libs:  $(ls "$LIBDIR" | wc -l | tr -d ' ')"
  echo "modules:    $ISA gpu=$(ls "$MODULES/gpu" | wc -l | tr -d ' ') va=$(ls "$MODULES/va" | wc -l | tr -d ' ')"
  if [ -d "$RESOURCES/guest-mesa" ]; then
    echo "guest mesa: $(du -sh "$RESOURCES/guest-mesa" | awk '{print $1}')"
  fi
} | tee "$CONTENTS/Resources/MANIFEST.txt"

# --- sign ------------------------------------------------------------------
# Ad-hoc signature for local use; a distribution build must sign with the
# real identity afterwards (which invalidates nothing else in the layout).
# Keep the launcher's entitlements (HVF / JIT); eomxserver needs none.
codesign --force --sign - --entitlements "$ROOT/cmake/entitlements.plist" \
  "$MACOS/eom"
codesign --force --sign - "$MACOS/eomxserver"
for dylib in "$LIBDIR"/*.dylib "$FRAMEWORKS"/*.dylib; do
  [ -e "$dylib" ] || continue
  codesign --force --sign - "$dylib"
done
# Bundle signature carries the launcher entitlements: signing the bundle
# without them would overwrite the executable's HVF/x18 entitlements.
codesign --force --sign - --entitlements "$ROOT/cmake/entitlements.plist" \
  "$OUT"

echo "bundle: $OUT"
