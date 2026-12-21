#!/bin/sh
# Build per-ISA launchers and merge them into a universal macOS app bundle.
#
# Default layout (the standardized builds):
#   build/      arm64   (native)
#   build-x64/  x86_64  (Rosetta on Apple Silicon)
#   dist/ElfOnDarwin.app
#
# Guest modules are bundled per ISA under Contents/MacOS/modules/<isa>/
# {gpu,va,libc}; the launcher picks the set matching its own architecture.
#
# Dependency handling:
#   - a dylib needed by both slices is merged into one universal file;
#   - a dylib needed by a single slice is kept as that thin slice (for
#     example Capstone, which the x86_64 slice links statically);
#   - missing slices are looked up in EOM_UNIVERSAL_LIB_DIRS
#     (default: /opt/X11/lib /opt/local/lib /opt/homebrew/lib /usr/local/lib).
#
# Environment:
#   EOM_ARM64_BUILD_DIR   arm64 build dir   (default: <root>/build)
#   EOM_X86_64_BUILD_DIR  x86_64 build dir  (default: <root>/build-x64)
#   EOM_UNIVERSAL_LIB_DIRS  extra dylib search dirs
#   EOM_CODESIGN_IDENTITY   codesign identity (default: ad-hoc "-")
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/dist/ElfOnDarwin.app"}
ARM_BUILD=${EOM_ARM64_BUILD_DIR:-"$ROOT/build"}
X86_BUILD=${EOM_X86_64_BUILD_DIR:-"$ROOT/build-x64"}
LIB_DIRS=${EOM_UNIVERSAL_LIB_DIRS:-"/opt/X11/lib /opt/local/lib /opt/homebrew/lib /usr/local/lib"}
IDENTITY=${EOM_CODESIGN_IDENTITY:--}

for tool in cmake lipo otool install_name_tool codesign; do
  command -v "$tool" >/dev/null 2>&1 || {
    echo "Required tool not found: $tool" >&2
    exit 2
  }
done

if [ ! -x "$ARM_BUILD/ElfOnMac" ]; then
  echo "Missing arm64 launcher in $ARM_BUILD (run the arm64 build first)" >&2
  exit 1
fi
if [ ! -x "$X86_BUILD/ElfOnMac" ]; then
  echo "Missing x86_64 launcher in $X86_BUILD (run the x86_64 build first)" >&2
  exit 1
fi

# Guest modules per ISA: modules/<isa>/{gpu,va,libc} in the bundle. Build them
# when the per-ISA tree does not have them yet (the x86_64 build runs under
# Rosetta on Apple Silicon; on Intel the arm64 modules cannot be built).
for pair in "arm64 $ARM_BUILD" "x86_64 $X86_BUILD"; do
  set -- $pair
  cmake --build "$2" --target modules >/dev/null 2>&1 ||
    echo "Warning: could not build guest modules in $2" >&2
done

STAGE=$(mktemp -d "${TMPDIR:-/tmp}/eom-universal.XXXXXX")
trap 'rm -rf "$STAGE"' EXIT HUP INT TERM
WORK="$STAGE/work"
APP="$STAGE/ElfOnDarwin.app"
MACOS="$APP/Contents/MacOS"
RESOURCES="$APP/Contents/Resources"
mkdir -p "$MACOS/lib" "$RESOURCES" "$WORK"

