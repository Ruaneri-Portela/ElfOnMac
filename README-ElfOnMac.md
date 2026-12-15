# ElfOnMac — legacy ARM64 notes

**English** · [Português (BR)](#português-br)

> **Legacy document.** This file used to hold the ARM64-only notes for
> running the Alpine AArch64 BusyBox. That content has been merged into
> the main bilingual READMEs — see
> [README.md](README.md#verified-behaviour) (EN) /
> [README.pt-BR.md](README.pt-BR.md#comportamento-verificado) (PT-BR),
> and [AGENTS.md](AGENTS.md) for contributor rules.
> This stub is kept only so old links keep working.

What remains true from those notes:

- The AArch64 guest runs **natively** — there is no CPU emulation. Each
  `svc #0` is patched to a branch into a per-site JIT trampoline slot.
- The loader relocates `.got`, `.data.rel.ro`, `.init_array`,
  `.fini_array` and `.data`, emulates `brk`, sets guest TLS
  (`TPIDR_EL0`), builds the musl initial stack, and translates
  `errno`/flags/structs (`open`, `fcntl`, `mmap`, `ioctl`, `stat`,
  `statfs`, `utsname`, `dirent64`, `sigaction`, …).
- Quick start:

  ```sh
  ./build/ElfOnMac ./assets/busybox.elf --list      # 305 applets
  ./build/ElfOnMac ./assets/busybox.elf echo ola
  printf 'echo OLA\nexit\n' | ./build/ElfOnMac ./assets/busybox.elf sh
  ```

- Logs are silent by default: `ELFONMAC_VERBOSE=1` for loader logs,
  `ELFONMAC_DEBUG=1` for syscall traces.
- Known limitations are tracked in the main README
  (ARM64 `ps`/`df <mount>`, the known-broken `tests/linux_arm64/hello.elf`
  fixture, and the `timeout` guidance in `AGENTS.md` — always wrap guest
  runs in `timeout`, a faulting guest can spin in the recovery path).

---

## Português (BR)

> **Documento legado.** Este arquivo continha as notas exclusivas de
> ARM64 para executar o BusyBox AArch64 do Alpine. O conteúdo foi
> incorporado aos READMEs bilíngues principais — veja
> [README.pt-BR.md](README.pt-BR.md#comportamento-verificado) (PT-BR) /
> [README.md](README.md#verified-behaviour) (EN), e
> [AGENTS.md](AGENTS.md) para as regras de colaboradores. Este stub é
> mantido apenas para links antigos continuarem funcionando.

O que continua válido daquelas notas:

- O convidado AArch64 roda **nativamente** — sem emulação de CPU. Cada
  `svc #0` é patcheada para um branch a um slot de trampoline JIT por ponto.
- O loader relocaliza `.got`, `.data.rel.ro`, `.init_array`,
  `.fini_array` e `.data`, emula `brk`, configura a TLS do convidado
  (`TPIDR_EL0`), monta a stack inicial do musl e traduz
  `errno`/flags/structs (`open`, `fcntl`, `mmap`, `ioctl`, `stat`,
  `statfs`, `utsname`, `dirent64`, `sigaction`, …).
- Uso rápido:

  ```sh
  ./build/ElfOnMac ./assets/busybox.elf --list      # 305 applets
  ./build/ElfOnMac ./assets/busybox.elf echo ola
  printf 'echo OLA\nexit\n' | ./build/ElfOnMac ./assets/busybox.elf sh
  ```

- Os logs `[+]` são silenciosos por padrão: `ELFONMAC_VERBOSE=1` para
  logs do loader, `ELFONMAC_DEBUG=1` para rastros de syscalls.
- As limitações conhecidas estão no README principal (ARM64 `ps`/
  `df <mount>`, a fixture conhecida-quebrada
  `tests/linux_arm64/hello.elf`, e a orientação de `timeout` em
  `AGENTS.md` — sempre envolva execuções do convidado em `timeout`, um
  convidado com falha pode girar no caminho de recuperação).
