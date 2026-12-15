# ElfOnMac

[English](README.md) · **Português (BR)**

Carrega e executa **binários ELF64 Linux no macOS sem VM e sem recompilar o
convidado**. O binário roda nativamente na CPU do host; apenas os pontos de
`syscall`/`svc` são reescritos por uma pequena camada JIT que troca o
contexto entre a ABI Linux do convidado e a ABI macOS do host, traduz a
syscall e retorna ao convidado.

Este documento é o espelho em português de `README.md`.

| Host (macOS) | Convidado (ELF64 Linux) | Estado |
|---|---|---|
| Apple Silicon (`arm64`) | AArch64 / ARM64 | Desenvolvimento ativo; BusyBox verificado (abaixo) |
| Intel (`x86_64`) | x86-64 | Verificado com BusyBox real e convidados X11/GL |

Convidados de outra arquitetura **não** são suportados — não há emulação
de CPU.

```
 ./ElfOnMac assets/busybox.elf echo hello        ./ElfOnMac busybox-linux-x64 echo hello
        │  (Mach-O arm64)                          │  (Mach-O x86-64)
        ▼                                          ▼
   dispatcher src/core/main.c ── não ELF ──► execv() /bin/... (dyld, macOS nativo)
        │ ELF
        ▼
   loader ELF ── PT_LOAD, bias, relocações, stack/TLS do convidado
        │
        ▼
   trampolines JIT ── cada svc #0 / syscall → trampoline por ponto
        │              salva registradores, troca para stack+TLS do host,
        │              chama o hook Linux→macOS, restaura e retoma
        ▼
   src/core/linux_syscalls.c / src/core/os.c ── tradução de syscalls, flags, errno, structs
        ├─ src/fs/linuxfs.c  /proc, /sys, /dev virtuais
        ├─ threading  clone/futex/mutex/condvar sobre pthreads
        └─ elf/dynload.c + modules/  shims .so (libX11, libGL) p/ convidados dinâmicos
```

Veja também: [Arquitetura](docs/ARQUITETURA.md) ·
[Checklist de startup de processo](PROCESS_STARTUP.pt-BR.md) ·
[Carregamento ELF (estático e dinâmico)](elf/README.pt-BR.md) ·
[Guia para agentes e colaboradores](AGENTS.md)

## Build

Requisitos: macOS com as ferramentas de linha de comando do Xcode
(`clang`, `cmake`).

```sh
cmake -S . -B build
cmake --build build -j4
```

Requisitos por arquitetura:

- **Headers/biblioteca X11 (os dois hosts):** na prática obrigatórios
  para compilar `src/graphics/opengl.c` — instale `libx11` (Homebrew:
  `brew install libx11`; MacPorts: `sudo port install xorg-libX11`).
  Sem headers X11 reais o CMake para com erro explícito em vez de pegar
  silenciosamente o stub do Tk.framework do SDK.
- **Host arm64:** nada além do acima para o loader em si. O build também
  linka o framework OpenGL do macOS.
- **Host x86-64:** Capstone é obrigatório (já em `/opt/local` via
  MacPorts):

  ```sh
  sudo port install capstone
  ```

  Sem ele o CMake para com `Capstone nao encontrado`.

Após o link, `scripts/fixlibs.sh` reescreve os install names das dylibs do bundle
para `@loader_path/lib`, então basta copiar a pasta `build/` para outro
Mac da mesma arquitetura.

### Bundle portátil (Macs Intel)

```sh
sh scripts/bundle.sh dist    # builda build/, copia ElfOnMac + todas as dylibs para dist/lib
./dist/ElfOnMac ./assets/busybox.elf echo OK
```

> O `scripts/bundle.sh` lista hoje os caminhos de dylibs do MacPorts usados no
> Intel (`/opt/local/lib`, LLVM em `/opt/local/libexec`) e rebuilda em
> `build/`; ajuste os caminhos em setups Apple Silicon/Homebrew.

## Execução

O `ElfOnMac` é um dispatcher: se `argv[1]` for um binário ELF, ele é
carregado como convidado Linux; caso contrário a invocação é repassada ao
loader do macOS (`execv`), podendo ser usado como lançador transparente.

