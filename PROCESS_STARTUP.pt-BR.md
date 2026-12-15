# Startup de um processo Linux → ElfOnMac

[English](PROCESS_STARTUP.md) · **Português (BR)**

Checklist do que o kernel Linux + libc fazem no startup de um processo e
onde o ElfOnMac faz a tradução equivalente. Vale para os dois convidados;
linhas específicas de arquitetura são marcadas `x86-64` / `AArch64`.

## 1. Carregamento ELF (`src/core/main.c`)

- [x] magic / classe / máquina (`EM_X86_64` ou `EM_AARCH64`)
- [x] dispatcher: `argv[1]` não-ELF → `execv` ao loader do macOS (dyld)
- [x] `PT_LOAD`: `mmap` com bias de carga, `pread` de `p_filesz`, zero de BSS
- [x] entry point (`e_entry`) ajustado pelo bias; `AT_PHDR` via `PT_PHDR`
- [x] `PROT_*` por `p_flags` (`mprotect` alinhado à página)
- [x] relocações: `RELATIVE` / `IRELATIVE` (`PT_DYNAMIC`), `GLOB_DAT` /
      `JUMP_SLOT`; fixups de ponteiros absolutos de `ET_EXEC` no AArch64
      (*best-effort*, recuperáveis no crash handler)
- [x] convidados dinâmicos: userland `PT_INTERP` (`ld.so`/glibc) e
      `chroot` emulado no AArch64; bibliotecas shim de `DT_NEEDED` via
      `elf/dynload.c` (`ELFONMAC_LIB_PATH`)

## 2. Stack inicial (`arch_enter` em `arch/*/syscall.c`)

Ordem exigida pela ABI, do menor para o maior endereço:

```
argc | argv[0..argc-1] | NULL | envp[0..] | NULL | auxv[] | AT_NULL
```

- [x] `argc`/`argv` (x86-64: strings copiadas ao topo de uma stack
      convidada nova; AArch64: `run_linux_entry` entrega `argc, argv`
      em `x0, x1`)
- [x] `envp`: o ambiente real do host é herdado onde disponível; o
      x86-64 sintetiza `SHELL`, `HOME`, `USER`, `LOGNAME`, `PATH`,
      `TERM`, `PWD`, `LANG`, `PS1` para que `linuxfs`/ash leiam `$SHELL`
- [x] `auxv`: `AT_PHDR`, `AT_PHENT`, `AT_PHNUM`, `AT_PAGESZ` (tamanho de
      página / HWCAP reais do host no AArch64), `AT_BASE`, `AT_ENTRY`,
      `AT_NULL`
- [x] ponteiro de stack alinhado a 16 bytes
- [x] stack do convidado isolada (nunca a stack do macOS)

## 3. ABI de syscalls (`arch/amd64/syscall.c`, `arch/arm64/syscall.c` + `hooks.s`)

Linux x86-64: `RAX=nr`, args `RDI RSI RDX R10 R8 R9`, `syscall` sobrescreve
RCX/R11. Linux AArch64: `x8=nr`, args `x0..x5`, retorno em `x0`.
macOS C: args `RDI RSI RDX RCX R8 R9` (x86-64) / `x0..x7` (ARM64).

- [x] x86-64: patch direto `0F 05 → E9 rel32 → trampoline` quando a cauda
      sobrescrita contém instruções completas, sem operandos
      RIP-relativos e sem desvios para dentro dela; a cauda é copiada
      para a trampoline e executada lá antes de retomar em `site+5`
- [x] fallback x86-64: `CC 90` (`int3`) + redirecionamento via `SIGTRAP`
      para uma trampoline JIT por ponto (cauda insegura); valida o byte `0xCC`
- [x] AArch64: `svc #0` → `B` para um slot por ponto numa região `MAP_JIT`
- [x] as trampolines salvam todos os registradores do convidado + flags,
      trocam para uma stack do host e TLS do host, chamam o hook C,
      restauram tudo exceto o registrador de retorno e retomam na stack
      do convidado
      - x86-64: trampolines geradas como bytes; stack de hook do host por thread
      - AArch64: save frame montada na stack do convidado e copiada para a
        fatia de stack JIT (1 MiB) da thread host chamadora
        (`eom_jit_stack_top()`, storage específico de pthread; cursor em
        `top-16` para entradas aninhadas descerem sem sobrescrever)