# Copy one ISA's guest modules into Resources (not MacOS: codesign treats
# executable files there as nested code), without the .obj dirs.
copy_modules() { # build-dir isa
  [ -d "$1/modules" ] || {
    echo "Missing guest modules in $1/modules (build the 'modules' target)" >&2
    return 0
  }
  for m in gpu va libc; do
    [ -d "$1/modules/$m" ] || continue
    dest="$RESOURCES/modules/$2/$m"
    mkdir -p "$dest"
    for f in "$1/modules/$m"/*; do
      [ -e "$f" ] || [ -L "$f" ] || continue
      cp -R "$f" "$dest/"
    done
  done
}
copy_modules "$ARM_BUILD" aarch64
copy_modules "$X86_BUILD" x86_64

have_arch() { lipo -verify_arch "$1" "$2" >/dev/null 2>&1; }

# Copy the requested slice, or the file itself when it is already thin.
extract_slice() { # src arch out
  rm -f "$3"
  lipo "$1" -thin "$2" -output "$3" 2>/dev/null || cp "$1" "$3"
}

# Every dependency we must ship, as "name arch" pairs.
NEED="$WORK/need"
: > "$NEED"

add_needed() { # name arch
  grep -qx "$1 $2" "$NEED" 2>/dev/null || echo "$1 $2" >> "$NEED"
}

is_system() {
  case "$1" in
    /usr/lib/*|/System/*) return 0 ;;
  esac
  return 1
}

# Collect the non-system dependencies of one slice of a Mach-O file.
enqueue_deps() { # file arch
  f=$1; a=$2
  otool -arch "$a" -L "$f" 2>/dev/null | awk 'NR>1 {print $1}' | while read -r dep; do
    [ -n "$dep" ] || continue
    is_system "$dep" && continue
    add_needed "$(basename "$dep")" "$a"
  done
}

# Assemble the merged executable, keeping one thin copy per slice.
EXE_ARM="$WORK/ElfOnMac.arm64"
EXE_X86="$WORK/ElfOnMac.x86_64"
extract_slice "$ARM_BUILD/ElfOnMac" arm64 "$EXE_ARM"
extract_slice "$X86_BUILD/ElfOnMac" x86_64 "$EXE_X86"
enqueue_deps "$EXE_ARM" arm64
enqueue_deps "$EXE_X86" x86_64

# Find a source containing the requested slice of a dylib.
find_source() { # name arch
  for dir in "$ARM_BUILD/lib" "$X86_BUILD/lib" $LIB_DIRS; do
    cand="$dir/$1"
    [ -e "$cand" ] || continue
    have_arch "$2" "$cand" && { echo "$cand"; return 0; }
  done
  return 1
}

# Process the queue until every requested slice exists.
while :; do
  pending=""
  while read -r name arch; do
    out="$MACOS/lib/$name"
    if [ ! -e "$out" ] || ! have_arch "$arch" "$out"; then
      pending=$name
      break
    fi
  done < "$NEED"
  [ -n "$pending" ] || break
  name=$pending
  out="$MACOS/lib/$name"
  tmps=""
  for a in arm64 x86_64; do
    grep -qx "$name $a" "$NEED" 2>/dev/null || continue
    src=$(find_source "$name" "$a") || {
      echo "Missing $a slice of $name (searched build/lib and $LIB_DIRS)" >&2
      exit 1
    }
    extract_slice "$src" "$a" "$WORK/$name.$a"
    tmps="$tmps $WORK/$name.$a"
  done
  # shellcheck disable=SC2086
  set -- $tmps
  if [ $# -eq 1 ]; then cp "$1" "$out"; else lipo -create "$@" -output "$out"; fi
  chmod u+w "$out"
  for a in $(awk -v n="$name" '$1==n {print $2}' "$NEED"); do
    enqueue_deps "$out" "$a"
  done
done

# Rewrite install names per slice: bundled deps become @loader_path-relative.
fix_names() { # fat file id-mode(1=set id)
  f=$1; setid=$2
  rm -f "$WORK"/fix.*.keep
  for a in arm64 x86_64; do
    have_arch "$a" "$f" || continue
    thin="$WORK/fix.$a"
    extract_slice "$f" "$a" "$thin"
    chmod u+w "$thin"
    if [ "$setid" = 1 ]; then
      install_name_tool -id "@loader_path/$(basename "$f")" "$thin" 2>/dev/null || true
    fi
    otool -L "$thin" | awk 'NR>1 {print $1}' | while read -r dep; do
      is_system "$dep" && continue
      case "$dep" in @loader_path/*|@rpath/*) continue ;; esac
      install_name_tool -change "$dep" "@loader_path/$(basename "$dep")" "$thin" 2>/dev/null || true
    done
    cp "$thin" "$WORK/fix.$a.keep"
  done
  set --
  for k in "$WORK"/fix.*.keep; do set -- "$@" "$k"; done
  chmod u+w "$f"
  if [ $# -eq 1 ]; then cp "$1" "$f"; else lipo -create "$@" -output "$f"; fi
}

# Executable slice: dependencies live under Contents/MacOS/lib.
fix_exe_slice() { # thin file
  f=$1
  otool -L "$f" | awk 'NR>1 {print $1}' | while read -r dep; do
    is_system "$dep" && continue
    case "$dep" in @loader_path/*|@rpath/*) continue ;; esac
    install_name_tool -change "$dep" "@loader_path/lib/$(basename "$dep")" "$f" 2>/dev/null || true
  done
}

fix_exe_slice "$EXE_ARM"
fix_exe_slice "$EXE_X86"
lipo -create "$EXE_ARM" "$EXE_X86" -output "$MACOS/ElfOnMac"

for lib in "$MACOS"/lib/*.dylib; do
  [ -e "$lib" ] && fix_names "$lib" 1
done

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

if [ -e "$OUT" ]; then
  echo "Output already exists: $OUT" >&2
  exit 1
fi
mkdir -p "$(dirname "$OUT")"
ditto "$APP" "$OUT"
for lib in "$OUT"/Contents/MacOS/lib/*.dylib; do
  [ -e "$lib" ] && codesign --force --sign "$IDENTITY" "$lib"
done
codesign --force --sign "$IDENTITY" --entitlements \
  "$ROOT/cmake/entitlements.plist" "$OUT/Contents/MacOS/ElfOnMac"
codesign --force --sign "$IDENTITY" "$OUT"

echo "Universal app bundle: $OUT"
file "$OUT/Contents/MacOS/ElfOnMac"
lipo -archs "$OUT/Contents/MacOS/ElfOnMac"
otool -L "$OUT/Contents/MacOS/ElfOnMac"
