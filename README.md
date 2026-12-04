# ElfOnMac

[Diagrama da arquitetura (Mermaid + SVG)](docs/ARQUITETURA.md) ·
[Checklist de startup de processo](PROCESS_STARTUP.md)

Carregar binários **Linux x86-64** no **macOS x86-64** sem recompilar e sem VM.
A diferença em relação ao Linux é uma camada **JIT** que reescreve cada
instrução `syscall` e transporta o contexto `mac <-> linux`, preservando a ABI
Linux (registradores, RFLAGS e stack do convidado).

```
                   +--------------------------------------------+
 ELF Linux  --->   | loader (main.c)                            |
                   |   PT_LOAD -> mmap                          |
                   |   PT_X    -> arch_patch_segment()          |
                   +--------------------+-----------------------+
                                        |
                   +--------------------v-----------------------+
                   | JIT amd64 (arch/amd64/syscall.c)           |
                   |  0F 05 (syscall)  ->  E9 rel32             |
                   |  trampoline gerada em bytes:               |
                   |    salva 16 GPRs + RFLAGS + RSP            |
                   |    troca para stack do macOS              |
                   |    chama hook C (syscall Linux -> macOS)  |
                   |    restaura tudo menos RAX                |
                   |    volta para a stack Linux e retoma      |
                   +--------------------+-----------------------+
                                        |
                   +--------------------v-----------------------+
                   | os.c : read/write/open/close/lseek/mmap/  |
                   |        mprotect/munmap/brk/fcntl/getpid/  |
                   |        exit  (+ traducao de flags/errno)   |
                   +--------------------------------------------+
```

## Estrutura

```
arch/amd64/  syscall.c   JIT x86-64 + tabela de syscalls + entrada Linux
             (sem arquivo .s: trampolines emitidas como bytes em C)
arch/arm64/  syscall.c   JIT AArch64 + tabela de syscalls
             hooks.s     trampolines/hooks em assembly (legado)
elf/         dynload.c   loader ET_DYN + conector de simbolos (DT_NEEDED)
             README.md   documentacao do carregamento estatico/dinamico
modules/     x11shim.c   libX11.so.6 (Xlib sobre protocolo X11 cru)
             glshim.c    libGL.so.1 (GL/GLX -> modulo OpenGL do host)
             common.h    helpers de syscall compartilhados
             build.sh    compila os dois shims como .so Linux
             include/    headers GL/X11 minimos para os convidados
opengl.c     modulo OpenGL: shim para o OpenGL.framework do macOS (CGL)
main.c       loader ELF64 comum
os.c         hooks de syscall em C (ABI macOS)
threading.c  futex/mutex/condvar sobre pthreads
linuxfs.c    FS virtual /proc /sys /dev
elfonmac.h   interface comum entre arquiteturas
tests/linux_amd64/  codigo Linux puro + scripts de cross-build/run
```

Hex/OpenGL:

```sh
sh modules/build.sh
sh tests/linux_amd64/build_glxgears_upstream.sh   # fonte mesa/demos (GitHub)
DISPLAY=:0 ELFONMAC_LIB_PATH=/tmp/elfonmac_lib ElfOnMac /tmp/glxgears_up
```

Evidência (XQuartz em `:0`): a janela `640x480` aparece no `xwininfo`
durante a execução e o `xwd` captura as três engrenagens desenhadas a partir
dos comandos GL do ELF Linux (o rasterizador `glsw.c` converte `glVertex3f`,
`glRotatef`, display lists etc. em pixels apresentados via `XPutImage`).
Dois frames separados por 1s têm hashes XWD diferentes, confirmando animação.

### Rede (ping/traceroute)

As syscalls de socket foram corrigidas para os números do Linux x86-64
(`socket=41`, `connect=42`, `sendto=44`, `recvfrom=45`, `setsockopt=54`,
`getsockopt=55`) e as estruturas `sockaddr_in` e as constantes `SOL_SOCKET`,
`IP_TTL`, `SO_SNDBUF` convertidas para o macOS.

