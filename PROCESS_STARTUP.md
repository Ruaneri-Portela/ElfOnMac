# Startup de um processo Linux x86-64 → ElfOnMac

Checklist do que o kernel + libc fazem no Linux e onde está a tradução.

## 1. ELF e cargamento (`main.c`)
- [x] magic/classe/máquina (`EM_X86_64`)
- [x] `PT_LOAD`: `mmap` com bias, `pread` de `p_filesz`, zero de BSS
- [x] `e_entry` com bias
- [x] `PROT_*` por `p_flags` (mprotect alinhado à página)
- [x] relocações `R_X86_64_RELATIVE` / `IRELATIVE` (`PT_DYNAMIC`)
- [x] dispatcher: se não for ELF, `execv` no loader do macOS

## 2. Stack inicial (`arch_enter`)
Ordem exigida pelo ABI (de baixo para cima em endereço):

```
argc | argv[0..argc-1] | NULL | envp[0..] | NULL | auxv[] | AT_NULL
```

- [x] argc/argv
- [x] envp real (`SHELL`, `HOME`, `USER`, `PATH`, `TERM`, `PWD`, `LOGNAME`,
      `LANG`, `PS1`) — linuxfs/ash conseguem ler `$SHELL`
- [x] auxv: `AT_PHDR`, `AT_PHENT`, `AT_PHNUM`, `AT_PAGESZ`, `AT_BASE`,
      `AT_ENTRY`, `AT_NULL`
- [x] RSP alinhado a 16 bytes
- [x] stack nova e isolada (não usa a stack do macOS)

## 3. ABI de syscalls (`arch/amd64/syscall.c`)
Linux: `RAX=nr`, args `RDI RSI RDX R10 R8 R9`, `syscall` clobbera RCX/R11.
macOS C: `RDI RSI RDX RCX R8 R9`, retorno em RAX.

- [x] patch direto `0F 05 → E9 rel32 → trampoline` (cauda segura)
- [x] fallback `int3 → trampoline JIT` (cauda com desvio entrante)
- [x] trampoline salva 16 GPRs + RFLAGS, troca de stack, chama hook, restaura
- [x] tradução de flags/errno/structs (`os.c`, `linuxfs.c`)
- [x] `arch_prctl(ARCH_SET_FS)` → TLS do convidado

## 4. Heap / memória
- [x] `brk` em região anônima
- [x] `mmap/mprotect/munmap` com tradução de flags Linux→macOS
- [x] `AT_PAGESZ = 4096`

## 5. Sinais
- [x] `rt_sigaction`, `rt_sigprocmask`, `kill`, `nanosleep`
- [x] `SIGTRAP` apenas para os `int3` do JIT (valida byte `CC`)

## 6. FS virtual (`linuxfs.c`)
- [x] `/proc`: `cpuinfo`, `meminfo`, `stat`, `mounts`, `partitions`, `uptime`,
      `loadavg`, `version`, `osrelease`, `self/*`, `/proc/<pid>/*`,
      `/proc/<pid>/task/<tid>/*` (busybox `SHOW_THREADS`)
- [x] `/sys`: `devices/system/cpu/online`, `kernel`
- [x] `/dev`: `pts/N→ttys000`, `sdX→diskN`, `loopN→diskN`, `console`
- [x] `stat/readlink/getdents64/chdir/openat` virtuais
- [x] `df`, `ps`, `top`, `fdisk` executam

## 7. Próxima etapa: binário linkado (libc)
Para ELFs dinamicamente linkados faltam:
- [ ] interpreter (`PT_INTERP`) → precisamos emular `/lib64/ld-linux-x86-64.so.2`
- [ ] relocações `JUMP_SLOT`/`GLOB_DAT` (PLT/GOT)
- [ ] `__libc_start_main` shim (args, atexit, TLS, errno)
- [ ] shims de símbolos libc (`malloc`, `printf`, `strlen`, `getenv`, `fopen`, ...)
      traduzindo chamadas Linux→macOS dentro do processo

A base já pronta (syscalls, TLS, stack, FS virtual, JIT) é o que permite
implementar essa camada de libc sem VM.
