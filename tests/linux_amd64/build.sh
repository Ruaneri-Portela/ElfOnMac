#!/bin/sh
# Gera o binario Linux x86-64 de teste (codigo puro, sem libc).
# Cross toolchain instalada via MacPorts: x86_64-linux-binutils
# O compilador e o clang do sistema com -target x86_64-linux-gnu.
set -e
cd "$(dirname "$0")"

CC=${CC:-clang}
LD=${LD:-x86_64-linux-ld}

# PIC e necessario: o macOS nao permite MAP_FIXED em enderecos baixos,
# entao o ELF e carregado com um bias e as referencias sao RIP-relativas.
"$CC" -target x86_64-linux-gnu -ffreestanding -fPIC -O0 \
      -c test.c -o test_amd64.o
"$LD" -pie -T link_pie.ld -o test_amd64.elf test_amd64.o

echo " gerado: tests/linux_amd64/test_amd64.elf"
x86_64-linux-readelf -h test_amd64.elf | grep -E 'Type:|MACHINE|Machine:|Ponto|Entry' || true