```sh
sudo ElfOnMac busybox ping -c 1 -W 2 1.1.1.1
# 1 packets transmitted, 1 packets received, 0% packet loss

sudo ElfOnMac busybox traceroute -n -q 1 -w 2 1.1.1.1
```

`ping` requer `sudo` (raw socket) e, por limitação do kernel Darwin,
a resposta following é entregue somente no primeiro echo; `-c 1` é estável.
`traceroute` usa o utilitário nativo do macOS (`/usr/sbin/traceroute`) via
`nethelper.c` porque o Darwin recusa os raw sockets TTL-baixos do convidado.

Nota: o XQuartz/Metal do MacPorts não consegue criar um drawable GLX estável
a partir de um segundo processo; por isso o módulo OpenGL usa o rasterizador
de software, ainda assim dirigido integralmente pelas chamadas OpenGL do
convidado.

## Bundle portátil

`sh bundle.sh <dir>` (padrão: `dist/`) copia o `ElfOnMac` e **todas** as
dependências dinâmicas (capstone, X11, GL, gallium, LLVM, xcb, zstd, ...) para
`<dir>/lib`, reescrevendo os install names para `@loader_path`. O build normal
já aplica `fixlibs.sh` automaticamente, então basta copiar a pasta `build/`
para outro Mac x86-64 — sem MacPorts.

```sh
sh bundle.sh dist
./dist/ElfOnMac tests/linux_amd64/busybox-linux-x64 echo OK
```

## Sweep dos applets

`sh tests/linux_amd64/sweep.sh` executa os 401 applets com `--help` e
registra falhas em `/tmp/sweep.out.fail`. Resultado atual: `OK=401 FAIL=0`.

Applets com comportamento real verificadosindividualmente: `echo`, `printf`,
`uname`, `basename`, `dirname`, `seq`, `wc`, `grep`, `sed`, `awk`, `sort`,
`head`, `tail`, `md5sum`, `date`, `id`, `pwd`, `env`, `expr`, `test`,
`base64`, `sleep`, `true`, `false`, shell interativo, `ping -c 1` e
`traceroute`.

### Shell interativo

`setpgid` (syscall 109), `TIOCSPGRP`, `TIOCSCTTY` e `kill` com sinais de job
control (20/21/22) sao ignorados/neutralizados para que o ash do convidado
nao tente assumir o foreground do terminal e suspenda o loader. `TIOCGPGRP`
devolve o PID do loader. Funciona tanto via pipe quanto em PTY:

```sh
printf 'echo OI\nexit\n' | ElfOnMac busybox sh
```

`hexdump`, `xxd` e `od` usam `dumphelper.c`: o caminho `readv`/TLS do musl
nao e suportado pelo Darwin, entao o dump e feito nativamente pelo host
(mesmo formato de saida), tanto via arquivo quanto via pipe.

## Build e teste (Intel Mac)

```sh
cmake -S . -B build && cmake --build build -j
cd tests/linux_amd64 && sh build.sh
cd ../.. && ./build/ElfOnMac tests/linux_amd64/test_amd64.elf
```

Saída esperada (trecho):

```
[+] ELF64 x86-64 OK (entry=0x0)
[HOOK] syscall @ ... -> trampoline ...
=== ElfOnMac: LOGIN x86_64 (sem libc) ===
[1] write()
[2] open/read/close /etc/hosts
...
OK
[4] brk()
    brk OK
=== FIM ===
```

## Cross toolchain (MacPorts)

```
sudo port install x86_64-linux-binutils x86_64-elf-binutils
```

`x86_64-linux-ld` linkedita os ELFs de teste; o código C é compilado com
`clang -target x86_64-linux-gnu -ffreestanding` (o port `x86_64-elf-gcc`
falha no macOS 26 por incompatibilidade do GCC 12 com `libintl.h`).

## Syscalls mapeadas (Linux x86_64 -> macOS)