```sh
# Convidado ARM64 (BusyBox AArch64 do Alpine, na raiz do repo)
./build/ElfOnMac ./assets/busybox.elf echo hello-from-busybox
./build/ElfOnMac ./assets/busybox.elf uname -a
./build/ElfOnMac ./assets/busybox.elf sh -c 'echo abc | tr a-z A-Z'   # ABC
printf 'echo OI\nexit\n' | ./build/ElfOnMac ./assets/busybox.elf sh   # shell (quase) interativo

# Convidado x86-64 (builde primeiro, veja Testes abaixo)
./build/ElfOnMac tests/linux_amd64/busybox-linux-x64 echo hello
./build/ElfOnMac /bin/echo despachado-ao-dyld                  # Mach-O → macOS
```

Os logs informativos são **desligados por padrão**. Chaves úteis:

| Variável | Efeito |
|---|---|
| `ELFONMAC_VERBOSE=1` | progresso do loader/JIT, syscalls não mapeadas |
| `ELFONMAC_DEBUG=1` | rastros de depuração por syscall e subsistema |
| `ELFONMAC_LIB_PATH=<dir>` | onde `elf/dynload.c` procura os shims `.so` do convidado (padrão `/tmp/elfonmac_lib`) |
| `EOM_NO_PTR_RECOVER=1` | desliga os fixups de recuperação de ponteiros do crash handler em `src/core/main.c` |
| `EOM_NO_BRIDGE=1` | desliga a ponte de sinais do convidado (`src/core/linux_syscalls.c`) |

## Como funciona

### Loader (`src/core/main.c`, `elf/dynload.c`)

- Lê os headers ELF64, mapeia os segmentos `PT_LOAD` com um bias de
  carga (o macOS não mapeia os endereços baixos fixos de convidados
  `ET_EXEC` não-PIE, então a imagem é relocalizada e ponteiros absolutos
  são recuperados quando possível), zera o BSS, aplica `PROT_*` a partir
  de `p_flags` e aplica relocações `R_*_RELATIVE`, `IRELATIVE`,
  `GLOB_DAT`/`JUMP_SLOT` e `R_*_64`.
- Para convidados em linkagem dinâmica, `elf/dynload.c` carrega as
  bibliotecas `DT_NEEDED` de `ELFONMAC_LIB_PATH`, resolve símbolos para
  os módulos shim em `modules/` (`libX11.so.6`, `libGL.so.1`) e também
  faz patch dos pontos de syscall deles. No ARM64, o ElfOnMac define
  `LD_BIND_NOW=1` por padrão para convidados dinâmicos quando o host não
  definiu a variável, evitando o caminho defeituoso do resolvedor PLT lazy.
  Userlands dinâmicos (`ld.so`/glibc) e `chroot` emulado são suportados.
- Monta a stack inicial do convidado (`argc`/`argv`/`envp`/`auxv`,
  alinhada a 16 bytes) em uma stack guest dedicada, como a ABI Linux espera; veja
  [PROCESS_STARTUP.pt-BR.md](PROCESS_STARTUP.pt-BR.md).
- Instala um crash handler que despeja todos os registradores do
  convidado com anotação módulo+offset e tenta recuperações (ponteiros
  absolutos não relocalizados, falhas de TLS com TP-lixo) antes de desistir.

### Trampolines JIT de syscall

| | x86-64 (`arch/amd64/syscall.c`) | ARM64 (`arch/arm64/syscall.c`, `arch/arm64/hooks.s`) |
|---|---|---|
| Instrução do convidado | `syscall` (`0F 05`) | `svc #0` |
| Patch | `E9 rel32 → trampoline` direto quando a cauda sobrescrita é segura; senão `CC 90` (`int3`) + redirecionamento via `SIGTRAP` | branch (`B`) para um slot por ponto numa região JIT (`MAP_JIT` + `pthread_jit_write_protect`) |
| Trampoline | gerada como bytes em C; salva 16 GPRs + RFLAGS + RSP do convidado, troca para a stack de hook do host por thread, chama o hook C, restaura tudo exceto RAX e retoma na stack do convidado | assembly em `hooks.s`; monta a save frame na stack do convidado e a copia para a fatia de stack JIT (1 MiB) da thread host chamadora (storage específico de pthread via `eom_jit_stack_top()`; um cursor em `top-16` torna o aninhamento seguro), troca `TPIDR_EL0` host↔convidado, passa o PC de retorno (`svc+4`) e o ponteiro da frame ao `clone` |
| TLS | `arch_prctl(ARCH_SET_FS)` → FS do convidado; fixups de imediatos absolutos para binários não-PIE (varredura de bytes validada com Capstone, com uma passagem opcional do objdump) | `TPIDR_EL0` por thread convidada (`g_thread_guest_tp_good`), com caminho de recuperação no fault handler quando o código convidado observa TP com lixo do host |

