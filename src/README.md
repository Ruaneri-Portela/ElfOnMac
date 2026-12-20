# Source architecture

**English** · [Português (BR)](README.pt-BR.md)

The tree is split between the emulation library and the executable entry:

| Directory | Responsibility |
| --- | --- |
| `bin/` | Executable entry (`main.c` only forwards to the public `eom_main` API) |
| `lib/` | Everything else, built as `ElfOnMacCore` |
| `lib/core/` | ELF loader, dynamic linking, relocations, initial stack, JIT, trampolines and instruction rewriting (`../engine/native/arm64`, `../engine/native/amd64`) |
| `lib/engine/` | Native execution engines: ARM64/x86-64 JIT and the experimental HVF runner |
| `lib/bind/` | Linux library ABI bridges, fallback libc, X11/GL shims and host graphics |
| `lib/syscall/` | Shared Linux syscall translation and Darwin dispatch |
| `lib/fs/` | Virtual filesystem, path resolution and descriptor flags |
| `lib/net/` | Netlink and networking helpers |
| `lib/sys/` | Memory, resource limits and Mach services |
| `lib/proc/` | Credentials, process lifecycle, threads and futex |

Shared headers remain in `../include/`; the public launcher API (`eom_main`) is declared in `../include/elfonmac.h`. Private headers live with their implementation. Descriptive English `snake_case` filenames are required for new runtime files. Preserve exported guest ABI names and library SONAMEs.

Use the root `.clang-format` and `.editorconfig`. Format touched C files or selected ranges; avoid mixing wholesale formatting with behavioral changes. Do not indiscriminately reformat imported ELF definitions or assembly. The shared `lib/syscall/linux_dispatch.c` and `lib/fs/virtual_fs.c` remain large translation units: extract subsystem implementations incrementally, with tests, without breaking shared state. This layout does not imply a full Linux kernel or ld.so replacement; the existing dynamic loader is in `lib/core/elf/`.