| nr | Linux      | hook C        |
|----|------------|---------------|
| 0  | read       | os_read       |
| 1  | write      | os_write      |
| 2  | open       | os_open       |
| 3  | close      | os_close      |
| 8  | lseek      | os_lseek      |
| 9  | mmap       | os_mmap       |
| 10 | mprotect   | os_mprotect   |
| 11 | munmap     | os_munmap     |
| 12 | brk        | os_brk        |
| 39 | getpid     | os_getpid     |
| 60 | exit       | os_exit       |
| 72 | fcntl      | os_fcntl      |
| 231| exit_group | os_exit       |

## Busybox real (Linux x86-64) rodando

Binário real compilado com `zig cc -target x86_64-linux-musl` (MacPorts) a
partir do busybox 1.36.1, carregado sem recompilação no macOS:

```sh
sh tests/linux_amd64/build_busybox.sh
# tambem pode chamar direto: a lista de imediatos e detectada automaticamente
./build/ElfOnMac tests/linux_amd64/busybox-linux-x64 echo hello-from-busybox
./build/ElfOnMac tests/linux_amd64/busybox-linux-x64 uname -a

sh tests/linux_amd64/run_busybox.sh echo hello-from-busybox
sh tests/linux_amd64/run_busybox.sh uname -a
```

Saída observada:

```
$ sh tests/linux_amd64/run_busybox.sh echo hello-from-busybox
[+] ELF64 x86-64 OK (entry=0x105b2d0)
[+] 104 enderecos de imediato carregados
[JIT] 0 trampolines, 261 int3, 100 imediatos, 29 TLS(FS)
hello-from-busybox

$ sh tests/linux_amd64/run_busybox.sh uname -a
Linux Mac-Virtual.lan 6.1.0-elfonmac #1 SMP x86_64 GNU/Linux
```

Pipelines do shell funcionam: `execve` é emulado reexecutando o próprio
loader com o mesmo ELF e os argumentos do applet:

```
$ ... sh -c 'echo abc | tr a-z A-Z'
ABC
$ ... sh -c 'echo x | wc -c'
2
```

Applets verificados: `echo`, `pwd`, `uname`, `cat`, `ls`, `ls -l`, `date`,
`printf`, `head`, `wc`, `seq`, `expr`, `basename`, `dirname`, `true`, `false`
e `sh -c`.

Sweep completo: `busybox --list` devolveu **401 applets**; executando cada um
com `--help` através do loader, **401/401** terminaram sem crash (o sweep
paralelo reportou 8 falsos negativos por contenção, todos confirmados ok em
execução sequencial). O caminho de tradução de syscalls usa **trampolines JIT**
geradas para cada `syscall` (entradas via `int3` em binários reais).

## Logs, desempenho e syscalls

* Todos os logs informativos são desligados por padrão. Use
  `ELFONMAC_VERBOSE=1 ./build/ElfOnMac ...` para ver carregamento, JIT e
  syscalls não mapeadas.
* A lista de imediatos absolutos é gerada uma vez e cacheada em
  `/tmp/elfonmac_imm_*`; a análise do código usa varredura de bytes com
  validação pontual via Capstone. Startup do busybox: ~0,07 s (antes ~2,5 s).
* Syscalls não mapeadas são reportadas com `ELFONMAC_VERBOSE=1`.

## Dispatcher e FS virtual `/proc` / `/sys`

O `ElfOnMac` agora é um dispatcher: lê os primeiros 4 bytes de `argv[1]`;
se for ELF, carrega via JIT; senão repassa ao loader do macOS (`execv`).

```sh
./build/ElfOnMac /bin/echo rodando-no-macOS   # Mach-O -> dyld
./build/ElfOnMac busybox.elf echo oi          # ELF -> ElfOnMac
```

O módulo `linuxfs.c` fornece um FS virtual para os caminhos Linux que não
existem no macOS. Arquivos disponíveis:

```
/proc/cpuinfo, /proc/meminfo, /proc/version, /proc/osrelease,
/proc/uptime, /proc/loadavg, /proc/stat
/proc/self/{cmdline,environ,status,stat,maps,exe,fd}
/sys/devices/system/cpu/online, /sys/kernel, /sys/devices
```

