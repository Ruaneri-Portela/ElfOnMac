# ElfOnMac architecture

[Português (BR)](ARQUITETURA.md) · SVG version: [arquitetura.svg](arquitetura.svg)

```mermaid
flowchart TB
    A["App: ElfOnMac (Mach-O)<br/>src/core/main.c — dispatcher"] --> B{"argv[1] is ELF?"}
    B -- no --> D["execv → macOS loader (dyld)"]
    B -- yes --> L["ELF64 loader<br/>PT_LOAD · bias · BSS · PROT_*<br/>relocations · guest stack/TLS"]

    L --> J{"JIT layer<br/>arch/&lt;host-arch&gt;/syscall.c"}
    J -->|"x86-64: E9 rel32 (safe tail)<br/>or CC 90 + SIGTRAP"| T1["Byte-generated trampoline<br/>saves 16 GPRs + RFLAGS<br/>host hook stack · host FS<br/>calls hook · restores RAX"]
    J -->|"ARM64: B to per-site slot<br/>in MAP_JIT region"| T2["Assembly trampoline (hooks.s)<br/>save frame → per-thread JIT slice<br/>swaps TPIDR_EL0 host↔guest<br/>passes resume PC + frame"]

    T1 --> H["hook_syscall_dispatch<br/>src/core/linux_syscalls.c / src/core/os.c<br/>Linux nr → macOS · flags/errno/structs translated"]
    T2 --> H
    H --> FS["Virtual FS — src/fs/linuxfs.c<br/>/proc · /sys · /dev · statfs · dirent64"]
    H --> K["macOS kernel / libc"]
    H -. "DT_NEEDED shims" .-> G2["modules/: libX11.so.6 · libGL.so.1<br/>elf/dynload.c symbol connector"]

    T1 --> G["GUEST: Linux ELF64<br/>own stack · own TLS/FS · native code"]
    T2 --> G
    G -->|syscall / svc| J
    FS -->|/proc/&lt;pid&gt;| G

    style A fill:#e0f2fe,stroke:#0284c7
    style L fill:#e0f2fe,stroke:#0284c7
    style J fill:#fef3c7,stroke:#d97706
    style T1 fill:#fef3c7,stroke:#d97706
    style T2 fill:#fef3c7,stroke:#d97706
    style H fill:#dcfce7,stroke:#16a34a
    style FS fill:#dcfce7,stroke:#16a34a
    style G fill:#ede9fe,stroke:#7c3aed
    style K fill:#f1f5f9,stroke:#64748b
```

## Idea

Run a **Linux ELF64** binary on macOS **with no VM and no CPU emulation**:
the guest code executes natively on the host CPU. A loader maps the ELF,
and each `syscall`/`svc` site is intercepted by a **JIT trampoline** that
carries the context Linux ↔ macOS. The guest keeps its own stack, registers
and TLS; the hook runs in C with the host ABI.

Only the syscall instruction is rewritten — every other guest instruction
runs exactly as compiled.

## Flow

```
argv[1] --ELF?--> src/core/main.c (loader) --> arch_patch_segment (JIT scan)
                                        |  x86-64: E9 rel32 (safe tail) / CC 90 + SIGTRAP
                                        |  ARM64:  B → per-site MAP_JIT slot
                                        v
                                  trampoline
                                        |
                       save regs/flags -> host stack + host TLS -> hook
                                        |
                       src/core/linux_syscalls.c / src/core/os.c / src/fs/linuxfs.c -> macOS kernel
                                        |
                       restore (return reg. from hook) -> guest stack/TLS -> resume
```

## Layers

| Layer | File | Role |
|---|---|---|
| Dispatcher | `src/core/main.c` | ELF → ElfOnMac; anything else → `execv` to dyld |
| ELF loader | `src/core/main.c` | `PT_LOAD`, BSS, `PROT_*`, bias, relocations, initial guest stack, crash handler |
| Dynamic loading | `elf/dynload.c` | `DT_NEEDED` shims, symbol connector to `modules/` |
| JIT / trampolines | `arch/amd64/syscall.c` | x86-64 patching, byte-generated trampolines, immediate fixups (Capstone) |
| JIT / trampolines | `arch/arm64/syscall.c` + `arch/arm64/hooks.s` | AArch64 per-site slots, assembly trampolines, per-thread JIT stack slices (`eom_jit_stack_top()`) |
| Syscall hooks | `src/core/linux_syscalls.c`, `src/core/os.c` | Linux→macOS translation of numbers, flags, errno, structs |
| Virtual FS | `src/fs/linuxfs.c` | `/proc`, `/sys`, `/dev`, `stat`, `getdents64` |
| Threads | `src/threads/threading.c`, `src/core/linux_syscalls.c` | `clone`→host pthreads, futex/mutex/condvar (`__ulock_*` on ARM64) |
| Graphics | `modules/x11shim.c`, `modules/glshim.c`, `src/graphics/opengl.c`, `src/graphics/glsw.c` | guest `libX11`/`libGL`, host CGL + software rasterizer |
| Common ABI | `include/elfonmac.h` | interface between loader, arch backends and linuxfs |

## Observed results

```
$ ElfOnMac ./assets/busybox.elf echo OK                    -> OK            (ARM64)
$ ElfOnMac ./assets/busybox.elf sh -c 'echo abc | tr a-z A-Z' -> ABC       (ARM64)
$ ElfOnMac busybox-linux-x64 df                     -> macOS filesystems in Linux format
$ ElfOnMac busybox-linux-x64 top -b -n 1            -> macOS processes with VSZ/RSS/CPU%
$ ElfOnMac busybox-linux-x64 sh -c 'echo $SHELL'    -> /opt/local/bin/zsh
$ ElfOnMac /bin/echo oi                             -> oi  (forwarded to dyld)
```

Startup checklist details: [`../PROCESS_STARTUP.md`](../PROCESS_STARTUP.md).
