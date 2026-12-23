#!/bin/sh
# Format project-owned C sources and headers, excluding imported ELF and shim ABI headers.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
FORMATTER=${CLANG_FORMAT:-clang-format}
command -v "$FORMATTER" >/dev/null 2>&1 || { echo 'Install clang-format (brew install clang-format).' >&2; exit 1; }
case ${1:---check} in
  --check) set -- --dry-run --Werror ;;
  --write) set -- -i ;;
  *) echo 'Usage: scripts/format.sh [--check|--write]' >&2; exit 2 ;;
esac
find src include tests -type f \( -name '*.c' -o -name '*.h' \) ! -path 'include/eom/bind/include/*' ! -path 'include/elf.h' ! -path 'tests/linux_amd64/glxgears_upstream.c' -exec "$FORMATTER" "$@" {} +