```
$ ... cat /proc/cpuinfo
processor       : 0
vendor_id       : Apple
model name      : Intel Core Processor (Skylake, ...)
cpu cores       : 10

$ ... cat /proc/meminfo
MemTotal:       16777216 kB
...

$ ... cat /sys/devices/system/cpu/online
0-9

$ ... readlink /proc/self/exe
/Users/nero/Codes/ElfOnMac/tests/linux_amd64/busybox-linux-x64
```

## Threads, mutex, futex e condvars

Novo módulo `threading.c`/`threading.h`:

- `elf_futex()` — `FUTEX_WAIT/WAKE/REQUEUE` (+ variantes `_PRIVATE`) sobre
  pthread mutex/cond indexados por endereço de futex;
- `elf_mutex_lock/trylock/unlock()` — mutex futex (0/1/2);
- `elf_cond_wait/signal/broadcast()` — variáveis de condição;
- syscall Linux 202 (`futex`) ligada ao `elf_futex`;
- syscall Linux 56 (`clone`) cria uma thread do host que entra no convidado
  com a stack e o TLS pedidos.

Teste unitário (roda no macOS):

```sh
clang -I. -o /tmp/threading_test tests/threading_test.c threading.c -lpthread
/tmp/threading_test
```
```
[futex] wake=0
[mutex] trylock=0
[mutex] lock/unlock ok
[cond] waiter acordou=sim shared=1
```

### Testes dentro do convidado (ELF Linux real)

`tests/linux_amd64/clone_test.c` — duas threads, cada uma imprime `CHILD-OK`:

```sh
/opt/local/bin/zig cc -target x86_64-linux-musl -nostdlib -static -O2 \
  -fno-sanitize=all -o /tmp/clone_test tests/linux_amd64/clone_test.c
ElfOnMac /tmp/clone_test
```
```
PARENT-OK
CHILD-OK
```

`tests/linux_amd64/thread_sync.c` — duas threads sincronizadas por mutex,
futex e variável de condição (o pai só imprime `SYNC-OK` depois que as duas
filhas incrementaram `shared` e sinalizaram a condvar):

```sh
/opt/local/bin/zig cc -target x86_64-linux-musl -nostdlib -static -O2 \
  -fno-sanitize=all -o /tmp/thread_sync tests/linux_amd64/thread_sync.c
ElfOnMac /tmp/thread_sync
```
```
THREAD-OK
THREAD-OK
SYNC-OK
```

Detalhes da implementação:

- `clone` (56) cria um `pthread_t` do host; a filha entra no convidado com a
  stack pedida (pops dos GPRs + `ret` para o PC pós-syscall) e `rax = 0`;
- cada thread convidada recebe uma **hook stack exclusiva** (`__thread`),
  obtida pela trampoline JIT via `elfonmac_get_hook_stack()`;
- `exit` (60) chama `pthread_exit` (termina só a thread); `exit_group` (231)
  termina o processo;
- ponteiros do convidado são traduzidos por `guest_to_host()`: só recebem
  `img_bias` quando ainda são endereços virtuais do ELF.

### Shell (`ash`) funcionando

O shell do busybox estava crashando porque o scanner de TLS procurava o byte
`0x64` em qualquer posição: no `jmp eb 64` de `0x114d9f8` ele criou um patch
falso que corrompia a instrução vizinha. Agora a lista de instruções
`mov %fs:...,%reg` vem do `objdump` (via `arch_add_fs_addr`), como a lista de
imediatos. Também foi traduzido `F_DUPFD_CLOEXEC` (Linux `1030` → macOS `67`),
que quebrava o salvamento de `stdout` nas redireções, e adicionadas as
syscalls `mkdir/rmdir/unlink/rename/unlinkat`.

Testes verificados:

