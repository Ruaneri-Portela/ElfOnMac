# Source architecture

Native, FEX and Unicorn backends are organized by personality. See [Engines](../docs/ENGINES.md) for the matrix and [Architecture](../docs/ARCHITECTURE.md) for the pipeline. `lib/eom/engine/unicorn_guest.c` implements the experimental static ELF runner; `lib/mom/unicorn_ppc.c` and `lib/mom/rosetta_i386.c` implement MOM's Unicorn routes.

**English** · [Português (BR)](README.pt-BR.md)

The tree is split into three libraries and two launchers:

| Directory | Responsibility |
| --- | --- |
| `lib/mrc/` | MacRuntimeCore: shared platform, diagnostics, guest address space, engine and personality ABIs (shared library `libmrc.dylib`) |
| `lib/eom/` | ElfOnMac Linux personality (shared library `libeom.dylib`) |
| `lib/mom/` | MachOnMac Darwin personality (shared library `libmom.dylib`) |
| `bin/eom/main.c` | ElfOnMac launcher (`eom`) |
| `bin/mom/main.c` | MachOnMac launcher (`mom`) |
| `../include/mrc/`, `../include/eom/`, `../include/mom/` | Public headers for the three libraries |

Inside `lib/eom/`:

| Directory | Responsibility |
| --- | --- |
| `core/` | ELF loader, dynamic linking, relocations, initial stack, JIT patching and the crash handler |
| `engine/` | Native ARM64/x86-64 backends and the experimental HVF runner |
| `bind/` | Linux library ABI bridges, fallback libc, X11/GL shims and host graphics |
| `syscall/` | Shared Linux syscall translation and Darwin dispatch |
| `fs/` | Virtual filesystem, path resolution and descriptor flags |
| `net/` | Netlink and networking helpers |
| `sys/` | Memory, resource limits and Mach services |
| `proc/` | Credentials, process lifecycle, threads and futex |

Headers live under `../include/` only: `include/mrc`, `include/eom` and
`include/mom`. `include/eom/bind/include` holds the guest-facing shadow
headers (`GL/`, `X11/`, `unistd.h`, ...). The launcher API (`eom_main`) is
declared in `../include/eom/elfonmac.h`.

Guest modules (`modules/gpu`, `modules/va`, `modules/libc`) are separate
shared objects built from `lib/eom/bind` sources; they are loaded by the
ElfOnMac launcher, not linked into `libeom`.

Descriptive English `snake_case` filenames are required for new runtime files.
Preserve exported guest ABI names and library SONAMEs.

Use the root `.clang-format` and `.editorconfig`. Format touched C files or
selected ranges; avoid mixing wholesale formatting with behavioral changes.
Do not indiscriminately reformat imported ELF definitions or assembly. The
shared `lib/eom/syscall/linux_dispatch.c` and `lib/eom/fs/virtual_fs.c` remain
large translation units: extract subsystem implementations incrementally, with
tests, without breaking shared state. This layout does not imply a full Linux
kernel or ld.so replacement; the existing dynamic loader is in
`lib/eom/core/elf/`.
