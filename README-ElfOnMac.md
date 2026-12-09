# ElfOnMac — execução de BusyBox AArch64 em macOS

## O que faz

Carrega um ELF64 AArch64 de Linux diretamente em macOS ARM64. Não há
emulação de CPU: o código nativo AArch64 é executado Diretamente. Cada
instrução `svc #0` é substituída por um branch (`patch_to_b`) para uma
*trampoline* própria (slot independente na região JIT) que troca para uma
stack alternativa, chama um hook em C que traduz a syscall Linux para a
equivalente do macOS, restaura os registros e volta ao convidado.

Além disso o loader:
- reloca `.got`, `.data.rel.ro`, `.init_array`, `.fini_array` e `.data`
  (o binário é ET_EXEC e foi mapeado noutro endereço);
- emula `brk` com uma região de heap própria;
- configura `tpidr_el0` (TLS) para o convidado;
- monta a stack inicial (argc/argv/envp/auxv) esperada pelo musl;
- traduz `errno`, flags de `open`, `fcntl`, `mmap`, `ioctl`, estruturas
  `stat`, `statfs`, `utsname`, `dirent64`, `sigaction`, entre outras.

## Build

```sh
cmake -S . -B build
cmake --build build -j4
```

## Uso

```sh
./build/ElfOnMac ./busybox.elf <applet> [args...]
```

O binário `busybox.elf` é o `busybox-static` aarch64 do Alpine Linux
(musl), extraído do pacote `busybox-static-1.36.1-r31.apk`.

## Applets verificados

echo, printf, true, false, pwd, uname, hostname, date, uptime, nproc,
cat, head, sort, uniq, cut, comm, basename, dirname, seq, expr, test,
mkdir, rmdir, touch, rm, cp, mv, stat, readlink, du, chmod, ln, dd,
base64, md5sum, sha256sum, strings, sleep, sync, which, getopt,
mktemp, free, whoami, id, chown, sh (builtins), kill -l, yes --help.

## Limitações conhecidas

Limitações residuais: `ps` e `df <mount>` (o parsing de `/proc` do BusyBox
falha/corrompe estado com a nossa emulação — falham de forma gracejante),
`sh` com pipes suporta dois caminhos: (1) real — clone() via fork() do host
com TLS restaurado no filho e execve() que chama diretamente o main() do
applet (`EOM_NO_PIPE_EMUL=1`); (2) emulação por ficheiros temporários
(padrão, mais robusta). Binários externos Não-BusyBox não são suportados. `chown` traduz uid/gid 0 para o
utilizador real do macOS. `cp` para destino inexistente foi corrigido.

Correção importante: as trampolines agora usam `x16` como registrador de
patch e preservam `x27`/`x28` do convidado. Isto eliminou a corrupção de
heap que fazia `grep`, `tail`, `wc`, `ls`, `whoami` e `id` falhar.

## Uso rápido

```sh
./build/ElfOnMac ./busybox.elf --list          # lista os 305 applets
./build/ElfOnMac ./busybox.elf echo ola
printf 'echo OLA\nexit\n' | ./build/ElfOnMac ./busybox.elf sh
```

Os logs `[+]` são silenciosos por omissão. Para os ver:
`ELFONMAC_VERBOSE=1 ./build/ElfOnMac ...`.
Para logs de syscalls: `ELFONMAC_DEBUG=1 ...`.

No modo `sh` interativo o prompt exibido é `busybox$ ` (o `#`/`$` do
BusyBox não aparece porque o shell roda via redirecionamento de stdin,
não como processo interativo real com termios).
