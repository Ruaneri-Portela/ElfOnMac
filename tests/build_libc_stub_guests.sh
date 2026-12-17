#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
OUT=${1:?output directory}
mkdir -p "$OUT"
CC=${CC:-clang}
for arch in aarch64 x86_64; do
  dir="$OUT/$arch"
  mkdir -p "$dir"
  "$CC" --target="$arch-linux-gnu" -fuse-ld=lld -fPIC -ffreestanding -fno-builtin -fno-stack-protector -nostdlib -shared \
    -Wl,-soname,libc.so.6 -Wl,-z,max-page-size=16384 \
    "$ROOT/tests/libc_stub_fake.c" -o "$dir/libc.so.6"
  "$CC" --target="$arch-linux-gnu" -fuse-ld=lld -fPIE -ffreestanding -fno-builtin -fno-stack-protector -nostdlib -pie \
    -Wl,-z,now -Wl,-z,max-page-size=16384 -Wl,--dynamic-linker=/elfonmac-test/ld-linux.so \
    "$ROOT/tests/libc_stub_crt.S" "$ROOT/tests/libc_stub_guest.c" -L"$dir" -l:libc.so.6 -o "$dir/guest.elf"
  printf '%s\n' 'extern void elfonmac_unknown_symbol(void); int main(void){elfonmac_unknown_symbol();return 0;}' > "$dir/unknown.c"
  "$CC" --target="$arch-linux-gnu" -fuse-ld=lld -fPIE -ffreestanding -fno-builtin -fno-stack-protector -nostdlib -pie \
    -Wl,-z,now -Wl,-z,max-page-size=16384 -Wl,--dynamic-linker=/elfonmac-test/ld-linux.so \
    "$ROOT/tests/libc_stub_crt.S" "$dir/unknown.c" -L"$dir" -l:libc.so.6 -o "$dir/unknown.elf"
  "$CC" --target="$arch-linux-gnu" -fuse-ld=lld -O1 -fPIE -ffreestanding -fno-builtin -fno-stack-protector -nostdlib -static -pie \
    -Wl,--no-dynamic-linker -Wl,-z,max-page-size=16384 \
    "$ROOT/tests/event_wait_guest.c" -o "$dir/event_wait.elf"
  rm "$dir/unknown.c" "$dir/libc.so.6"
done

# Static hardware-trap integration fixture, no libc or dynamic interpreter.
"$CC" --target=aarch64-linux-gnu -fuse-ld=lld -nostdlib -static \
  -Wl,-Ttext=0x401000 -Wl,-z,max-page-size=4096 -Wl,--build-id=none \
  "$ROOT/tests/hvf_guest.S" -o "$OUT/aarch64/hvf_guest.elf"
