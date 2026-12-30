# Build e uso

[English](USAGE.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

## Requisitos e compilação

O launcher exige macOS com ferramentas de linha de comando do Xcode, CMake 3.16+, headers/biblioteca X11 reais e o framework OpenGL. Instale `libx11` e `xorgproto` pelo Homebrew (ou pacotes equivalentes do MacPorts); no Intel, também Capstone. Python 3 é necessário para supervisão e integração. O XQuartz exibe os convidados experimentais X11/GL. Use Zig e ferramentas de cross-compilação Linux para fixtures opcionais.

```sh
cmake --preset arm64 && cmake --build --preset arm64   # build/     (nativo)
cmake --preset x64   && cmake --build --preset x64     # build-x64/ (x86_64)
```

O `CMakePresets.json` padroniza os dois builds locais (`cmake --preset` exige CMake 3.19+); `cmake -S . -B <dir>` continua funcionando. Outros switches do CMake: `-DEOM_ENABLE_HVF=OFF` (desativa o runner HVF experimental), `-DEOM_PORTABLE_TESTS_ONLY=ON` (só regressões de host) e `-DEOM_TEST_SANITIZERS=ON` (ASan/UBSan nos testes portáveis).

Para montar o app universal em `dist/ElfOnDarwin.app`, compile os dois presets e combine-os:

```sh
scripts/universal-bundle.sh
```

O script lê `build/` (arm64) e `build-x64/` (x86_64) por padrão - sobrescreva com `EOM_ARM64_BUILD_DIR`/`EOM_X86_64_BUILD_DIR` - compila os módulos do convidado quando necessário, copia-os por ISA para `Contents/MacOS/modules/<isa>/{gpu,va,libc}`, combina o launcher e cada dylib empacotada com `lipo`, reescreve os install names para `@loader_path` e assina (ad-hoc) com os entitlements do launcher. Uma dylib necessária às duas fatias vira universal; uma usada por uma única fatia (o Capstone aqui é arm64-only) permanece thin, o que é válido dentro de um app universal. Fatias ausentes são procuradas em `EOM_UNIVERSAL_LIB_DIRS` (padrão `/opt/X11/lib /opt/local/lib /opt/homebrew/lib /usr/local/lib`).

Cada diretório de build precisa conter `eom`; as dependências `lib/*.dylib` vêm dos diretórios de build ou dos diretórios de fallback. Valide o bundle nos dois hosts antes de distribuir. O build rejeita o stub X11 incompleto do Tk.framework.

O build preserva o esquema `@loader_path/lib`. `scripts/bundle.sh` é um auxiliar legado de empacotamento Intel/MacPorts; inspecione as dependências das dylibs com `otool -L` antes de distribuir.

## Interface de execução

```text
eom [--root DIR] [--no-root] [--bind HOST:GUEST]... [--x11[=MODO]] [--pulseaudio] [--wayland] [--gpu] [--vaapi] [--sensors]
         [--usb] [--gamepad] [--serial]
         [--net IFACE[,IFACE...]] [--block DEV[,DEV...]]
         [--backend native|fex|rosetta|hvf]
         [--no-rosetta]
         [--chroot-hard MODE] [--tmp DIR]
         [--libc-stub | --no-libc-stub] [--] ELF [args...]
```

| Opção | Comportamento |
| --- | --- |
| `--root DIR`, `--chroot DIR` | Traduz caminhos relativos à raiz do convidado |
| `--no-root` | Encaminha uid/gid/grupos do usuário que iniciou o launcher em vez de apresentar o `--root` como uid/gid 0 |
| `--bind HOST:GUEST`, `--bind=HOST:GUEST` | Mapeamento repetível de diretórios para caminho absoluto do convidado |
| `--bind /absolute/path` | Mapeia o mesmo caminho no host e no convidado |
| `--x11[=MODO]` | Verifica e encaminha X11. `MODO` é `xquartz` (padrão: o display do host indicado por `DISPLAY`), `auto` (prefere o `eomxserver` compartilhado quando disponível) ou `embedded` (inicia ou reutiliza o `eomxserver` compartilhado). Expõe no `--root` o socket e o `XAUTHORITY`; aborta antes do convidado se o display não abrir. Aplicativos gráficos usam por padrão os shims da GPU do host (OpenGL CGL da Apple e Vulkan via MoltenVK/KosmicKrisp) quando disponíveis; `EOM_NO_GPU=1` mantém o Mesa do convidado |
| `--pulseaudio` | Verifica o servidor PulseAudio (socket Unix de `PULSE_SERVER`, `PULSE_RUNTIME_PATH` ou `XDG_RUNTIME_DIR`) com `PULSE_COOKIE`, mascara o socket em `/dev/pulseaudio/native` com cookie e configuração do cliente e os encaminha; aborta antes do convidado se o servidor não responder |
| `--wayland` | Encontra um compositor Wayland em execução (Cocoa-Way por padrão), mascara o socket em `/dev/wayland/<nome>` e define um `WAYLAND_DISPLAY` absoluto no convidado (também seleciona o driver Wayland do SDL quando `SDL_VIDEODRIVER` não está definido); aborta antes do convidado se nenhum socket for encontrado |
| `--gpu` | Monta os shims gráficos em `/run/eom/gl`, ativa o OpenGL/OpenCL na GPU do host e expõe Vulkan/MoltenVK e OpenAL quando presentes. Usa `ELFONMAC_LIB_PATH` ou `modules/gpu` ao lado do launcher. Implícito em `--x11` a menos que `EOM_NO_GPU=1`; `VK_ICD_FILENAMES`/`VK_DRIVER_FILES` escolhem um ICD Vulkan específico (MoltenVK ou KosmicKrisp) |
| `--vaapi` | Monta os shims em `/run/eom/vaapi` e configura o libva para carregar o driver VideoToolbox. Usa `modules/va` ao lado do launcher ou `ELFONMAC_VAAPI_LIB_PATH` |
| `--sensors` | Expõe sensores do host no `/sys` do convidado: a bateria em `/sys/class/power_supply` e temperaturas/ventoinhas do AppleSMC em `/sys/class/hwmon/hwmon0` (`applesmc`). Desligado por padrão; sem ele nenhuma das árvores é gerada |
| `--usb` | Enumera dispositivos USB do host em `/dev/bus/usb` e `/sys/bus/usb/devices`; expõe transferências usbdevfs control/bulk/interrupt/isochronous e URBs via IOKit. A captura/posse pode falhar se o macOS ou outro processo já controlar o dispositivo |
| `--gamepad` | Expõe controles HID compatíveis como dispositivos Linux `/dev/input/eventN` e uma interface joydev em `/dev/input/jsN` com eixos escalados para valores com sinal de 16 bits. Também ativa `--usb`; o mapeamento completo de capacidades/calibração e a validação com hardware ainda estão incompletos |
| `--serial` | Mapeia portas host `/dev/cu.*` reconhecidas como USB/serial/modem para `/dev/ttyUSBn` ou `/dev/ttyACMn` e inclui esses nós virtuais na listagem de `/dev` do convidado. A enumeração é um snapshot na inicialização e identifica padrões comuns nos nomes USB/serial |
| `--net IFACE[,IFACE...]` | Expõe apenas estas interfaces do host (`all`, `none`; repetível). Padrão com `--root`: nenhuma; fora dele: todas |
| `--block DEV[,DEV...]` | Expõe apenas estes dispositivos de bloco no `/dev` do convidado (`all`, `none`; repetível). Padrão com `--root`: nenhum |
| `--backend native\|fex\|unicorn\|rosetta\|hvf` | Seleciona a engine. `unicorn` seleciona o caminho estático experimental i386/PPC; veja [Motores](ENGINES.pt-BR.md). `native` é o padrão e mantém o roteamento automático; `fex` seleciona FEXCore para convidados x86-64 ELF64 no Apple Silicon (`EOM_FEXCORE_PATH` pode apontar para `libeomfex.dylib`); `rosetta` força a fatia x86-64 deste launcher universal via Rosetta do macOS. `hvf` seleciona o runner experimental ARM64 sobre Hypervisor.framework e aceita apenas `--root`/`--chroot` |
| `--no-rosetta` | Desativa o roteamento automático de convidados x86-64 no Apple Silicon; conflita com `--backend=rosetta` explícito. O roteamento automático exige a fatia x86-64 no launcher universal e Rosetta disponível |
| `--chroot-hard MODE` | Modo de isolamento: `one-shot` (sem chroot), `userland` (chroot emulado no processo) ou `macos` (`chroot(2)` nativo do macOS, exige root) |
| `--tmp DIR`, `--tmp_path DIR` | Força o diretório `/tmp` do convidado (criado se preciso); vale também dentro de `--root` |
| `--libc-stub` / `--no-libc-stub` | Força / desativa a ponte automática de fallback |
| `-h`, `--help` | Mostra o resumo completo de opções e ambiente |
| `-V`, `--version` | Mostra a versão e a arquitetura alvo |
| `--` | Encerra a leitura das opções do loader |

Opções com valor também aceitam a forma `--opcao=valor`.

FEX é experimental; testes históricos BusyBox x86-64 não validam Steam. Novos caminhos estáticos FEX i386 e Unicorn i386/PPC32/PPC64 estão em [Motores](ENGINES.pt-BR.md), incluindo SDK e limitações. ELF32 dinâmico e runtime/container Steam continuam sem suporte. O Rosetta
traduz o processo macOS x86-64 do ElfOnMac; ele não executa ELF Linux
diretamente.

No Apple Silicon, habilite o adaptador opcional durante a configuração:

```sh
cmake -S . -B build \
  -DMOM_FEXCORE_ROOT=/caminho/para/FEX-darwin \
  -DMOM_FEXCORE_BUILD=/caminho/para/FEX-build
cmake --build build --target eom_cli eomfex
./build/eom --backend=fex --root ./assets/eom-alpine-x64 \
  /bin/busybox echo FEX-OK
```

`EOM_FEXCORE_PATH` pode sobrescrever o local padrão de `libeomfex.dylib`. O
caminho Rosetta exige um launcher universal com fatias ARM64 e x86-64; a fatia
x86-64 e suas dylibs são executadas pelo Rosetta do macOS.

O encaminhamento USB e de controles é opt-in. O backend USB usa IOKit e pode
precisar de acesso exclusivo ao dispositivo; as regressões com backend falso
não validam transferências em hardware. O serial usa diretamente o endpoint
`/dev/cu.*` do host e segue as permissões do macOS.

Com o XQuartz aberto, use `--x11` para iniciar um aplicativo X11 em uma raiz
emulada. Por exemplo, com o HardInfo2 e um pacote de fontes como `font-dejavu`
instalados na raiz Alpine. Se essa raiz tiver o wrapper de compatibilidade
do HardInfo2, inicie pelo shell do convidado:

```sh
./build/eom --root assets/eom-alpine --x11 /bin/sh \
  -c 'hardinfo2 --skip-benchmarks'
```

Nas versões do Alpine que usam Glycin com Bubblewrap, o wrapper seleciona uma
versão compatível do GdkPixbuf para o HardInfo2. Chamar `/usr/bin/hardinfo2`
diretamente ignora o wrapper. A criação de namespaces é rejeitada com
`EPERM`; `--root` e `--bind` não fornecem o isolamento dos namespaces Linux.

O HardInfo2 lê o modelo do Mac e, nos hosts com bateria, a carga e o estado
da alimentação elétrica no `/sys` sintético da sessão. Os dados de rede e
de dispositivos de bloco seguem as opções `--net` e `--block`.

`--exec` é um protocolo interno de reentrada usado por `execve`, não a interface pública. Sem root/binds, um alvo inicial não ELF pode ser encaminhado ao `execv` Darwin; o exec convidado não usa esse fallback nativo. O exec convidado resolve cadeias limitadas de shebang (um argumento opcional por interpretador) e transporta argv/envp, root e binds. A entrada inicial espera ELF, não é um executor genérico de scripts.

## Rede

Dentro de `--root`, nenhuma interface do host é exposta sem `--net`; sem raiz, todas continuam visíveis como antes. `--net en4` (ou uma lista separada por vírgula, ou opções repetidas) expõe apenas as interfaces escolhidas em `/proc/net/dev`, `/proc/net/route`, `/sys/class/net` e nas chamadas emuladas de netlink/ioctl, incluindo endereços MAC e contadores de tráfego. `--net all` expõe tudo e `--net none` não expõe nada. O loopback usa o nome Linux `lo` (`--net lo`).

Os hooks nativos de syscall também negam sockets IP quando a allowlist está vazia, prendem sockets à interface quando apenas uma é selecionada e verificam a interface de rota/origem em connect/send e binds explícitos. Com várias interfaces selecionadas, listeners wildcard são negados porque este caminho não consegue prender um socket Darwin a várias interfaces. Isso é mediação no processo, não um namespace de rede do kernel nem uma fronteira de segurança; APIs host não mediadas e corridas não são cobertas.

A mesma lista limita o acesso a sockets IP: sem interface permitida, `socket()` IPv4/IPv6 falha com `EACCES`; com exatamente uma interface, o socket é preso a ela via `IP_BOUND_IF`/`IPV6_BOUND_IF`; com várias, `bind` de endereço específico e `connect`/`sendto` são conferidos pelo endereço ou pela rota, enquanto listeners wildcard são recusados. `SO_BINDTODEVICE` é traduzido para o mesmo mecanismo e recusado para interfaces fora da lista. Sockets AF_UNIX não são afetados. É uma política visível ao convidado, não uma barreira de segurança contra o processo convidado, que ainda roda com as permissões do host.

## Dispositivos de bloco

Dentro de `--root`, o `/dev` não tem nós de disco por padrão. `--block all` expõe todos os discos e partições do host como `sd*`; `--block sdb` (ou uma lista separada por vírgula, ou opções repetidas) expõe apenas os nomes escolhidos, e nomear um disco inclui as suas partições. A mesma lista filtrada alimenta `/proc/partitions`, `/sys/block` e `/sys/class/block`, então `lsblk` e `blkid` só enxergam o que foi permitido. `/dev/pts` fica vazio: os slaves de pty são resolvidos sob demanda pelos hooks de pty.

## Chroot nativo (chroot-hard)

`--chroot-hard MODE` escolhe como o sistema de arquivos do convidado é apresentado. `one-shot` roda sem chroot nenhum (caminhos do host, sem `--root`); `userland` é o chroot emulado dentro do processo (a tradução de caminhos normal do `--root`); `macos` usa o `chroot(2)` real do macOS (exige root e `--root`, e não pode ser combinado com `--bind`). No modo `macos` o alvo pode ser um comando Mach-O nativo em vez de ELF: ele é executado com `execv` dentro da raiz (padrão `/bin/sh`).

## Rootfs e libc

Use rootfs da ISA do host. As origens dos binds devem ser diretórios reais; os pais dos destinos convidados devem existir. Mapeamentos aninhados usam o maior prefixo; symlinks e navegação para o pai são resolvidos no namespace convidado. Binds são leitura/escrita com as permissões do usuário do host. Para arquivos de rootfs Alpine, o EOM restaura UID, GID e modo do pacote a partir de `/lib/apk/db/installed` quando a extração no host não preservou esses metadados; isso não fornece isolamento por namespaces Linux. A entrada inicial pode manter um caminho ELF existente no host quando o alvo mapeado não existe. Não trate root/bind como uma barreira de segurança.

```sh
mkdir -p "$HOME/elfonmac-share" ./rootfs/mnt
python3 scripts/supervise.py --wall-seconds 30 -- \
  ./build/eom --root ./rootfs \
  --bind "$HOME/elfonmac-share:/mnt/shared" /bin/busybox ls /mnt/shared

python3 scripts/supervise.py --wall-seconds 10 -- \
  ./build/eom --libc-stub ./program.elf
```

A busca pelo runtime considera diretórios padrão, `LD_LIBRARY_PATH` e RPATH/RUNPATH com `$ORIGIN`; tokens desconhecidos e caminhos presentes apenas no cache do loader não são completamente modelados. Prefira um interpretador/libc Linux compatível. Consulte os [internals ELF](../src/lib/eom/core/elf/README.pt-BR.md).

### Alpine ARM64: fontes do kernel Linux

Use um volume sensível a maiúsculas e minúsculas para o checkout do Linux.
No volume padrão do macOS, nomes como `xt_MARK.h` e `xt_mark.h` colidem.
Para reaproveitar um clone local, execute
`git clone --no-local assets/alpine/home/nero/linux /Volumes/EOMLinuxSrc/linux`
com o volume sensível a maiúsculas montado. Isso copia apenas arquivos commitados.

Com `build-base`, `linux-headers`, `bash`, `bc`, `bison`, `flex`, `openssl-dev`,
`elfutils-dev`, `ncurses-dev`, `pkgconf` e `perl` instalados no Alpine,
verifique o compilador convidado antes de configurar o kernel:

```sh
sh tests/linux_arm64/gcc_fixdep.sh assets/alpine /Volumes/EOMLinuxSrc/linux
timeout -k 2 1800 ./build/eom --root assets/alpine --no-root \
  --bind /Volumes/EOMLinuxSrc/linux:/home/nero/linux /bin/sh
# No convidado, em um terminal:
cd /home/nero/linux
make ARCH=arm64 defconfig
make ARCH=arm64 menuconfig
```

`defconfig` substitui `.config`; use `olddefconfig` para atualizar uma configuração existente.

## Isolamento do chroot

Sem `--root` o convidado roda como um processo macOS normal: enxerga `/dev`, `/tmp`, a tabela de mounts, a lista de processos e as interfaces de rede do host. `/proc` e `/sys` continuam sintetizados para binários Linux, e `--tmp`/`--net` podem sobrepor os padrões explicitamente.

Com `--root DIR` o convidado fica restrito a `DIR` mais os binds declarados:

- **Caminhos**: caminhos absolutos do convidado resolvem sob `DIR`; binds vencem pelo maior prefixo; `/Users/<user>` é traduzido para `/home/<user>` (e `HOME` é reescrito).
- **/dev**: diretório sintético sob o tmp root da sessão (`EOM_TMP_DIR`, estável entre execs) com os devices do host em nomes Linux: `null`, `zero`, `full`, `random`, `urandom`, `tty`, `console`, `ptmx`, `pts/N` (mapeado para `ttysNNN`), `stdin`/`stdout`/`stderr` e aliases `sd[a-z][N]` para `/dev/disk*`. O conteúdo de `/dev` do rootfs não aparece.
- **/tmp**: o `DIR/tmp` do rootfs por padrão; `--tmp DIR2` força `DIR2` (também fora do chroot).
- **Mounts**: `/proc/mounts`, `/proc/self/mounts` e `/proc/<pid>/mountinfo` listam apenas `/dev/eom /` e os binds, nunca a tabela de mounts do host. As origens dos binds aparecem sob `/dev/eom/<nome>`, e caminhos do host em `/proc/<pid>/maps` são reescritos para a visão do convidado (`/dev/eom/<nome>` quando fora da raiz).
- **/dev/eom**: o nó do launcher. `/dev/eom PROGRAMA` executa PROGRAMA na mesma raiz, binds e credenciais; despacha apenas ELF do convidado (ou scripts com shebang), nunca um binário Mach-O do macOS.
- **Chroot aninhado**: um `chroot(2)` do convidado empilha um novo namespace. A nova raiz vira `/`; binds e máscaras abaixo dela são rebaseados e os de fora deixam de resolver. `/dev` e `/proc` seguem sintéticos da sessão, `/tmp` acompanha a nova raiz (a menos que `--tmp` force outro), e o cwd é preservado como no Linux: caminhos relativos continuam resolvendo a partir do cwd antigo até um symlink absoluto reiniciar na nova raiz.
- **Processos**: `/proc` lista processos de sessões convidadas que usam o mesmo diretório raiz (mais o pid 1 virtual), inclusive entre instâncias separadas do launcher; sessões com raízes diferentes ficam ocultas. `/proc/<pid>` de processos do host sem relação não é materializado. Isso emula visibilidade, não é uma barreira de segurança.
- **Blocks**: `/proc/partitions` e `/sys/block` derivam do `/dev` mapeado (`sd*`), não dos discos do host.
- **Credenciais**: os arquivos de status do `/proc` reportam uid/gid 0 (root); `id`, `setuid` e afins usam a camada de credenciais virtuais. Com `--no-root` o convidado vê o usuário que iniciou o launcher (uid/gid/grupos e entradas de passwd/group), mantendo a mesma raiz.
- **Ambiente**: o ambiente do macOS não atravessa para o convidado. Só variáveis neutras de SO (`TERM`, `LANG`/`LC_*`, `TZ`, variáveis de proxy) sobrevivem; `HOME`, `USER`, `LOGNAME`, `PATH`, `PWD`, `TMPDIR`, `DISPLAY`, `LD_LIBRARY_PATH` e as variáveis dos serviços encaminhados são reconstruídas pela visão do convidado, e listas de caminhos são filtradas para entradas que existem dentro da raiz.
- **Rede**: governada por `--net` (padrão: nenhuma dentro de `--root`).

Essa emulação é uma camada de conveniência, não uma barreira de segurança: binds e permissões do usuário do host continuam valendo.

Em um host ARM64, a integração com BusyBox abaixo exercita `/proc` por meio de dois processos independentes do launcher: a mesma raiz consegue ler o PID do convidado ativo, outra raiz não consegue, e o PID desaparece após a saída.

```sh
python3 tests/root_process_visibility_integration.py \
  --launcher ./build/eom --guest ./assets/busybox.elf
```

## Ambiente e diagnóstico

Flags booleanas de debug geralmente são verificadas pela presença; remova a variável para desativar. Não suponha que definir zero desative a flag.

| Configuração | Finalidade |
| --- | --- |
| **Comportamento do convidado** | |
| `ELFONMAC_LIB_PATH` | Diretório de shims Linux (padrão: `modules/gpu` ao lado do launcher) |
| `ELFONMAC_LIBC_STUB=1` ou `0` | Força ou desativa fallback |
| `ELFONMAC_GUEST_PAGE_SIZE` | Tamanho de página informado ao convidado, potência de dois entre 4096 e 65536; não muda alinhamento do host |
| `EOM_HWCAP` | Valor de HWCAP informado ao convidado |
| `EOM_LINUX_PERSONALITY` | Personality Linux (8 = armv8l) |
| `EOM_GUEST_IOPRIO` | ioprio virtual do processo convidado |
| `EOM_GUEST_NO_NEW_PRIVS` | Estado virtual de no_new_privs |
| `EOM_TMP_DIR` | Diretório temporário do convidado compartilhado entre execs |
| `EOM_NATIVE_HELPERS=1` | Usa helpers legados do host (dump/traceroute) fora de root/binds |
| `EOM_INPROC_EXEC=1` | Força exec em processo, sobrepondo a política de re-exec para frameworks gráficos nativos |
| `EOM_NO_INPROC_EXEC=1` | Desativa exec em processo (é o padrão dentro de chroots) |
| `EOM_BLOCK_SIGCHLD=1` | Semântica POSIX estrita da máscara de SIGCHLD |
| `EOM_NO_SIGALTSTACK=1` | Não expõe a pilha alternativa de sinais do convidado |
| `EOM_SYS_EAGER=1` | Materializa `/sys` de imediato no startup (padrão: no primeiro acesso) |
| `EOM_DEMAND_STACK=1` | Pilhas do convidado crescidas sob demanda |
| `EOM_JIT_WRITE_OPEN=1` | Mantém a região JIT gravável |
| `ELFONMAC_NOBRK=1` | Desativa crescimento do heap via brk |
| `ELFONMAC_FIXADDR` | Força a base da imagem do convidado |
| `ELFONMAC_NO_IMM=1` | Pula os fixups de endereço absoluto |
| `ELFONMAC_IMM_ADDRS` | Sites extras de endereço absoluto |
| `EOM_SCAN_DATA_ALL=1` | Varre todos os segmentos de dados por fixups de ponteiro |
| **Apresentação X11** | |
| `EOM_PRESENT` | `auto` (padrão), `shm` ou `xputimage` |
| `EOM_PRESENT_BUFFERS` | Tamanho do anel MIT-SHM, 1-3 (padrão 2) |
| `EOM_PRESENT_METRICS=1` | Contadores agregados de apresentação em stderr |
| `EOM_PRESENT_VERIFY=1` | Verificação de pixel via `XGetImage`, opt-in |
| **Limites e supervisão** | |
| `EOM_MAX_FORKS` | 32 tokens vitalícios; 0-256 |
| `EOM_MAX_THREADS` | 1024 concorrentes; 0-1024 |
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
| `EOM_FUTEX_LEGACY=1` | Usa a fila de futex legada (condvar) em vez do caminho ulock do kernel (diagnóstico) |
| `EOM_FUTEX_WATCHDOG=N` | Reporta esperas de futex presas por N segundos com o chamador do convidado |
| `EOM_TRACE_SYSCALL=1` | Rastreia todas as syscalls do convidado |
| `EOM_TRACE_ALLOC=1` | Rastreia alocações do convidado |
| `EOM_SPIN_DUMP=N` | Despeja registradores em spin após N segundos |
| `EOM_CRASH_FULL=1` | Dump completo de registradores no crash |
| `EOM_CRASH_KEEP_SEGV=1` | Mantém o handler do loader para SEGV/BUS/ILL |
| **Substituições de estabilidade (diagnóstico)** | |
| `EOM_PTR_RECOVER=1` | Habilita recuperação de ponteiros do crash handler (desligada por padrão) |
| `EOM_NO_PTR_RECOVER=1` | Desativa a recuperação de ponteiro de imagem bruta no dispatcher de syscalls |
| `EOM_TRACE_UNHANDLED=1` | Registra falhas ARM64 que a ponte de sinais ainda precisa entregar ao convidado, com deslocamento no módulo, endereço da falha e x18 |
| `EOM_NO_PTR_BOUND_FIXUP=1` | Desativa fixup de ponteiro de imagem delimitado |
| `EOM_NO_TP_RECOVER=1` | Desativa a recuperação de TP-lixo |
| `EOM_NO_BRIDGE=1` | Desativa a ponte de sinais do convidado |
| `EOM_NO_ETEXEC_FIXUP=1` | Desativa fixups de relocação de ET_EXEC |
| `EOM_PC_STREAK_CAP=N` | Teto de falhas repetidas no mesmo PC |
| `EOM_NO_X18_STUB=1` | Desativa o stub de retomada de x18 |
| `EOM_NO_THREADS=1` | Faz a criação de thread falhar com EAGAIN |
| `EOM_IGNORE_SIGCHLD=1` | Instala SIG_IGN para SIGCHLD |
| **JIT / x18** | |
| `EOM_X18_REWRITE=1` | Seleciona a estratégia de reescrita (igual a `--x18=rewrite`) |
| `EOM_X18_SHADOW=0` | Desativa os trampolins de shadow de x18 dentro da estratégia de reescrita |
| `EOM_X18_MODE=MODE` | Estratégia x18: `auto` (rewrite, custom, legacy), `custom`, `legado`, `reescrita`, `off`; igual a `--x18` (veja [ARM64 x18](arm64-x18.pt-BR.md)) |
| `EOM_X18_REWRITE_LIBS=1` | Aplica o rewriter às bibliotecas |
| `EOM_X18_REWRITE_DEBUG=1` | Rastros do rewriter |
| `EOM_X18_NO_CACHE=1` | Desativa o cache da lista de patches do rewriter |
| **Ferramentas avançadas de layout/debug** | |
| `EOM_FIXED_LAYOUT=1` | Layout determinístico do convidado |
| `EOM_VMDEBUG=1` | Rastros de mapeamento de memória virtual |
| `EOM_RO_GUARD_ADDR` | Torna somente-leitura a página de ADDR para capturar o primeiro escritor (diagnóstico) |
| `EOM_CRASH_LOG` | Anexa o diagnóstico de crash neste arquivo |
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
| `EOM_GL_HARDWARE=1` | Força o caminho OpenGL de hardware (CGL); definido por `--gpu` |
| `ELFONMAC_VULKAN_LIBRARY` | Biblioteca Vulkan MoltenVK ou KosmicKrisp usada pelo shim Vulkan (manifestos ICD nos diretórios padrão e em `~/VulkanSDK` são detectados quando ausente) |

Variáveis padrão herdam o valor do host: `HOME`, `TMPDIR`, `DISPLAY`,
`XAUTHORITY`, `LD_LIBRARY_PATH`, `LD_BIND_NOW`, `POSIXLY_CORRECT` e as
variáveis de descoberta do PulseAudio (`PULSE_SERVER`, `PULSE_COOKIE`,
`PULSE_CLIENTCONFIG`, `PULSE_RUNTIME_PATH`, `XDG_RUNTIME_DIR`,
`XDG_CONFIG_HOME`).

`EOM_SESSION_FD`, `EOM_CRED_STATE`, `EOM_TMP_DIR`, `EOM_TMP_FORCED` e `EOM_SUPERVISED` são controles internos, não configurações de usuário. `EOM_TMP_DIR` realoca o tmp root privado da sessão; apenas `EOM_TMP_FORCED` (definido por `--tmp`/`--tmp_path`) faz o `/tmp` do convidado segui-lo dentro de `--root`. O adaptador exec reserva `EOM_*`, `ELFONMAC_*` e `DYLD_*` contra substituições no envp convidado. Não é uma barreira de segurança.

## Limites de recursos e testes seguros

| Limite | Padrão / faixa |
| --- | --- |
| VM dinâmica por processo convidado | 1 GiB total / 512 MiB por mapeamento |
| Imagem ELF principal | Máximo 512 MiB |
| Imagem do interpretador/shim | Máximo 256 MiB |
| Heap libc fallback | 256 MiB total / 128 MiB por alocação |
| Alocação JIT ARM64 | 64 MiB cumulativos |
| `EOM_MAX_FORKS` | 32 tokens vitalícios; 0–256 |
| `EOM_MAX_THREADS` | 1024 concorrentes; 0–1024 |
| `EOM_CPU_SECONDS` | 120 segundos de CPU por processo; 0 mantém limite host, máximo 86400 |
| `EOM_NICE` | 5; 0–19, nunca eleva prioridade existente |
| `EOM_WALLCLOCK_LIMIT` | Watchdog opcional por entrada do loader, 1–86400 segundos |

Tokens de fork/thread são cumulativos na sessão e sobrevivem à reentrada. Limites de VM e libc são por processo, não agregados da máquina. Hooks destrutivos verificam intervalos pertencentes ao convidado; instruções nativas não são restringidas por essas verificações.

```sh
python3 scripts/supervise.py --wall-seconds 120 --rss-mib 1536 \
  --cpu-seconds 90 -- ./build/eom ./program.elf
```

O supervisor opcional cria um grupo de processos, amostra RSS/CPU e encerra o grupo ao atingir timeout, limite, interrupção ou saída do líder. Páginas compartilhadas podem ser contadas várias vezes; filhos breves podem escapar da amostragem de CPU. Mudanças de grupo/sessão do convidado supervisionado são restringidas; job control interativo é incompleto. Não é sandbox, limite rígido de memória ou garantia contra falhas do host. Sempre limite os testes e não execute ELFs não confiáveis nem testes que esgotem recursos do host.

### Serviço local de processos

`scripts/elfonmac_service.py` pode gerenciar o ciclo de vida de várias execuções do launcher sob um único serviço por usuário. Rode `serve` em primeiro plano (ou via `launchd`) e use `start`, `list` e `stop` em outro terminal:

```sh
mkdir -p "$HOME/.elfonmac"
python3 scripts/elfonmac_service.py serve --socket "$HOME/.elfonmac/service.sock"
# Em outro terminal:
python3 scripts/elfonmac_service.py start --socket "$HOME/.elfonmac/service.sock" \
  --name app -- ./build/eom --root ./rootfs /bin/program
python3 scripts/elfonmac_service.py list --socket "$HOME/.elfonmac/service.sock"
python3 scripts/elfonmac_service.py stop --socket "$HOME/.elfonmac/service.sock" SESSION_ID
```

O socket usa modo `0600`; o serviço inicia cada comando em seu próprio grupo de processos e limpa descendentes quando o líder termina ou a sessão é parada. `shutdown` encerra todas as sessões e sai. É um serviço de ciclo de vida para o mesmo usuário, não um daemon privilegiado nem sandbox: código nativo pode escapar da limpeza do grupo, e o serviço não impõe limites agregados rígidos de recursos.

## Gráficos

Com XQuartz ativo, compile os shims do convidado com `cmake --build build --target modules-gpu` (saída `modules/gpu`). Este caminho experimental usa X11/OpenGL por software e está disponível para convidados ARM64 e x86-64: implementa um subconjunto pequeno de Xlib/GL fixo e não significa que ambientes desktop completos funcionem.

Para iniciar o `glxgears` dentro de um rootfs Debian ou Alpine x86-64 (instale, por exemplo, `mesa-utils` no Debian ou `mesa-demos` no Alpine):

```sh
EOM_GUEST_ROOT="$PWD/rootfs" sh tests/linux_amd64/run_glxgears.sh
```

O script inicia/verifica o XQuartz, define `DISPLAY=:0` para o convidado e executa `/usr/bin/glxgears` dentro de `--root`, sob supervisão. Use `EOM_GUEST_APP=/caminho/no/rootfs` para escolher outro executável. O rootfs deve corresponder à ISA x86-64 do host e conter as dependências Linux do aplicativo; XQuartz e os shims do convidado também são necessários. Consulte [Testes](TESTING.pt-BR.md) e [Compatibilidade](COMPATIBILITY.pt-BR.md) para limitações.

### Alpine ARM64: glxgears com Mesa

No Apple Silicon, instale `mesa-demos`, `binutils` e `musl-dev` no rootfs
Alpine. Com o XQuartz aberto, compile e pré-carregue o shim do convidado:

```sh
sh scripts/build-mesa-x18-shim.sh
DISPLAY=unix/:0 LD_PRELOAD=/mnt/mesa-x18/mesa_x18_shim.so \
MESA_SHADER_CACHE_DISABLE=true \
timeout -k 1 20 ./build/eom --root assets/eom-alpine --x11 \
  --bind "$PWD/build/mesa-x18:/mnt/mesa-x18" /usr/bin/glxgears
```

O shim reserva o registrador `x18` do Darwin nas funções LLVM geradas pelo
renderizador llvmpipe do Mesa. Desativar o cache de shaders do Mesa impede
que o teste carregue código gerado sem o shim. Validado com Mesa 26.3.1 e
LLVM 23.1 do Alpine.

### OpenGL da GPU do host com `--gpu`

`--gpu` encaminha chamadas OpenGL/GLX de função fixa do convidado para um
contexto CGL do macOS na GPU do host. Os shims do convidado são compilados
pelo CMake em `modules/{gpu,va,libc}` ao lado do launcher, onde `--gpu` e
`--vaapi` os encontram automaticamente:

```sh
cmake --build build --target modules   # ou modules-gpu / modules-va / modules-libc
DISPLAY=unix/:0 timeout -k 1 20 ./build/eom --root assets/eom-alpine --x11 --gpu \
  /usr/bin/glxgears
```

`ELFONMAC_LIB_PATH` (GPU) e `ELFONMAC_VAAPI_LIB_PATH` (VA-API) ainda
sobrescrevem o diretório dos módulos. Os shims rodam dentro do convidado,
então a ISA precisa casar com a do convidado: um convidado x64 não carrega os
shims AArch64 (erros de relocação como `unsupported relocation type 1026`).
Compile os módulos x64 na árvore de build x64 (configurada com
`-DCMAKE_OSX_ARCHITECTURES=x86_64`):

```sh
cmake --build build-x64 --target modules
```

A opção verifica que o CGL cria um contexto 3.2 Core e que
`modules/gpu/libGL.so.1` (ou `$ELFONMAC_LIB_PATH/libGL.so.1`) existe, monta o
diretório em `/run/eom/gl`,
o adiciona ao `LD_LIBRARY_PATH` e define `EOM_GL_HARDWARE`. Cada quadro é
renderizado pelo OpenGL do macOS num FBO e apresentado na janela X11 do
próprio convidado via `XPutImage`. Um shim `libvulkan.so.1` no mesmo
diretório é exposto junto com o MoltenVK (`ELFONMAC_VULKAN_LIBRARY`). Com o
shim EGL incluído, o contexto `x11egl` do mpv usa OpenGL desktop via CGL
mesmo com `--opengl-es=yes`. Para usar OpenGL ES no mpv, omita `--gpu` e use
o Mesa no convidado com `LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe`
e `--gpu-context=x11egl --opengl-es=yes`. No arm64, carregue antes o shim
Mesa x18 como mostrado acima. Confira `GL_VERSION` na saída de `mpv -v`
para verificar o contexto. Com o shim incluído, fontes de shader GLSL ES são
reescritas para GLSL 330 desktop quando são enviadas: ES 1.00 e 3.00
(`#version 100`, `#version 300 es`) além de código legado com `attribute`/
`varying`/`gl_FragColor`. Isso permite que jogos GLES como SuperTuxKart e
SuperTux compilem seus shaders no contexto core do macOS. Validado com
`glxgears` no Alpine ARM64: a janela renderiza as engrenagens (captura
`xwd`: 9975/10000 pixels amostrados não pretos) pelo contexto CGL do host.

Programas GL iniciados a partir de um shell do convidado também funcionam:
com `EOM_GL_HARDWARE` definido, o ElfOnMac reexecuta o loader para o filho em
vez de reentrar na imagem herdada do fork (CGL/Objective-C não é seguro após
fork), e as máscaras encaminhadas de X11/PulseAudio são reconstruídas a partir
dos caminhos `EOM_*` salvos. O `glxinfo` é suportado pelos pontos de entrada
GLX 1.3/1.4 do shim.

### Aceleração de vídeo VA-API

Compile o driver ELF opcional com `libva-dev`, `musl-dev` e `binutils` do Alpine.
O backend nativo usa sessões de hardware do VideoToolbox. O fd de `/dev/null`
é usado pelo shim de display e dispensa um dispositivo DRM real.

```sh
cmake --build build --target modules-va   # saída: modules/va
timeout -k 1 10 ./build/eom --root assets/eom-alpine --vaapi \
  /usr/bin/vainfo --display drm --device /dev/null

timeout -k 1 30 ./build/eom --root assets/eom-alpine --vaapi \
  /usr/bin/ffmpeg \
  -init_hw_device vaapi=eom:/dev/null -filter_hw_device eom \
  -i /tmp/input.mp4 -an -vf format=nv12,hwupload \
  -c:v h264_vaapi -profile:v main -rc_mode VBR -b:v 2M -bf 0 \
  -f h264 /tmp/output.h264
```

Para decodificar no FFmpeg, use `-hwaccel vaapi -hwaccel_device /dev/null
-hwaccel_output_format vaapi` antes da entrada e `-vf hwdownload,format=nv12`
para recuperar os quadros. Com `--x11 --gpu --vaapi`, o mpv pode usar
`--hwdec=vaapi-copy --vaapi-device=/dev/null --vo=gpu --gpu-context=x11egl`
para decodificar por hardware e copiar os quadros de volta.

`VAProfileNone` com `VAEntrypointVideoProc` expõe o processador de vídeo:
cópia NV12, recorte e escala vizinho-mais-próximo pelo filtro `scale_vaapi`
do FFmpeg. Só escala e recorte estão implementados; filtros, rotação,
espelhamento, blending e saídas extras são reportados como não suportados.

O driver atual suporta 4:2:0 progressivo de 8 bits em NV12: decodificação
H.264, HEVC, VP9 Profile 0, AV1 Profile 0 e JPEG Baseline; codificação
H.264, HEVC e JPEG; e uma referência ativa por lista na decodificação.
Entrypoints de encode AV1/VP9 aparecem apenas quando o VideoToolbox do
macOS em execução oferece esse encoder. Exportação DMA-BUF fora do
ElfOnMac, perfis de 10 bits/4:4:4 e JPEG fora de 4:2:0 estão fora desta
implementação; interop sem cópia existe pelo descritor DRM do ElfOnMac
(import de imagem EGL) e por um frontend libva Wayland. ProRes não tem
perfil VA-API. O teste de ida e volta e a varredura dos aplicativos estão
em [Testes](TESTING.pt-BR.md).

### Aplicativos gráficos com `--x11` e `--pulseaudio`

Veja [X11 e PulseAudio](X11_PULSEAUDIO.pt-BR.md) para o guia completo
(iniciar XQuartz e PulseAudio, verificação e solução de problemas) e
[Servidores de display](DISPLAY_SERVERS.pt-BR.md) para escolher entre
XQuartz stock/custom, `eomxserver` e Wayland.

`--x11` verifica que o display X11 selecionado pode ser aberto (o `DISPLAY`
do host por padrão, ou o `eomxserver` compartilhado com `embedded`/`auto`),
encaminha o socket e o `XAUTHORITY` para a raiz e falha com uma mensagem clara
antes de iniciar o convidado quando isso não é possível. Os dois são
mascarados na VFS do convidado (sem bind mount e sem symlink): `/dev/x11`
contém o socket do display e o `Xauthority` (o `XAUTHORITY` do convidado).
`--pulseaudio` verifica que o servidor PulseAudio responde com o
`PULSE_COOKIE` e expõe o socket nativo em `/dev/pulseaudio/native` dentro da
raiz, com cookie e configuração do cliente em `/dev/pulseaudio`; o convidado o
alcança pela VFS, então nenhuma interface de rede (nem o loopback) precisa ser
aberta. As duas opções podem ser combinadas:

```sh
./build/eom --root assets/eom-alpine --x11 --pulseaudio \
  /usr/bin/mpv --no-config --vo=x11 --ao=pulse /tmp/video.mp4
```

Inicie antes o PulseAudio do Mac (Homebrew) e aponte `PULSE_SERVER` para o
socket Unix nativo quando ele não estiver num local padrão; por exemplo:

```sh
pulseaudio -n --daemonize=yes --exit-idle-time=-1 --disable-shm=yes \
  -L module-coreaudio-detect
export PULSE_SERVER=unix:${XDG_RUNTIME_DIR:-$HOME/.config/pulse}/pulse/native
```

Use `DISPLAY=unix/:0` quando o aplicativo recorrer ao MIT-SHM: desenho Xlib
comum funciona, mas imagens de memória compartilhada não conseguem se anexar
aos segmentos SysV emulados do convidado.

#### SDL3 com OpenGL ou Vulkan

Instale na raiz convidada o SDL3 com X11 e o renderizador desejado habilitados,
além das dependências do aplicativo. No Alpine use os pacotes `sdl3` e
`sdl3_ttf`; no Debian 13 use `libsdl3-0` e `libsdl3-ttf0`.
Use um ELF e uma raiz da mesma arquitetura do launcher. Com o XQuartz em
execução, configure `SDL_VIDEODRIVER=x11` e passe `--x11=xquartz --gpu` ao ElfOnMac.

Para Vulkan, `SDL_VULKAN_LIBRARY=libvulkan.so.1` seleciona o shim Linux
exposto por `--gpu`. A dylib do MoltenVK no host precisa suportar a
arquitetura do launcher (incluindo `x86_64` via Rosetta). Instale
`libMoltenVK.dylib` ao lado de `libeom.dylib` ou configure
`ELFONMAC_VULKAN_LIBRARY` com o caminho absoluto no host.

Por exemplo, com o build Linux do Kotonoha e seus assets em `APP_DIR`:

```sh
SDL_VIDEODRIVER=x11 SDL_VULKAN_LIBRARY=libvulkan.so.1 \
  timeout -k 2 45 "$EOM" --root "$ROOT" --x11=xquartz --gpu \
  --bind "$APP_DIR:/app" /app/Kotonoha --no-launcher --renderer vulkan --frames 30
```

Repita com `--renderer opengl` para verificar OpenGL. Confira o registro
`Active video renderer`: o Kotonoha pode escolher outro renderizador se o
solicitado falhar.

Se o FFmpeg do Debian informar que faltam símbolos versionados de OpenCL,
carregue o loader OpenCL do Debian mantendo os shims OpenGL e Vulkan:
`LD_PRELOAD=/usr/lib/aarch64-linux-gnu/libOpenCL.so.1` no arm64 ou
`LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libOpenCL.so.1` no x86_64.

### Aplicativos Wayland com `--wayland`

`--wayland` encaminha um compositor Wayland em execução para o convidado. O
socket é mascarado em `/dev/wayland` e o convidado recebe um
`WAYLAND_DISPLAY` absoluto, então nenhuma interface de rede (nem o loopback)
é usada. O socket é procurado em `WAYLAND_DISPLAY` (absoluto, ou relativo a
`XDG_RUNTIME_DIR`), depois em `$XDG_RUNTIME_DIR`, `$COCOA_WAY_RUNTIME_DIR`,
`$TMPDIR/cocoa-way` e `/tmp/cocoa-way`. Os dois últimos correspondem ao
diretório de runtime publicado pelo
[Cocoa-Way](https://github.com/J-x-Z/cocoa-way), um compositor Wayland nativo
do macOS com renderizador Metal:

```sh
# Inicie o Cocoa-Way antes; ele publica $TMPDIR/cocoa-way/wayland-N.
./build/eom --root assets/eom-alpine --wayland \
  /usr/bin/seu-app-wayland
```

Clientes `wl_shm` funcionam pelo socket encaminhado: os buffers memfd do
convidado viajam por `SCM_RIGHTS` e o Cocoa-Way os mapeia nativamente.
Com `--gpu`, os shims de EGL/GLES renderizam pela pilha CGL/Metal da Apple
e apresentam cada quadro via `wl_shm`; o shim Vulkan também apresenta as
imagens da swapchain do MoltenVK pela superfície Wayland do convidado (o
convidado é dono da conexão Wayland). Sem `--gpu`, usa-se a Mesa do
convidado (llvmpipe/lavapipe). `--x11` pode ser combinado para toolkits
que caem para X11. `tests/wayland/` contém sondas xdg-shell/`wl_shm` e
GLES2 (`build.sh` as compila e `run.sh` as executa com `--wayland`).
