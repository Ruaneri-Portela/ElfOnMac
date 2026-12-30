#!/bin/sh
# Run from the repository root with an Alpine GCC rootfs and Linux sources.
set -eu
root=${1:-assets/alpine}
linux=${2:-"$root/home/nero/linux"}
linux=$(cd "$linux" && pwd -P)
timeout -k 2 90 ./build/eom --root "$root" --no-root \
  --bind "$linux:/home/nero/linux" /bin/sh -eu -c '
    work=$(mktemp -d)
    trap "rm -rf -- \"$work\"" EXIT
    cd "$work"
    printf "int main(void) { return 0; }\n" >test.c
    # GNU make drains the FIFO jobserver after its last parallel recipe.
    # Force collection even for tiny inputs to exercise sparse BSS roots.
    make -j2 -f - <<EOF
all: fixdep test
fixdep:
	gcc -O2 -pipe -I/home/nero/linux/scripts/include -o fixdep /home/nero/linux/scripts/basic/fixdep.c
test:
	gcc -O2 --param ggc-min-expand=0 --param ggc-min-heapsize=0 -o test test.c
EOF
    ./test
    printf "test.o: test.c\n" >test.d
    ./fixdep test.d test.o cc >result
    grep -Fx "savedcmd_test.o := cc" result
    grep -Fx "source_test.o := test.c" result
  '
