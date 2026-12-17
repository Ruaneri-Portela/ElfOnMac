# Source architecture

**English** · [Português (BR)](README.pt-BR.md)

| Directory | Responsibility |
| --- | --- |
| `core/` | ELF loader, dynamic linking, relocations, initial stack, JIT, trampolines and instruction rewriting (`arch/arm64`, `arch/amd64`) |
| `bind/` | Linux library ABI bridges, fallback libc, X11/GL shims and host graphics |
| `syscall/` | Shared Linux syscall translation and Darwin dispatch |
| `fs/` | Virtual filesystem, path resolution and descriptor flags |
| `net/` | Netlink and networking helpers |
| `sys/` | Memory, resource limits and Mach services |
| `proc/` | Credentials, process lifecycle, threads and futex |

Shared headers remain in `../include/`; private headers live with their implementation. Descriptive English `snake_case` filenames are required for new runtime files. Preserve exported guest ABI names and library SONAMEs.

Use the root `.clang-format` and `.editorconfig`. Format touched C files or selected ranges; avoid mixing wholesale formatting with behavioral changes. Do not indiscriminately reformat imported ELF definitions or assembly. The shared `syscall/linux_dispatch.c` and `fs/virtual_fs.c` remain large translation units: extract subsystem implementations incrementally, with tests, without breaking shared state. This layout does not imply a full Linux kernel or ld.so replacement; the existing dynamic loader is in `core/elf/`.
