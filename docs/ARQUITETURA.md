# Arquitetura do ElfOnMac

```mermaid
flowchart TB
    A["App: ElfOnMac (Mach-O)<br/>main.c"] --> B{"argv[1] é ELF?"}
    B -- não --> D["execv → loader do macOS (dyld)"]
    B -- sim --> L["Loader ELF64<br/>PT_LOAD · BSS · PROT · bias<br/>relocs RELATIVE · stack argc/argv/envp/auxv"]

    L --> J["CAMADA JIT — arch/amd64/syscall.c<br/>E9 rel32 (cauda segura) ou CC 90 + SIGTRAP"]
    J --> T["Trampoline JIT gerada em bytes<br/>salva 16 GPRs + RFLAGS<br/>troca para stack macOS<br/>chama hook · restaura RAX<br/>volta para stack Linux"]

    T --> H["hook_syscall_dispatch — os.c<br/>Linux nr → macOS libc<br/>flags/errno/structs traduzidos"]
    H --> FS["FS virtual — linuxfs.c<br/>/proc · /sys · /dev<br/>statfs · dirent64 · termios · ioctl"]
    H --> K["kernel macOS"]

    T --> G["CONVIDADO: ELF Linux x64<br/>busybox · stack própria · TLS via arch_prctl"]
    G -->|syscall| J
    J -->|retorno em RAX| G
    FS -->|/proc/&lt;pid&gt;| G
    K -->|resultado| H

    style A fill:#e0f2fe,stroke:#0284c7
    style L fill:#e0f2fe,stroke:#0284c7
    style J fill:#fef3c7,stroke:#d97706
    style T fill:#fef3c7,stroke:#d97706
    style H fill:#dcfce7,stroke:#16a34a
    style FS fill:#dcfce7,stroke:#16a34a
    style G fill:#ede9fe,stroke:#7c3aed
    style K fill:#f1f5f9,stroke:#64748b
```

Versão em SVG: [arquitetura.svg](arquitetura.svg).

## Ideia

Executar um **ELF Linux x86-64** no macOS **sem VM e sem recompilar**. O
binário é carregado pelo nosso loader, mas cada `syscall` é interceptada por
uma camada **JIT** que transporta o contexto Linux ↔ macOS. O código Linux
roda com a sua própria stack e ABI; o hook roda em C/ABI macOS.

## Fluxo

```
argv[1] --ELF?--> main.c (loader) --> arch_patch_segment (JIT)
                                        |     E9 rel32  (cauda segura)
                                        |     CC 90 + SIGTRAP (cauda复杂)
                                        v
                                  trampoline gerada em bytes
                                        |
                       save GPRs/RFLAGS -> hook stack -> hook_syscall_dispatch
                                        |
                       os.c / linuxfs.c -> kernel macOS (libc/syscalls)
                                        |
                       restaura RAX -> stack Linux -> retoma guest
```

## Camadas

| Camada | Arquivo | Papel |
|---|---|---|
| Dispatcher | `main.c` | ELF → ElfOnMac; outro formato → `execv` no dyld |
| Loader ELF | `main.c` | `PT_LOAD`, BSS, `PROT_*`, bias, relocações, stack inicial |
| JIT / trampolines | `arch/amd64/syscall.c` | patch `syscall`, save/restore de contexto |
| Hooks | `os.c` | tradução de syscall, flags, errno, structs |
| FS virtual | `linuxfs.c` | `/proc`, `/sys`, `/dev`, `stat`, `getdents64` |
| ABI comum | `elfonmac.h` | interface entre loader, arch e FS |
| ARM64 legado | `arch/arm64/` | trampolines em assembly ( outra arquitetura ) |

## Resultados observados

```
$ ElfOnMac busybox echo OK                 -> OK
$ ElfOnMac busybox sh -c 'echo abc | tr a-z A-Z' -> ABC
$ ElfOnMac busybox df                       -> filesystems macOS em formato Linux
$ ElfOnMac busybox top -b -n 1              -> processos macOS com VSZ/RSS/CPU%
$ ElfOnMac busybox sh -c 'echo $SHELL'      -> /opt/local/bin/zsh
$ ElfOnMac /bin/echo oi                     -> oi  (repassado ao dyld)
```

Detalhes do checklist de startup: `PROCESS_STARTUP.md`.