### Tradução de syscalls (`src/core/linux_syscalls.c`, `src/core/os.c`)

Cerca de **147 syscalls AArch64** e **121 x86-64** são mapeadas para
equivalentes do macOS (`get_syscall_function()` em cada
`arch/*/syscall.c`), cobrindo arquivos, memória
(`mmap`/`mprotect`/`munmap`/`brk` com tradução de flags Linux), processos,
sinais, sockets (incluindo `sendmmsg` e tradução de família AF_INET6),
`ioctl` (incluindo a neutralização de termios/job control para o shell
convidado não roubar o foreground do terminal) e futexes sobre
`__ulock_*` do Darwin no ARM64. Ponteiros, `errno`,
`struct stat`/`statfs`/`dirent64`/`utsname`/`sigaction` e famílias de
endereço de socket são traduzidos na fronteira; syscalls não mapeadas
retornam `-ENOSYS` e são reportadas com `ELFONMAC_VERBOSE=1`.
Consultas `NETLINK_ROUTE` sintetizam interfaces, endereços e rotas do host,
as regras de roteamento padrão do Linux e um cache de vizinhos inicialmente vazio.
Scripts convidados `#!/bin/sh` e `#!/bin/ash` são reexecutados pelos applets
de shell do BusyBox quando iniciados com `execve`.
`personality` emula os modos Linux e Linux32 para `linux64`/`linux32`, incluindo
os valores correspondentes de `uname -m` no convidado.
Os valores convidados de `ioprio_set/get` são mantidos para `ionice`; como o
macOS não tem escalonador de prioridade de I/O Linux equivalente, isso não
altera o escalonamento do host.

### Filesystem Linux virtual (`src/fs/linuxfs.c`)

Caminhos que não existem no macOS são respondidos sinteticamente:
`/proc/cpuinfo`, `meminfo`, `version`, `osrelease`, `uptime`, `loadavg`,
`stat`, `mounts`, `partitions`, `/proc/diskstats` vazio (nenhum dispositivo
de bloco Linux é exposto), `/proc/self/{cmdline,environ,status,stat,
maps,exe,fd}`, `/proc/<pid>/…` e `/proc/<pid>/task/<tid>/…` (para o
`ps`/`top` do BusyBox funcionar), valores somente leitura em
`/proc/sys/kernel/{hostname,osrelease,ostype,domainname}` para o `sysctl`
do BusyBox, `/sys/devices/system/cpu/online`,
`/sys/kernel`, `/sys/bus/usb/devices` vazio quando nenhum dispositivo USB do
convidado é exposto e traduções de dispositivos (`/dev/pts/N → /dev/ttys000`,
`sdX → diskN`, `loopN → diskN`, `console`).
A hierarquia sintética `/sys` também é materializada temporariamente para que
`chdir`/listagem de diretórios comuns (por exemplo, `brctl show`) a enxerguem.

### Threads (`src/threads/threading.c`, `src/core/linux_syscalls.c`)

O `clone` com `CLONE_VM|CLONE_THREAD` cria um pthread host real que
reentra no convidado com a stack, o TLS e o estado de registradores
pedidos em `svc+4` (para wrappers de `clone`) com `rax/x0 = 0`; cada
thread convidada tem tids virtuais (`gettid`) e semântica
`CLONE_CHILD_CLEARTID` na saída. O `futex` (WAIT/WAKE/REQUEUE e variantes
`_PRIVATE`/`_BITSET`) usa uma fila com uma condição por espera em
`src/threads/threading.c` no x86-64 e `__ulock_wait`/`__ulock_wake` reais do Darwin no
ARM64; `exit` termina só a thread, `exit_group` termina o processo.

### Shims gráficos (`modules/`, `src/graphics/opengl.c`, `src/graphics/glsw.c`)

As `libX11.so.6`/`libGL.so.1` do convidado são fornecidas por
`modules/x11shim.c` (Xlib mínima sobre o protocolo X11 cru) e
`modules/glshim.c` (GL/GLX → módulo OpenGL do host). O lado host
(`src/graphics/opengl.c`, framework OpenGL/CGL do macOS) é apresentado via XQuartz;
como o XQuartz/Metal não cria um drawable GLX estável a partir de um
segundo processo, `src/graphics/glsw.c` contém também um rasterizador de software
dirigido diretamente pelas chamadas GL do convidado. Veja os scripts de
glxgears em `tests/linux_amd64/`.

