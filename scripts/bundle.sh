#!/bin/sh
# Bundle portatil: eom + todas as dylibs (inclusive dependencias
# transitivas fora de /opt/local/lib, ex.: libLLVM) em <out>/lib, com
# install names reescritos para @loader_path.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$ROOT/dist}

cmake --build "$ROOT/build" -j4
if [ "$OUT" != "$ROOT/build" ]; then
  mkdir -p "$OUT/lib"
  cp -f "$ROOT/build/eom" "$OUT/eom"
  if [ -x "$ROOT/build/eom-legacy" ]; then
    cp -f "$ROOT/build/eom-legacy" "$OUT/eom-legacy"
  else
    rm -f "$OUT/eom-legacy"
  fi
  # Homebrew and MacPorts dylibs already normalized by the build.
  for dylib in "$ROOT/build/lib/"*.dylib; do
    [ -e "$dylib" ] || continue
    cp -f "$dylib" "$OUT/lib/"
  done
fi

# Funcao recursiva: copia dylib e todas as suas dependencias locais.
copiar() {
  f=$1
  [ -n "$f" ] || return 0
  [ -e "$f" ] || { echo "missing dependency: $f" >&2; return 1; }
  b=$(basename "$f")
  dst="$OUT/lib/$b"
  [ -e "$dst" ] && return
  cp -f "$f" "$dst"
  for dep in $(otool -L "$dst" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}'); do
    copiar "$dep"
  done
}

for dep in /opt/local/lib/libcapstone.5.dylib \
           /opt/local/lib/libX11.6.dylib \
           /opt/local/lib/libGL.1.dylib \
           /opt/local/libexec/llvm-22/lib/libLLVM.dylib; do
  [ -e "$dep" ] || continue
  copiar "$dep"
done

# Mais passadas para fechar o grafo de dependencias.
for pass in 1 2 3 4; do
  for dylib in "$OUT"/lib/*.dylib; do
    [ -e "$dylib" ] || continue
    for dep in $(otool -L "$dylib" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}'); do
      copiar "$dep"
    done
  done
done

for dylib in "$OUT"/lib/*.dylib; do
  [ -e "$dylib" ] || continue
  chmod u+w "$dylib"
done

# Reescreve install names: absoluto -> @loader_path/<basename>.
for dylib in "$OUT"/lib/*.dylib; do
  [ -e "$dylib" ] || continue
  install_name_tool -id "@loader_path/$(basename "$dylib")" "$dylib"
  for dep in $(otool -L "$dylib" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}'); do
    install_name_tool -change "$dep" "@loader_path/$(basename "$dep")" "$dylib"
  done
done
for bin in "$OUT/eom" "$OUT/eom-legacy"; do
  [ -e "$bin" ] || continue
  for dep in $(otool -L "$bin" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}'); do
    install_name_tool -change "$dep" "@loader_path/lib/$(basename "$dep")" "$bin"
  done
  codesign --force --sign - --entitlements "$ROOT/cmake/entitlements.plist" "$bin" || exit 1
done
for dylib in "$OUT"/lib/*.dylib; do
  [ -e "$dylib" ] || continue
  codesign --force --sign - "$dylib" || exit 1
done

echo "Bundle: $OUT ($(ls "$OUT/lib" | wc -l | tr -d ' ') libs)"
rest=$(for f in "$OUT"/lib/*.dylib "$OUT/eom" "$OUT/eom-legacy"; do
         otool -L "$f" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}';
       done | sort -u | wc -l | tr -d ' ')
echo "refs absolutas restantes: $rest"
