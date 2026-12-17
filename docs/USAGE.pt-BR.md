# Build e uso

[English](USAGE.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

## Requisitos e compilação

O launcher exige macOS com ferramentas de linha de comando do Xcode, CMake 3.16+, headers/biblioteca X11 reais e o framework OpenGL. Instale `libx11` e `xorgproto` pelo Homebrew (ou pacotes equivalentes do MacPorts); no Intel, também Capstone. Python 3 é necessário para supervisão e integração. O XQuartz exibe os convidados experimentais X11/GL. Use Zig e ferramentas de cross-compilação Linux para fixtures opcionais.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
```

Use `-DCMAKE_OSX_ARCHITECTURES=arm64` ou `x86_64` para um alvo único e execute no Mac correspondente. Builds universais não são suportados. Para dependências em prefixos diferentes, passe `-DCMAKE_PREFIX_PATH="$(brew --prefix)"`. Se a detecção falhar, defina `X11_INCLUDE_DIR`, `X11_LIBRARY`, `X11_PROTO_INCLUDE_DIR` e, no Intel, `CAPSTONE_INCLUDE_DIR` / `CAPSTONE_LIBRARY`. O build rejeita o stub X11 incompleto do Tk.framework.

O build preserva o esquema `@loader_path/lib`. `scripts/bundle.sh` é um auxiliar legado de empacotamento Intel/MacPorts; inspecione as dependências das dylibs com `otool -L` antes de distribuir. Não é um empacotador genérico Homebrew/Apple Silicon validado.

## Interface de execução

```text
ElfOnMac [--root DIR] [--bind HOST:GUEST]... [--net IFACE[,IFACE...]]
         [--block DEV[,DEV...]] [--chroot-hard MODE] [--tmp DIR]
         [--libc-stub | --no-libc-stub] [--] ELF [args...]
```

| Opção | Comportamento |
| --- | --- |
| `--root DIR`, `--chroot DIR` | Traduz caminhos relativos à raiz do convidado |
| `--bind HOST:GUEST`, `--bind=HOST:GUEST` | Mapeamento repetível de diretórios para caminho absoluto do convidado |
| `--bind /absolute/path` | Mapeia o mesmo caminho no host e no convidado |
| `--net IFACE[,IFACE...]` | Expõe apenas estas interfaces do host (`all`, `none`; repetível). Padrão com `--root`: nenhuma; fora dele: todas |
| `--block DEV[,DEV...]` | Expõe apenas estes dispositivos de bloco no `/dev` do convidado (`all`, `none`; repetível). Padrão com `--root`: nenhum |
| `--chroot-hard MODE` | Modo de isolamento: `one-shot` (sem chroot), `userland` (chroot emulado no processo) ou `macos` (`chroot(2)` nativo do macOS, exige root) |
| `--tmp DIR`, `--tmp_path DIR` | Força o diretório `/tmp` do convidado (criado se preciso); vale também dentro de `--root` |
| `--libc-stub` / `--no-libc-stub` | Força / desativa a ponte automática de fallback |
| `-h`, `--help` | Mostra o resumo completo de opções e ambiente |
| `-V`, `--version` | Mostra a versão e a arquitetura alvo |
| `--` | Encerra a leitura das opções do loader |

Opções com valor também aceitam a forma `--opcao=valor`.

`--exec` é um protocolo interno de reentrada usado por `execve`, não a interface pública. Sem root/binds, um alvo inicial não ELF pode ser encaminhado ao `execv` Darwin; o exec convidado não usa esse fallback nativo. O exec convidado resolve cadeias limitadas de shebang (um argumento opcional por interpretador) e transporta argv/envp, root e binds. A entrada inicial espera ELF, não é um executor genérico de scripts.

## Rede

Dentro de `--root`, nenhuma interface do host é exposta sem `--net`; sem raiz, todas continuam visíveis como antes. `--net en4` (ou uma lista separada por vírgula, ou opções repetidas) expõe apenas as interfaces escolhidas em `/proc/net/dev`, `/proc/net/route`, `/sys/class/net` e nas chamadas emuladas de netlink/ioctl, incluindo endereços MAC e contadores de tráfego. `--net all` expõe tudo e `--net none` não expõe nada. O loopback usa o nome Linux `lo` (`--net lo`).

A mesma lista limita o acesso a sockets IP: sem interface permitida, `socket()` IPv4/IPv6 falha com `EACCES`; com exatamente uma interface, o socket é preso a ela via `IP_BOUND_IF`/`IPV6_BOUND_IF`; com várias, `bind` de endereço específico e `connect`/`sendto` são conferidos pelo endereço ou pela rota. Listeners em wildcard com várias interfaces não ficam confinados ao conjunto; use uma única interface para confinamento total. `SO_BINDTODEVICE` é traduzido para o mesmo mecanismo e recusado para interfaces fora da lista. Sockets AF_UNIX não são afetados. É uma política visível ao convidado, não uma barreira de segurança contra o processo convidado, que ainda roda com as permissões do host.

## Dispositivos de bloco

Dentro de `--root`, o `/dev` não tem nós de disco por padrão. `--block all` expõe todos os discos e partições do host como `sd*`; `--block sdb` (ou uma lista separada por vírgula, ou opções repetidas) expõe apenas os nomes escolhidos, e nomear um disco inclui as suas partições. A mesma lista filtrada alimenta `/proc/partitions`, `/sys/block` e `/sys/class/block`, então `lsblk` e `blkid` só enxergam o que foi permitido. `/dev/pts` fica vazio: os slaves de pty são resolvidos sob demanda pelos hooks de pty.

## Chroot nativo (chroot-hard)

`--chroot-hard MODE` escolhe como o sistema de arquivos do convidado é apresentado. `one-shot` roda sem chroot nenhum (caminhos do host, sem `--root`); `userland` é o chroot emulado dentro do processo (a tradução de caminhos normal do `--root`); `macos` usa o `chroot(2)` real do macOS (exige root e `--root`, e não pode ser combinado com `--bind`). No modo `macos` o alvo pode ser um comando Mach-O nativo em vez de ELF: ele é executado com `execv` dentro da raiz (padrão `/bin/sh`).

## Rootfs e libc

Use rootfs da ISA do host. As origens dos binds devem ser diretórios reais; os pais dos destinos convidados devem existir. Mapeamentos aninhados usam o maior prefixo; symlinks e navegação para o pai são resolvidos no namespace convidado. Binds são leitura/escrita com as permissões do usuário do host. A entrada inicial pode manter um caminho ELF existente no host quando o alvo mapeado não existe. Não trate root/bind como uma barreira de segurança.

```sh
mkdir -p "$HOME/elfonmac-share" ./rootfs/mnt
python3 scripts/supervise.py --wall-seconds 30 -- \
  ./build/ElfOnMac --root ./rootfs \
  --bind "$HOME/elfonmac-share:/mnt/shared" /bin/busybox ls /mnt/shared

python3 scripts/supervise.py --wall-seconds 10 -- \
  ./build/ElfOnMac --libc-stub ./program.elf
```

A busca pelo runtime considera diretórios padrão, `LD_LIBRARY_PATH` e RPATH/RUNPATH com `$ORIGIN`; tokens desconhecidos e caminhos presentes apenas no cache do loader não são completamente modelados. Prefira um interpretador/libc Linux compatível. Consulte os [internals ELF](../src/lib/core/elf/README.pt-BR.md).

## Isolamento do chroot

Sem `--root` o convidado roda como um processo macOS normal: enxerga `/dev`, `/tmp`, a tabela de mounts, a lista de processos e as interfaces de rede do host. `/proc` e `/sys` continuam sintetizados para binários Linux, e `--tmp`/`--net` podem sobrepor os padrões explicitamente.

Com `--root DIR` o convidado fica restrito a `DIR` mais os binds declarados:

- **Caminhos**: caminhos absolutos do convidado resolvem sob `DIR`; binds vencem pelo maior prefixo; `/Users/<user>` é traduzido para `/home/<user>` (e `HOME` é reescrito).
- **/dev**: diretório sintético (estável por raiz, em `/tmp/eom.dev.<hash>`) com os devices do host em nomes Linux: `null`, `zero`, `full`, `random`, `urandom`, `tty`, `console`, `ptmx`, `pts/N` (mapeado para `ttysNNN`), `stdin`/`stdout`/`stderr` e aliases `sd[a-z][N]` para `/dev/disk*`. O conteúdo de `/dev` do rootfs não aparece.
- **/tmp**: o `DIR/tmp` do rootfs por padrão; `--tmp DIR2` força `DIR2` (também fora do chroot).
- **Mounts**: `/proc/mounts`, `/proc/self/mounts` e `/proc/<pid>/mountinfo` listam apenas `/dev/root /` e os binds, nunca a tabela de mounts do host.
- **Processos**: `/proc` lista apenas os processos da sessão do convidado (mais o pid 1 virtual), e `/proc/<pid>` de processos do host não é materializado.
- **Blocks**: `/proc/partitions` e `/sys/block` derivam do `/dev` mapeado (`sd*`), não dos discos do host.
- **Credenciais**: os arquivos de status do `/proc` reportam uid/gid 0 (root); `id`, `setuid` e afins usam a camada de credenciais virtuais.
- **Rede**: governada por `--net` (padrão: nenhuma dentro de `--root`).

Essa emulação é uma camada de conveniência, não uma barreira de segurança: binds e permissões do usuário do host continuam valendo.

## Ambiente e diagnóstico

Flags booleanas de debug geralmente são verificadas pela presença; remova a variável para desativar. Não suponha que definir zero desative a flag.

| Configuração | Finalidade |
| --- | --- |
| **Comportamento do convidado** | |
| `ELFONMAC_LIB_PATH` | Diretório de shims Linux (padrão /tmp/elfonmac_lib) |
| `ELFONMAC_LIBC_STUB=1` ou `0` | Força ou desativa fallback |
| `ELFONMAC_GUEST_PAGE_SIZE` | Tamanho de página informado ao convidado, potência de dois entre 4096 e 65536; não muda alinhamento do host |
| `EOM_HWCAP` | Valor de HWCAP informado ao convidado |
| `EOM_LINUX_PERSONALITY` | Personality Linux (8 = armv8l) |
| `EOM_GUEST_IOPRIO` | ioprio virtual do processo convidado |
| `EOM_GUEST_NO_NEW_PRIVS` | Estado virtual de no_new_privs |
| `EOM_TMP_DIR` | Diretório temporário do convidado compartilhado entre execs |
| `EOM_NATIVE_HELPERS=1` | Usa helpers legados do host (dump/traceroute) fora de root/binds |
| `EOM_INPROC_EXEC=1` | Força exec em processo |
| `EOM_NO_INPROC_EXEC=1` | Desativa exec em processo (é o padrão dentro de chroots) |
| `EOM_BLOCK_SIGCHLD=1` | Semântica POSIX estrita da máscara de SIGCHLD |
| `EOM_NO_SIGALTSTACK=1` | Não expõe a pilha alternativa de sinais do convidado |
| `EOM_SYS_LAZY=1` | Materializa `/sys` sob demanda |
| `EOM_DEMAND_STACK=1` | Pilhas do convidado crescidas sob demanda |
| `EOM_JIT_WRITE_OPEN=1` | Mantém a região JIT gravável |
| `ELFONMAC_NOBRK=1` | Desativa crescimento do heap via brk |
| `ELFONMAC_FIXADDR` | Força a base da imagem do convidado |
| `ELFONMAC_DIRECT_PATCH=1` | Patcheia os sites de svc no lugar |
| `ELFONMAC_NO_IMM=1` | Pula os fixups de endereço absoluto |
| `ELFONMAC_IMM_ADDRS` | Sites extras de endereço absoluto |
| `EOM_SCAN_DATA_ALL=1` | Varre todos os segmentos de dados por fixups de ponteiro |
| **Limites e supervisão** | |
| `EOM_MAX_FORKS` | 32 tokens vitalícios; 0-256 |
| `EOM_MAX_THREADS` | 64 tokens vitalícios; 0-1024 |
| `EOM_CPU_SECONDS` | Teto de CPU por processo |
| `EOM_WALLCLOCK_LIMIT` | Limite de relógio de parede em segundos |
| `EOM_NICE` | Niceness aplicada aos processos do convidado |
| `EOM_PROGRESS_REPORT` | Intervalo de relatório de progresso em segundos |
| `EOM_SUPERVISED` | Interno: rodando sob o supervisor |
| `EOM_SESSION_FD` | Interno: descritor de sessão compartilhado |
| **Logs e diagnóstico** | |
| `ELFONMAC_VERBOSE=1` | Progresso loader/JIT e chamadas não mapeadas |
| `ELFONMAC_DEBUG=1` | Rastros de syscalls e subsistemas |
| `ELFONMAC_ALLDBG=1` | Todas as flags de debug |
| `ELFONMAC_DYNDBG=1` | Rastros do loader dinâmico |
| `ELFONMAC_FIXDBG=1` | Rastros de fixup de endereço |
| `ELFONMAC_IMMDBG=1` | Rastros de fixup de imediatos |
| `ELFONMAC_RELDBG=1` | Rastros de relocação |
| `ELFONMAC_NETDBG=1` | Rastros de rede |
| `ELFONMAC_GLTEST=1` | Clear de teste do OpenGL |
| `LFS_DEBUG=1` | Rastros do filesystem virtual |
| `EOM_DEBUG_SYS=1` | Rastros da tabela de syscalls |
| `EOM_DEBUG_EXEC=1` | Rastreia clone/execve/pipe2/dispatch |
| `EOM_DEBUG_ABORT=1` | Rastreia o caminho abort() do convidado |
| `EOM_DEBUG_MMAP=1` | Rastreia execução e mapeamentos |
| `EOM_DEBUG_REPAIR=1` | Rastros de reparo de ponteiros |
| `EOM_DEBUG_SYMS=1` | Rastros da tabela de símbolos ELF |
| `EOM_DEBUG_X18=1` | Rastros do stub de x18 |
| `EOM_DEBUG_CC1SLOT=1` | Rastros de slots da stack do cc1 |
| `EOM_DEMAND_DEBUG=1` | Rastros de paginação sob demanda |
| `EOM_JITDBG=1` | Rastros de slots JIT |
| `EOM_FUTEX_DEBUG=1` | Rastros de waiter/wake do futex |
| `EOM_TRACE_SYSCALL=1` | Rastreia todas as syscalls do convidado |
| `EOM_TRACE_ALLOC=1` | Rastreia alocações do convidado |
| `EOM_SPIN_DUMP=N` | Despeja registradores em spin após N segundos |
| `EOM_CRASH_FULL=1` | Dump completo de registradores no crash |
| `EOM_CRASH_KEEP_SEGV=1` | Mantém o handler do loader para SEGV/BUS/ILL |
| **Substituições de estabilidade (diagnóstico)** | |
| `EOM_NO_PTR_RECOVER=1` | Desativa recuperação de ponteiros do crash handler |
| `EOM_NO_PTR_BOUND_FIXUP=1` | Desativa fixup de ponteiro de imagem delimitado |
| `EOM_NO_TP_RECOVER=1` | Desativa a recuperação de TP-lixo |
| `EOM_NO_BRIDGE=1` | Desativa a ponte de sinais do convidado |
| `EOM_NO_ETEXEC_FIXUP=1` | Desativa fixups de relocação de ET_EXEC |
| `EOM_PC_STREAK_CAP=N` | Teto de falhas repetidas no mesmo PC |
| `EOM_NO_X18_STUB=1` | Desativa o stub de retomada de x18 |
| `EOM_NO_THREADS=1` | Faz a criação de thread falhar com EAGAIN |
| `EOM_IGNORE_SIGCHLD=1` | Instala SIG_IGN para SIGCHLD |
| **JIT / x18** | |
| `EOM_X18_REWRITE=1` | Habilita o rewriter legado de x18 |
| `EOM_X18_SHADOW=0` | Desativa os trampolins de shadow de x18 |
| `EOM_X18_REWRITE_LIBS=1` | Aplica o rewriter às bibliotecas |
| `EOM_X18_REWRITE_DEBUG=1` | Rastros do rewriter |
| `EOM_X18_NO_CACHE=1` | Desativa o cache da lista de patches do rewriter |
| **Ferramentas avançadas de layout/debug** | |
| `EOM_FIXED_LAYOUT=1` | Layout determinístico do convidado |
| `EOM_GUARD_SEM=1` | Protege a página do campo sem_t (com SEM_ADDR) |
| `EOM_GUARD_SEM_ADDR` | Endereço absoluto do campo protegido |
| `EOM_GUARD_UCTX=1` | Protege páginas do ucontext durante handlers |
| `EOM_HW_WATCH_ADDR` | Arma watchpoint de hardware desde o início |
| `EOM_HW_WATCH_TPOFF` | Arma em TP+OFF (com sinal) no init da thread |
| `EOM_HW_WATCH=1` | Arma no endereço do campo localizado |
| `EOM_HW_WATCH_ABS` | Arma watchpoint no offset OFF da imagem |
| `EOM_HW_WATCH_EXTRA` | Segundo slot de watchpoint (só x86-64) |
| `EOM_LOCK_REPAIR=1` | Libera estado impossível de lock INT_MIN |
| `EOM_COND_POLL_MS=N` | Esperas de condvar retornam wakeup espúrio após N ms |
| `EOM_RESUME_CLOBBER_X16=1` | Retoma sinais sacrificando x16 |
| `EOM_SKIP_HANDLER=1` | Pula a execução de handlers do convidado |
| `EOM_SKIP_FUTEX_WAKE=1` | Ignora chamadas de futex wake |
| `EOM_ALLOC_CHECK=1` | Canários de alocação |

Variáveis padrão herdam o valor do host: `HOME`, `TMPDIR`, `DISPLAY`, `LD_LIBRARY_PATH`, `LD_BIND_NOW`, `POSIXLY_CORRECT`.

`EOM_SESSION_FD`, `EOM_CRED_STATE`, `EOM_TMP_DIR` e `EOM_SUPERVISED` são controles internos, não configurações de usuário. O adaptador exec reserva `EOM_*`, `ELFONMAC_*` e `DYLD_*` contra substituições no envp convidado. Não é uma barreira de segurança.

## Limites de recursos e testes seguros

| Limite | Padrão / faixa |
| --- | --- |
| VM dinâmica por processo convidado | 1 GiB total / 512 MiB por mapeamento |
| Imagem principal/interpretador/shim | Máximo 256 MiB; arena principal ARM64 pode ser menor |
| Heap libc fallback | 256 MiB total / 128 MiB por alocação |
| Alocação JIT ARM64 | 64 MiB cumulativos |
| `EOM_MAX_FORKS` | 32 tokens vitalícios; 0–256 |
| `EOM_MAX_THREADS` | 64 tokens vitalícios; 0–1024 |
| `EOM_CPU_SECONDS` | 120 segundos de CPU por processo; 0 mantém limite host, máximo 86400 |
| `EOM_NICE` | 5; 0–19, nunca eleva prioridade existente |
| `EOM_WALLCLOCK_LIMIT` | Watchdog opcional por entrada do loader, 1–86400 segundos |

Tokens de fork/thread são cumulativos na sessão e sobrevivem à reentrada. Limites de VM e libc são por processo, não agregados da máquina. Hooks destrutivos verificam intervalos pertencentes ao convidado; instruções nativas não são restringidas por essas verificações.

```sh
python3 scripts/supervise.py --wall-seconds 120 --rss-mib 1536 \
  --cpu-seconds 90 -- ./build/ElfOnMac ./program.elf
```

O supervisor opcional cria um grupo de processos, amostra RSS/CPU e encerra o grupo ao atingir timeout, limite, interrupção ou saída do líder. Páginas compartilhadas podem ser contadas várias vezes; filhos breves podem escapar da amostragem de CPU. Mudanças de grupo/sessão do convidado supervisionado são restringidas; job control interativo é incompleto. Não é sandbox, limite rígido de memória ou garantia contra falhas do host. Sempre limite os testes e não execute ELFs não confiáveis nem testes que esgotem recursos do host.

## Gráficos

Com XQuartz ativo, compile os shims experimentais x86-64 com `ZIG=/path/to/zig sh src/lib/bind/build.sh`. A saída padrão é `/tmp/elfonmac_lib`. Consulte [Testes](TESTING.pt-BR.md) e [Compatibilidade](COMPATIBILITY.pt-BR.md).