## Comportamento verificado

- **BusyBox ARM64** (`assets/busybox.elf`, Alpine `busybox-static` 1.36.1):
  `echo`, `printf`, `true`/`false`, `pwd`, `uname`, `date`, `cat`, `head`,
  `sort`, `uniq`, `grep`, `sed`, `awk`, `wc`, `ls`, `mkdir`/`rmdir`,
  `touch`, `cp`, `mv`, `rm`, `stat`, `readlink`, `du`, `chmod`, `ln`, `dd`,
  `base64`, `md5sum`, `sha256sum`, `strings`, `sleep`, `sync`, `which`,
  `free`, `whoami`, `id` (credenciais virtuais com estado), builtins do
  `sh` e pipelines. Para rodar applets:
  `./build/ElfOnMac ./assets/busybox.elf --list` (305 applets).
- **BusyBox x86-64** (`tests/linux_amd64/busybox-linux-x64`, musl, buildado
  com `zig cc`): o sweep completo de applets passa —
  `sh tests/linux_amd64/sweep.sh` reporta `OK=401 FAIL=0` (cada applet
  executado com `--help`). Além disso, `ping -c 1` real (precisa `sudo`
  para o raw socket; o Darwin entrega só o primeiro echo) e `traceroute`
  (via o helper nativo do macOS em `src/net/nethelper.c`, pois o Darwin recusa os
  raw sockets de TTL baixo do convidado).
- **Convidados X11/GL** (x86-64): janela X11 em protocolo cru
  (`tests/linux_amd64/x11_window.c`), widgets e `glxgears` renderizando
  frames GL reais sob o XQuartz em `:0` (hashes de frames diferentes entre
  capturas confirmam a animação).

## Estrutura do repositório

```
src/core/       dispatcher, loader ELF, hooks de syscall e camada host
src/fs/         filesystem Linux virtual
src/threads/    suporte a threads baseado em pthreads
src/net/        netlink e helpers de rede
src/graphics/   OpenGL do host e rasterizador de software
src/helpers/    compatibilidade host e helpers de dump de bytes
*.h             interfaces compartilhadas mantidas na raiz
elf/            loader dinâmico e conector de símbolos
modules/        shims libX11/libGL do convidado
arch/           backends JIT x86-64 e AArch64
tests/          testes host e convidados Linux
docs/           arquitetura e documentação do processo de inicialização
```

## Testes

```sh
# teste unitário de threading do lado host (roda no macOS, exercita src/threads/threading.c)
clang -Iinclude -o /tmp/threading_test tests/threading_test.c src/threads/threading.c -lpthread && /tmp/threading_test
# Ou após o build CMake (threading também no CI macOS e Linux):
ctest --test-dir build --output-on-failure
python3 tests/loader_regression.py build/ElfOnMac

# convidados x86-64 (precisa zig cc p/ x86_64-linux-musl; veja AGENTS.md)
cd tests/linux_amd64 && sh build.sh                 # test_amd64.elf
cd ../.. && ./build/ElfOnMac tests/linux_amd64/test_amd64.elf

sh tests/linux_amd64/build_busybox.sh                # busybox-linux-x64
sh tests/linux_amd64/run_busybox.sh echo hello-from-busybox
sh tests/linux_amd64/sweep.sh                        # 401 applets (--help)

# convidados de thread/futex
clang -target x86_64-linux-musl -nostdlib -static -O2 -fno-sanitize=all \
  -o /tmp/thread_sync tests/linux_amd64/thread_sync.c
./build/ElfOnMac /tmp/thread_sync                    # THREAD-OK / SYNC-OK
```

Sempre envolva execuções do convidado em `timeout` durante o
desenvolvimento — um convidado com falha pode girar no caminho de
recuperação:

```sh
timeout -k 1 10 ./build/ElfOnMac ./assets/busybox.elf echo OK
```

## Limitações conhecidas