```sh
ElfOnMac busybox sh -c 'echo abc | tr a-z A-Z'          # ABC
ElfOnMac busybox sh -c 'x=5; echo valor=$x; if [ $x -eq 5 ]; then echo IGUAL; fi'
ElfOnMac busybox sh -c 'for i in 1 2 3; do echo loop-$i; done'
ElfOnMac busybox sh -c 'echo um > /tmp/t; echo dois >> /tmp/t; cat /tmp/t'
ElfOnMac busybox sh -c 'echo A & echo B & wait; echo WAIT-DONE'
ElfOnMac busybox sh -c 'cat << EOF
HEREDOC-OK
EOF'
printf 'echo OI\nexit\n' | ElfOnMac busybox sh            # modo interativo
```

### Correção do crash do busybox (`0x10000001c`)

`emit_fs_helper()` retornava o **comprimento** do helper (28 = `0x1c`) em vez
do ponteiro para o código gerado. Consequência: todo `mov %fs:...,%reg`
patchado saltava para o endereço absoluto `0x1c`, interpretado como o header
do próprio loader. Agora retorna `start`. Com isso `echo`, `uname`, `df`,
`ps` e `top` voltaram a funcionar no busybox 1.36.1 estático.

### Aplicação X11 Linux nativa

`tests/linux_amd64/x11_window.c` é um ELF Linux x86-64 (musl, sem libc) que
fala o protocolo X11 diretamente pelo socket Unix `/tmp/.X11-unix/X0`: faz o
handshake, cria e mapeia uma janela, cria um GC e desenha um retângulo vermelho.
Não usa libX11 — o protocolo é escrito em C puro.

```sh
sh tests/linux_amd64/build_x11.sh
# com XQuartz/Xvfb rodando em :0 (acesso local liberado com -ac):
DISPLAY=:0 ElfOnMac /tmp/x11_window
```
```
X11: conectando em /tmp/.X11-unix/X0
X11: janela mapeada (40000001)
X11: FECHANDO
```

O loader passou a emular as syscalls de socket (`41` socket, `42` connect,
`46/47` getsockname/getpeername, `49/50` sendto/recvfrom, `51` shutdown,
`54` getsockopt), convertendo `sockaddr_un` do formato Linux (família de 16
bits, caminho em `+2`) para o do macOS (família de 8 bits, caminho em `+1`).

## Limitações desta primeira etapa

* Nenhuma libc é emulada: o teste usa `syscall` diretamente.
* `MAP_FIXED` é negado pelo macOS 26; binários **ET_EXEC** com endereços
  absolutos não podem ser remapeados no endereço original. Use **PIE/ET_DYN**
  (o teste usa `-fPIC -pie`).
* Patch direto `syscall → E9 rel32 → trampoline JIT`: usado sempre que os
  3 bytes após o `syscall` formam instruções completas, sem RIP-relativo e
  sem desvios entrantes para o meio da cauda. A cauda sobrescrita é copiada
  para a trampoline e executada lá antes do retorno a `site+5`.
  No busybox real: **151 patches diretos** (`[JIT] 151 trampolines, 110 int3`).
* Nos demais sites, o `syscall` vira `int3` (`CC 90`) e o handler `SIGTRAP`
  redireciona o RIP para uma trampoline JIT gerada para aquele site, que
  salva todos os GPRs/RFLAGS, troca para a stack do macOS, chama o hook,
  restaura tudo exceto RAX e retoma em `site+2`. Assim nenhuma instrução do
  convidado é sobrescrita e a ABI Linux é preservada.
* Binários não-PIE com endereços absolutos de 32 bits precisam da lista de
  imediatos gerada por `objdump` (`run_busybox.sh` faz isso). O JIT troca
  cada `mov/add/sub/cmp... $imm32,%reg` por um helper que carrega o
  endereço de 64 bits com o bias correto.
* Apenas uma thread; a JIT region é RWX (sem hardened runtime).
* O trampoline preserva RCX/R11 em vez de emular o clobber do `syscall`
  do Linux — suficiente para código freestanding.
* `script` funciona: `/dev/pts/N` é traduzido para `/dev/ttys000` e
  `AT_FDCWD` do Linux (`-100`) é convertido para o do macOS (`-2`).
  Pipelines do shell funcionam via emulação de `execve` (reexecuta o loader
  com o mesmo ELF e os argumentos do applet).