- [x] tradução de flags / errno / structs (`src/core/linux_syscalls.c`, `src/core/os.c`)
- [x] TLS do convidado: x86-64 `arch_prctl(ARCH_SET_FS)` → FS do convidado;
      AArch64 `TPIDR_EL0` por thread convidada, trocado com o TP do host
      (`g_host_tp`) em torno de cada hook; último TP bom do convidado por
      thread (`g_thread_guest_tp_good`) como fallback quando o código
      convidado observa TP com lixo do host

## 4. Heap / memória

- [x] `brk` sobre sua própria região anônima (crescimento devolve páginas zeradas)
- [x] `mmap` / `mprotect` / `munmap` / `mremap` com tradução de flags
      Linux→macOS; `mprotect` real no AArch64
- [x] `AT_PAGESZ` igual ao tamanho de página do host
- [x] emulação de `MRS` privilegiado no AArch64 (MIDR como Cortex-A53
      genérico, campos CTR/DCZID/ISAR) para convidados que sondam a CPU
      não falharem

## 5. Threads e sinais

- [x] `clone` (`CLONE_VM|CLONE_THREAD`) → pthread host real que reentra no
      convidado com stack/TLS/registradores pedidos; o filho retoma em
      `svc+4`/`syscall+2` com o registrador de retorno zerado; tids virtuais
      (`gettid`), `CLONE_PARENT_SETTID` / `CLONE_CHILD_SETTID` /
      `CLONE_CHILD_CLEARTID`
- [x] `futex` WAIT/WAKE/REQUEUE (+ `_PRIVATE`/`_BITSET`): buckets de
      mutex/cond de pthread (`src/threads/threading.c`) no x86-64, `__ulock_wait`/
      `__ulock_wake` reais do Darwin no AArch64
- [x] `rt_sigaction`, `rt_sigprocmask`, `kill`, `nanosleep`; handlers do
      convidado rodam pela ponte em `src/core/linux_syscalls.c` com o TP do
      convidado interrompido restaurado depois
- [x] `exit` termina só a thread convidada atual (`pthread_exit`, após o
      clear + wake de `CLONE_CHILD_CLEARTID`); `exit_group` termina o processo
- [x] `SIGTRAP` só é usado nos pontos `int3` do JIT x86-64

## 6. FS virtual (`src/fs/linuxfs.c`)

- [x] `/proc`: `cpuinfo`, `meminfo`, `stat`, `mounts`, `partitions`,
      `uptime`, `loadavg`, `version`, `osrelease`, `self/*` (incl.
      `exe → caminho do convidado dentro do chroot`), `/proc/<pid>/*`,
      `/proc/<pid>/task/<tid>/*` (BusyBox `SHOW_THREADS`, `ps`, `top`)
- [x] `/sys`: `devices/system/cpu/online`, `kernel`, `devices`
- [x] `/dev`: `pts/N → ttys000`, `sdX → diskN`, `loopN → diskN`, `console`
- [x] `stat`/`readlink`/`getdents64`/`chdir`/`openat`/`statfs` virtuais
- [x] `df`, `ps`, `top`, `fdisk` executam (AArch64 `ps`/`df <mount>` podem
      falhar graciosamente — veja README → Limitações conhecidas)

## 7. Próxima etapa: binários linkados (libc)

Praticamente pronto no AArch64 (userland dinâmico + chroot, veja a §1).
Restam:

- [ ] x86-64: emulação de `PT_INTERP` de `/lib64/ld-linux-x86-64.so.2`
      (hoje os módulos shim em `modules/` cobrem só `libX11`/`libGL`)
- [ ] resolução completa de `JUMP_SLOT`/`GLOB_DAT` para bibliotecas
      arbitrárias do convidado
- [ ] shim de `__libc_start_main` (args, atexit, TLS, errno) para
      convidados sem startup de libc própria

A base pronta (syscalls, TLS, stack, FS virtual, JIT) é o que permite
implementar essa camada de libc sem VM.