- Apenas mesma arquitetura; sem emulação de CPU e sem convidados 32-bit.
- O macOS ≥ 26 recusa `MAP_FIXED` nos endereços absolutos baixos de
  binários `ET_EXEC` x86-64 não-PIE — prefira convidados PIE/`ET_DYN`
  nessa arquitetura; convidados `ET_EXEC` ARM64 são carregados com bias
  mais fixups de recuperação de ponteiros, o que é *best-effort*.
- A região JIT do x86-64 é RWX; nenhuma das arquiteturas funciona sob o
  hardened runtime como está.
- ARM64: o parsing de `ps`/`df <mount>` do `/proc` virtual pode falhar
  graciosamente em vez de crashar; binários externos não-BusyBox dependem
  do suporte a loader dinâmico/chroot descrito acima. No momento da
  escrita, `tests/linux_arm64/hello.elf` falha no caminho de recuperação
  do loader — trate-o como fixture conhecida-quebrada, não como sinal de
  regressão; use `assets/busybox.elf` para smoke tests.
- Confiabilidade ARM64 (medido em Apple Silicon, sweep `--help`):
  o BusyBox passa em ~300/305 applets (dois applets saem com código 2
  legitimamente; restam ~1% de crashes intermitentes). Convidados
  dinâmicos simples funcionam bem (ex.: `python3 -c 'print(1)'` do
  Alpine em ~19/20 execuções). Convidados multithread ainda são
  instáveis: threads `clone` do convidado executam e às vezes
  completam (Python com threads em ~3-9/10 execuções), mas restam
  falhas intermitentes de ponteiro NULL em estruturas do alocador/
  loader do convidado. O spawn de workers do `zig cc` agora funciona
  (eventfd2, tradução de tkill e caps de argv do execve corrigidos),
  mas a compilação ainda não conclui: threads trabalhadoras abortam
  intermitentemente dentro do mallocng do musl (detecção de corrupção
  de heap). O `cc1` do `gcc` (Debian/Alpine) agora vai além (o scan de
  fixup ET_EXEC+interp não corrompe mais dados que não são ponteiros
  e agora cobre `.got`), mas ainda morre na inicialização de builtins
  com um ponteiro NULL/não-biasado, e o `apt-get update` não termina.
  Compilar o kernel Linux dentro do emulador continua, portanto,
  bloqueado pela estabilização de convidados multithread e da classe
  restante de corrupção de realocação/heap no carregamento
  ET_EXEC+interp.
- `scripts/bundle.sh` e os scripts `tests/linux_amd64/*.sh` fixam caminhos do
  MacPorts (`/opt/local`, localização do `zig`) da máquina de
  desenvolvimento.

## Mapa da documentação

