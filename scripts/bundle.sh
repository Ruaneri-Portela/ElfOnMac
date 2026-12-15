#!/bin/sh
# Bundle portatil: ElfOnMac + todas as dylibs (inclusive dependencias
# transitivas fora de /opt/local/lib, ex.: libLLVM) em <out>/lib, com
# install names reescritos para @loader_path.
set +e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$ROOT/dist}
mkdir -p "$OUT/lib"

cmake --build "$ROOT/build" -j4 >/dev/null 2>&1
if [ "$OUT" != "$ROOT/build" ]; then
  cp -f "$ROOT/build/ElfOnMac" "$OUT/ElfOnMac"
fi

# Funcao recursiva: copia dylib e todas as suas dependencias locais.
copiar() {
  f=$1
  [ -z "$f" ] || [ ! -e "$f" ] && return
  b=$(basename "$f")
  dst="$OUT/lib/$b"
  [ -e "$dst" ] && return
  cp -f "$f" "$dst" 2>/dev/null || return
  for dep in $(otool -L "$dst" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}'); do
    copiar "$dep"
  done
}

for dep in /opt/local/lib/libcapstone.5.dylib \
           /opt/local/lib/libX11.6.dylib \
           /opt/local/lib/libGL.1.dylib \
           /opt/local/libexec/llvm-22/lib/libLLVM.dylib; do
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

chmod u+w "$OUT"/lib/*.dylib 2>/dev/null

# Reescreve install names: absoluto -> @loader_path/<basename>.
for dylib in "$OUT"/lib/*.dylib; do
  [ -e "$dylib" ] || continue
  install_name_tool -id "@loader_path/$(basename "$dylib")" "$dylib" 2>/dev/null
  for dep in $(otool -L "$dylib" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}'); do
    install_name_tool -change "$dep" "@loader_path/$(basename "$dep")" "$dylib" 2>/dev/null
  done
done
for dep in $(otool -L "$OUT/ElfOnMac" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}'); do
  install_name_tool -change "$dep" "@loader_path/lib/$(basename "$dep")" "$OUT/ElfOnMac" 2>/dev/null
done

echo "Bundle: $OUT ($(ls "$OUT/lib" | wc -l | tr -d ' ') libs)"
rest=$(for f in "$OUT"/lib/*.dylib "$OUT/ElfOnMac"; do
         otool -L "$f" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}';
       done | sort -u | wc -l | tr -d ' ')
echo "refs absolutas restantes: $rest"
