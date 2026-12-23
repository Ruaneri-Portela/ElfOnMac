#!/bin/sh
# Reescreve install names do binario e das dylibs em <dir>/lib para
# @loader_path, tornando o build portatil (copiar a pasta inteira).
# Tambem copia as dependencias de Homebrew/MacPorts para <dir>/lib.
set +e
DIR=$1
[ -d "$DIR/lib" ] || exit 0
BIN=$DIR/${2:-ElfOnMac}

deps_of() {
  otool -L "$1" 2>/dev/null | awk '/^\t\// {print $1}'
}

is_external() {
  case "$1" in
    /opt/local/*|/opt/homebrew/*|/usr/local/*) return 0 ;;
  esac
  return 1
}

# Fecho transitivo: copia para lib/ qualquer dependencia externa das que ja
# estao la (ex.: capstone -> zlib) ate estabilizar.
i=0
while [ $i -lt 8 ]; do
  added=0
  for f in "$BIN" "$DIR"/lib/*.dylib; do
    [ -e "$f" ] || continue
    for dep in $(deps_of "$f"); do
      is_external "$dep" || continue
      base=$(basename "$dep")
      if [ ! -e "$DIR/lib/$base" ] && cp "$dep" "$DIR/lib/" 2>/dev/null; then
        added=1
      fi
    done
  done
  [ $added -eq 0 ] && break
  i=$((i + 1))
done

if [ -e "$BIN" ]; then
  for dep in $(deps_of "$BIN"); do
    is_external "$dep" || continue
    install_name_tool -change "$dep" "@loader_path/lib/$(basename "$dep")" "$BIN" 2>/dev/null
  done
fi
for f in "$DIR"/lib/*.dylib; do
  [ -e "$f" ] || continue
  name=$(basename "$f")
  # The runtime's own shared libraries keep their @rpath install name so both
  # launchers and the test binaries can resolve them from different dirs.
  case "$name" in
    libmrc.dylib|libeom.dylib|libmom.dylib) ;;
    *) install_name_tool -id "@loader_path/$name" "$f" 2>/dev/null ;;
  esac
  for dep in $(deps_of "$f"); do
    is_external "$dep" || continue
    install_name_tool -change "$dep" "@loader_path/$(basename "$dep")" "$f" 2>/dev/null
  done
done

# install_name_tool invalida a assinatura de codigo; no arm64 o kernel mata
# o processo sem reassinar. Ad-hoc basta para o bundle local.
if command -v codesign >/dev/null 2>&1; then
  [ -e "$BIN" ] && codesign --force --sign - "$BIN" 2>/dev/null
  for f in "$DIR"/lib/*.dylib; do
    [ -e "$f" ] || continue
    codesign --force --sign - "$f" 2>/dev/null
  done
fi
