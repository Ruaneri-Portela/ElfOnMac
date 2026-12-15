# Arquitetura do ElfOnMac

[English](ARCHITECTURE.md) · Versão em SVG: [arquitetura.svg](arquitetura.svg)

```mermaid
flowchart TB
    A["App: ElfOnMac (Mach-O)<br/>src/core/main.c — dispatcher"] --> B{"argv[1] é ELF?"}
    B -- não --> D["execv → loader do macOS (dyld)"]
    B -- sim --> L["Loader ELF64<br/>PT_LOAD · bias · BSS · PROT_*<br/>relocações · stack/TLS do convidado"]

    L --> J{"Camada JIT<br/>arch/&lt;arch-do-host&gt;/syscall.c"}
    J -->|"x86-64: E9 rel32 (cauda segura)<br/>ou CC 90 + SIGTRAP"| T1["Trampoline gerada em bytes<br/>salva 16 GPRs + RFLAGS<br/>stack de hook do host · FS do host<br/>chama hook · restaura RAX"]
    J -->|"ARM64: B para slot por ponto<br/>na região MAP_JIT"| T2["Trampoline em assembly (hooks.s)<br/>save frame → fatia JIT da thread<br/>troca TPIDR_EL0 host↔convidado<br/>passa PC de retorno + frame"]

    T1 --> H["hook_syscall_dispatch<br/>src/core/linux_syscalls.c / src/core/os.c<br/>nr Linux → macOS · flags/errno/structs traduzidos"]
    T2 --> H
    H --> FS["FS virtual — src/fs/linuxfs.c<br/>/proc · /sys · /dev · statfs · dirent64"]
    H --> K["kernel / libc do macOS"]
    H -. "shims DT_NEEDED" .-> G2["modules/: libX11.so.6 · libGL.so.1<br/>conector de símbolos elf/dynload.c"]

    T1 --> G["CONVIDADO: ELF64 Linux<br/>stack própria · TLS/FS próprios · código nativo"]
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

## Ideia

Executar um **ELF64 Linux** no macOS **sem VM e sem emulação de CPU**: o
código do convidado roda nativamente na CPU do host. Um loader mapeia o
ELF, e cada ponto de `syscall`/`svc` é interceptado por uma
**trampoline JIT** que transporta o contexto Linux ↔ macOS. O convidado
mantém sua própria stack, registradores e TLS; o hook roda em C com a
ABI do host.

Só a instrução de syscall é reescrita — todas as outras instruções do
convidado executam exatamente como compiladas.

## Fluxo

```
argv[1] --ELF?--> src/core/main.c (loader) --> arch_patch_segment (scan JIT)
                                        |  x86-64: E9 rel32 (cauda segura) / CC 90 + SIGTRAP
                                        |  ARM64:  B → slot MAP_JIT por ponto
                                        v
                                  trampoline
                                        |
                       salva regs/flags -> stack + TLS do host -> hook
                                        |
                       src/core/linux_syscalls.c / src/core/os.c / src/fs/linuxfs.c -> kernel macOS
                                        |
                       restaura (reg. de retorno do hook) -> stack/TLS do convidado -> retoma
```

## Camadas

| Camada | Arquivo | Papel |
|---|---|---|
| Dispatcher | `src/core/main.c` | ELF → ElfOnMac; outro formato → `execv` ao dyld |
| Loader ELF | `src/core/main.c` | `PT_LOAD`, BSS, `PROT_*`, bias, relocações, stack inicial do convidado, crash handler |
| Carregamento dinâmico | `elf/dynload.c` | shims `DT_NEEDED`, conector de símbolos para `modules/` |
| JIT / trampolines | `arch/amd64/syscall.c` | patching x86-64, trampolines em bytes, fixups de imediatos (Capstone) |
| JIT / trampolines | `arch/arm64/syscall.c` + `arch/arm64/hooks.s` | slots por ponto AArch64, trampolines em assembly, fatias de stack JIT por thread (`eom_jit_stack_top()`) |
| Hooks de syscall | `src/core/linux_syscalls.c`, `src/core/os.c` | tradução Linux→macOS de números, flags, errno e structs |
| FS virtual | `src/fs/linuxfs.c` | `/proc`, `/sys`, `/dev`, `stat`, `getdents64` |
| Threads | `src/threads/threading.c`, `src/core/linux_syscalls.c` | `clone`→pthreads host, futex/mutex/condvar (`__ulock_*` no ARM64) |
| Gráficos | `modules/x11shim.c`, `modules/glshim.c`, `src/graphics/opengl.c`, `src/graphics/glsw.c` | `libX11`/`libGL` do convidado, CGL do host + rasterizador de software |
| ABI comum | `include/elfonmac.h` | interface entre loader, backends de arquitetura e linuxfs |

## Resultados observados

```
$ ElfOnMac ./assets/busybox.elf echo OK                    -> OK            (ARM64)
$ ElfOnMac ./assets/busybox.elf sh -c 'echo abc | tr a-z A-Z' -> ABC       (ARM64)
$ ElfOnMac busybox-linux-x64 df                     -> arquivos macOS em formato Linux
$ ElfOnMac busybox-linux-x64 top -b -n 1            -> processos macOS com VSZ/RSS/CPU%
$ ElfOnMac busybox-linux-x64 sh -c 'echo $SHELL'    -> /opt/local/bin/zsh
$ ElfOnMac /bin/echo oi                             -> oi  (repassado ao dyld)
```

Detalhes do checklist de startup: [`../PROCESS_STARTUP.pt-BR.md`](../PROCESS_STARTUP.pt-BR.md).
