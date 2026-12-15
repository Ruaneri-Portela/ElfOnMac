#!/bin/sh
# Reescreve install names do binario e das dylibs em <dir>/lib para
# @loader_path, tornando o build portatil (copiar a pasta inteira).
set +e
DIR=$1
[ -d "$DIR/lib" ] || exit 0
BIN=$DIR/ElfOnMac
if [ -e "$BIN" ]; then
  for dep in $(otool -L "$BIN" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}'); do
    install_name_tool -change "$dep" "@loader_path/lib/$(basename "$dep")" "$BIN" 2>/dev/null
  done
fi
for f in "$DIR"/lib/*.dylib; do
  [ -e "$f" ] || continue
  install_name_tool -id "@loader_path/$(basename "$f")" "$f" 2>/dev/null
  for dep in $(otool -L "$f" 2>/dev/null | awk '/^\t\/opt\/local\// {print $1}'); do
    install_name_tool -change "$dep" "@loader_path/$(basename "$dep")" "$f" 2>/dev/null
  done
done