| Documento | Conteúdo |
|---|---|
| [docs/ARQUITETURA.md](docs/ARQUITETURA.md) / [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | diagrama de arquitetura e camadas (PT-BR / EN) |
| [PROCESS_STARTUP.pt-BR.md](PROCESS_STARTUP.pt-BR.md) / [PROCESS_STARTUP.md](PROCESS_STARTUP.md) | checklist de startup de processo |
| [elf/README.pt-BR.md](elf/README.pt-BR.md) / [elf/README.md](elf/README.md) | carregamento ELF estático e dinâmico |
| [README-ElfOnMac.md](README-ElfOnMac.md) | notas legadas só-ARM64 (incorporadas a este README) |
| [AGENTS.md](AGENTS.md) | guia para agentes de IA e colaboradores |

## Rootfs, bind mounts e fallback integrado de libc

```sh
./build/ElfOnMac --root ./rootfs \
  --bind "$HOME/Documents:/mnt/documentos" \
  --bind /tmp:/mnt/host-tmp \
  /bin/busybox sh
# Executar ELF dinâmico sem seu runtime Linux:
./build/ElfOnMac --libc-stub ./programa.elf
```

- `--root DIR` (alias `--chroot DIR`) escolhe a raiz convidada; `--bind HOST:GUEST`
  (repetível, também `--bind=HOST:GUEST`) mapeia uma pasta real do host em
  um caminho absoluto convidado. `--bind /caminho/absoluto` usa o mesmo
  caminho no convidado. O diretório pai do destino deve existir; binds
  aninhados usam o prefixo mais específico. As origens devem existir e
  ser diretórios. Os arquivos são compartilhados diretamente, **leitura
  e escrita**, com as permissões do usuário macOS. Trata-se de tradução
  de caminhos, não de mount do kernel nem sandbox de segurança.
  Não execute ELF não confiável nem exponha pastas sensíveis.
  Os binds são preservados no execve. Symlinks seguem o namespace
  convidado e `..` na raiz de um bind volta ao pai convidado.
- Quando o destino de `PT_INTERP` ou a libc nas pastas padrão do convidado
  está ausente, ativa-se a ponte de ABI Linux para libc Darwin.
  O ld.so AArch64 nativo segue preferencial se disponível; a busca
  considera LD_LIBRARY_PATH e RPATH/RUNPATH com $ORIGIN. Outros tokens
  e locais exclusivos do cache do loader não são modelados integralmente. Force com
  `--libc-stub`, desative o fallback automático com `--no-libc-stub`.
  Variável equivalente: `ELFONMAC_LIBC_STUB=1` ou `0`.
- A ponte usa stubs executáveis de ABI Linux e as trampolines de syscall
  para chamar a libc Darwin em um subconjunto explícito: startup,
  construtores/destrutores, alocação, memória/strings, I/O de arquivos,
  printf básico inteiro/string, ambiente e errno. Não substitui toda
  a glibc/musl. FILE Linux, pthread, TLS, IFUNC, relocações COPY/RELR,
  variádicas de ponto flutuante e bibliotecas arbitrárias não são
  suportados. Imports fortes não suportados são rejeitados com diagnóstico;
  instale o runtime Linux real para compatibilidade mais ampla.

Testes de integração nativos: `tests/libc_stub_regression.py`.

## Proteções de estabilidade do host

O ElfOnMac executa instruções nativas dentro de seu processo macOS;
**não é sandbox de segurança nem máquina virtual**. Use somente ELFs
confiáveis. Os limites padrão reduzem esgotamento acidental de recursos:

| Recurso | Padrão |
| --- | --- |
| Mapeamentos dinâmicos por processo | 1 GiB no total, 512 MiB por mapa |
| Imagem ELF principal/interpretador/shim | máximo de 256 MiB (arena principal ARM64 menor) |
| Heap da libc stub por processo | 256 MiB total, 128 MiB por alocação |
| Regiões JIT ARM64 | 64 MiB cumulativos por processo |
| Forks por sessão, inclusive após exec | 32 cumulativos |
| Threads iniciadas por sessão | 64 cumulativas |
| Tempo de CPU por processo | 120 segundos |
| Niceness do host | 5 |

Configure `EOM_MAX_FORKS`, `EOM_MAX_THREADS`, `EOM_CPU_SECONDS` ou
`EOM_NICE` antes de iniciar uma sessão. Os dois primeiros aceitam de 0
(nenhum novo fork/thread) a 256 e 1024. CPU aceita 0 (mantém o limite do
host) a 86400 segundos; niceness de 0 a 19. O `EOM_WALLCLOCK_LIMIT`
opcional se aplica a cada entrada no loader, não à árvore inteira de fork.
Os limites de CPU e memória são por processo, não globais da máquina.

As operações mmap/munmap/mprotect/madvise só alteram regiões registradas.
Exige-se alinhamento à página do host, podendo rejeitar layouts Linux
de 4 KiB em Darwin de 16 KiB. Crescimento/movimentação via mremap ainda
não são implementados. Sinais ficam restritos ao próprio processo e
filhos diretos; sinais de grupo/broadcast são recusados. São escolhas
conservadoras de compatibilidade. Não garantem ausência de kernel panic
ou de esgotamento total de recursos.

Os testes portáveis usam limites pequenos simulados, poucos mapas e
apenas um filho, sem criar cargas destinadas a travar o macOS.

### Execução de processos convidados

`execve` resolve ELFs Linux e cadeias limitadas de interpretadores `#!` no namespace convidado, preserva root/binds e passa os vetores de argumentos/ambiente solicitados. Controles do loader (`EOM_*`, `ELFONMAC_*`, `DYLD_*`) são herdados do host, sem sobrescrita pelo convidado. Alvos nativos não suportados retornam ENOEXEC. Helpers nativos legados de dump/traceroute na entrada são opt-in com `EOM_NATIVE_HELPERS=1` fora de root/binds. O fallback de applets BusyBox independente só vale para caminhos ausentes.

Estados de processos e sinais são traduzidos entre Linux e Darwin, incluindo flags de wait4, estado de saída/parada e máscaras pendentes. Sinais Linux de tempo real não suportados são recusados, não redirecionados a sinais Darwin sem relação.

As duas arquiteturas agora usam a mesma fila futex intraprocesso (WAIT/WAKE, bitset e requeue). Fork limpa os waiters herdados no filho. `set_tid_address` registra o endereço de 32 bits a zerar na saída, e `exit_group` encerra o processo. Palavras futex em MAP_SHARED registrado usam backend separado do kernel para esperas/acordar básicos; bitsets/requeue completos e interrupção por sinais ainda precisam de trabalho.

O estado virtual de UID/GID agora mantém IDs reais, efetivos, salvos e de filesystem, além de até 256 grupos suplementares. ARM64, Intel, auxv e libc stub usam consultas consistentes. O estado é copiado no fork e transportado na reentrada do loader via exec em um registro interno versionado e limitado. IDs salvos passam a ser os efetivos; transições set-ID do host não são emuladas. Essas operações virtuais não elevam nem reduzem permissões Darwin.

O startup Intel agora monta uma stack inicial ELF64 alinhada a 16 bytes, com argv/envp reais, stack de 8 MiB com guard page, AT_RANDOM via arc4random_buf e AT_EXECFN. O teste portável cobre 300 argumentos, layout auxv, vetores vazios e rejeição de overflow. ARM64 também usa arc4random_buf para AT_RANDOM.

As duas arquiteturas agora traduzem comandos fcntl suportados, tipos de locks Linux e flags de estado por um adaptador comum. Comandos desconhecidos são recusados em vez de encaminhados ao Darwin; F_SETOWN é restrito aos processos permitidos pelo loader. O teste portável usa um pipe e um filho para verificar locks.

O registro de threads convidadas agora é reiniciado nos filhos de fork e atribui TIDs virtuais inteiros antes de executar uma nova thread. A criação de threads Intel é explicitamente experimental (`EOM_EXPERIMENTAL_INTEL_THREADS=1`): por padrão retorna ENOSYS enquanto faltam testes nativos integrados dos novos frames de spill por chamada, estado FS por thread, sinais aninhados e joins. O registro de handler SIGTRAP convidado é recusado no Intel para preservar traps do JIT. Threads convidadas ARM64 continuam habilitadas.

O emissor Intel agora usa frames de registradores por chamada abaixo da red zone Linux, stacks de hook por thread, RFLAGS e x87/MMX/SSE preservados via FXSAVE64 e retorno indireto sem clobber de GPR. Loads FS absolutos de 64 bits suportados usam estado por thread e ARCH_GET_FS é suportado. Traps não registrados são entregues como SIGTRAP em vez de syscalls. O código emitido passou em execução concorrente e regressão de registradores/flags/red zone no Linux x86-64; metades superiores AVX, sinais convidados aninhados, outras instruções FS e integração Darwin ainda exigem validação.

A seleção de futex compartilhado acompanha MAP_SHARED no registro VM. No Darwin, __ulock_wait2 com compare-and-wait compartilhado implementa WAIT e WAIT_BITSET de máscara completa; acordar um/todos é suportado, mas a contagem Darwin é aproximada. Máscaras seletivas, acordar N finito maior que um e requeue compartilhado retornam ENOSYS. O teste portável passou no Linux com um filho via fork e futex compartilhado nativo; o backend Darwin ainda precisa ser testado no macOS.

### Execução supervisionada (opcional)

Use `python3 scripts/supervise.py --wall-seconds 120 --rss-mib 1536 --cpu-seconds 90 -- ./build/ElfOnMac /caminho/app.elf`. O supervisor cria um grupo de processos separado, amostra RSS/CPU agregados e encerra o grupo em timeout, interrupção ou saída do líder. Setsid e mudanças de grupo que escapem do grupo são recusados no convidado supervisionado. Os limites são amostrados, páginas compartilhadas podem ser contadas duas vezes, CPU de processos breves pode escapar da amostragem e isso não é sandbox nem implementação interativa de job control. O teste Linux verifica saída, limites de memória/CPU e limpeza de descendentes; integração Darwin ainda não testada.

O loader ELF mínimo de shims aceita tabelas de símbolos GNU hash limitadas sem headers de seção; tanto o shim quanto o linker libc stub suportam relocações relativas compactadas RELR após validar todos os destinos graváveis. Relocações IFUNC/TLS continuam recusadas nesses caminhos mínimos, em vez de tratar o resolver como implementação chamável. Isso não representa compatibilidade completa com o dynamic linker da glibc.
