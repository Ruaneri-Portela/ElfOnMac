# ElfOnMac

[English](README.md) · **Português (BR)**

ElfOnMac (EOM) executa binários Linux no macOS; MachOnMac (MOM) executa Mach-O compatíveis. Ambos são runtimes experimentais de compatibilidade em user-space, com MacRuntimeCore (MRC), sem um sistema operacional convidado completo.

> **Estado:** compatibilidade parcial de ABI, não é sandbox. Os caminhos nativo e FEX existentes têm resultados históricos; i386/PPC/PPC64 novos são experimentais e não validados independentemente nos dois hosts. Steam e aplicativos PPC gerais ainda não são suportados.

| Host | Nativo | FEX (EOM e MOM) | Unicorn (EOM e MOM) |
| --- | --- | --- | --- |
| ARM64 | ARM64 | i386, x86-64 | i386, PPC32, PPC64 |
| x86-64 | x86-64 | — | i386, PPC32, PPC64 |

A matriz descreve caminhos implementados, não compatibilidade integral de aplicativos. EOM i386/PPC/PPC64 e MOM PPC utilizam inicialmente execução estática limitada. Consulte [motores e pipelines](docs/ENGINES.pt-BR.md), [compatibilidade](docs/COMPATIBILITY.pt-BR.md) e [MOM](docs/MOM.pt-BR.md).

## Início rápido

Instale as ferramentas de linha de comando do Xcode, CMake 3.16+ e as dependências de desenvolvimento X11. Instale Capstone em ambas as arquiteturas e Unicorn para os backends opcionais. Com Homebrew:

```sh
xcode-select --install
brew install cmake libx11 xorgproto
brew install capstone unicorn
```

Configure e compile um executável nativo:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DMOM_UNICORN_ROOT="$(brew --prefix unicorn)" \
  -DEOM_UNICORN_ROOT="$(brew --prefix unicorn)"
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

No Apple Silicon, use a fixture BusyBox AArch64 incluída para um teste básico com limite de tempo:

```sh
python3 scripts/supervise.py --wall-seconds 10 -- \
  ./build/eom ./assets/busybox.elf echo OK
```

No Intel, compile um convidado compatível seguindo os [testes Intel](docs/TESTING.pt-BR.md). Não use o ELF ARM64 incluído no Intel.

## Executar um userland Linux

```sh
python3 scripts/supervise.py --wall-seconds 120 --rss-mib 1536 -- \
  ./build/eom --root ./rootfs \
  --bind "$HOME/elfonmac-share:/mnt/shared" /bin/busybox sh
```

Prepare um rootfs Linux da arquitetura correta. Com `--root`, crie antes
o diretório de origem e o diretório pai convidado. Sem raiz, caminhos abaixo
do destino do bind são traduzidos mesmo quando os ancestrais do ponto de
montagem não existem no host. Binds dão acesso direto de leitura e escrita
ao host por tradução de caminhos; não são montagens do kernel nem isolamento.
Use uma pasta temporária dedicada, sem dados sensíveis.

## Encaminhamento de USB, controles e serial

Esses recursos são opt-in:

```sh
./build/eom --usb --gamepad --serial --root ./rootfs /bin/busybox sh
```

`--usb` expõe uma visão usbdevfs baseada em IOKit; `--gamepad` expõe controles
HID compatíveis como dispositivos Linux `/dev/input/eventN` e uma interface
joydev em `/dev/input/jsN` com eixos escalados para valores com sinal de 16 bits,
além de ativar o USB; `--serial` mapeia
portas host `/dev/cu.*` reconhecidas para
`/dev/ttyUSBn` ou `/dev/ttyACMn` e lista as portas virtuais em `/dev` do convidado. O suporte a hardware ainda é parcial: a
captura do dispositivo pode ser negada, o cancelamento de URB não garante o
abortamento individual da transferência no hardware, `jsN` ainda usa um mapa
fixo e básico de capacidades, a enumeração serial é um snapshot na inicialização e
ainda não houve validação de transferências com dispositivos físicos. Consulte o
[guia de uso](docs/USAGE.pt-BR.md) para detalhes.

## FUSE no convidado

O caminho de syscalls nativo tem uma ponte in-process para `/dev/fuse` com um
conjunto parcial de operações, incluindo metadados e mutações, xattrs,
E/S de arquivos/diretórios (incluindo append, vetorial e posicional),
locks POSIX/flock, alocação e busca de extensões. Um daemon FUSE ainda precisa
rodar dentro do convidado;
não é usado driver host macFUSE, FUSE-T ou FSKit. `open(O_CREAT)` usa FUSE_CREATE,
aplica o umask do convidado conforme as capacidades FUSE negociadas e suporta
`O_EXCL`. Symlinks podem ser criados/lidos e seguidos quando o destino
permanece no mesmo mount FUSE; caminhos que saem desse mount não são resolvidos
entre filesystems. Outras operações sem suporte e limites dos backends estão
listados na [matriz de paridade](docs/ELFUSE_PARITY.pt-BR.md).

No backend nativo, reabrir `/proc/self/fd/N` com outro modo de acesso pode
retornar `EOPNOTSUPP`. Se a memória compartilhada precisar de descritores
separados para escrita e somente leitura, abra o arquivo temporário nos
dois modos antes de removê-lo.
Em Apple Silicon, `MADV_DONTNEED` em páginas JIT anônimas e privadas preserva
o endereço do mapeamento e a proteção de escrita/execução por thread do Darwin.
Essas páginas também podem alternar entre escrita e execução sem perder
seu conteúdo.

Execute `python3 tests/virtual_fs_guest_smoke.py build/eom assets/busybox.elf`
e `python3 tests/bind_no_root_smoke.py build/eom assets/busybox.elf`
para testar filesystem virtual traduzido e binds sem raiz convidada.
`python3 tests/lzo_guest_roundtrip.py build/eom assets/busybox.elf`
verifica compressão/descompressão LZO no BusyBox.

A ausência do interpretador Linux ou da libc pode acionar o fallback de libc integrado. Use `--libc-stub` para forçá-lo ou `--no-libc-stub` para desativá-lo. A ponte implementa apenas um subconjunto documentado da libc Linux.

`--kill` envia `SIGKILL` a todos os processos registrados na sessão do
`--root` indicado (ou de todas as sessões de raiz do usuário atual quando
`--root` é omitido). Serve para limpar processos convidados que sobraram.

O backend nativo pode usar o [shim VA-API](docs/USAGE.pt-BR.md#aceleração-de-vídeo-va-api)
para codificar e decodificar H.264, HEVC e JPEG baseline, e decodificar VP9
e AV1, pelo VideoToolbox do macOS. A ativação é explícita e independe de
`--gpu`.

Com XQuartz e Firefox ou Chromium instalado em `assets/eom-alpine` no
ARM64, execute `sh scripts/alpine-browser.sh firefox` ou
`sh scripts/alpine-browser.sh chromium` para abrir o Google. Esses testes usam
perfis temporários, renderização por software, `--net all`, isolamento reduzido
dos navegadores e limite de uma hora. Evite sessões com dados sensíveis.

`--x11` encaminha por padrão o display do XQuartz do host indicado por
`DISPLAY`; `--x11=auto` prefere o `eomxserver` compartilhado quando ele está
disponível (iniciado ou reutilizado automaticamente, e fecha sozinho quando
nenhum processo `eom` está conectado) e `--x11=embedded` o força. `sh scripts/eom-bundle.sh` monta `dist/eom.app` com o
launcher `eom`, o `eomxserver`, o MoltenVK e os módulos gráficos do convidado.

Com XQuartz e `--x11 --gpu`, ou Cocoa-Way e `--wayland --gpu`, o mpv pode
usar a ponte Vulkan experimental com `--vo=gpu --gpu-api=vulkan`
(`--gpu-context=x11vk` ou `waylandvk`). A biblioteca Vulkan do host pode ser
MoltenVK ou KosmicKrisp (ICD); ela precisa ser compatível com a arquitetura
do launcher, inclusive x86_64 sob Rosetta. Use `ELFONMAC_VULKAN_LIBRARY`
para selecionar uma dylib.
No x86_64 sob Rosetta, `--vf=format=rgb24 --gpu-dumb-mode=yes` reduz a
quantidade de shaders que o mpv compila na inicialização. Para GLES por
software usando o Mesa do convidado, `LP_NUM_THREADS=0 GALLIVM_PERF=nopt`
deixa o llvmpipe single-threaded e evita um deadlock intermitente das
threads worker.

O shim EGL incluído usa OpenGL desktop do macOS. Para criar um contexto
OpenGL ES pelo Mesa llvmpipe do convidado, use `EOM_NO_GPU=1` com `--x11`
(o caminho X11 ativa os shims da GPU do host por padrão).
No arm64, carregue antes o [shim Mesa x18](docs/USAGE.pt-BR.md#alpine-arm64-glxgears-com-mesa).

## Estrutura do projeto

| Caminho | Responsabilidade |
| --- | --- |
| `src/lib/mrc/` | MacRuntimeCore: plataforma compartilhada, diagnóstico, espaço de endereçamento guest, ABIs de motor e personalidade |
| `src/lib/eom/core/` | Loader ELF, relocação, JIT, trampolins e reescrita ASM |
| `src/lib/eom/bind/` | Libc substituta, shims X11/GL e bibliotecas de compatibilidade |
| `src/lib/eom/syscall/` | Tradução de syscalls independente da arquitetura |
| `src/lib/eom/fs/` | VFS, caminhos, root/bind e descritores |
| `src/lib/eom/net/` | Rede e netlink |
| `src/lib/eom/sys/` | Memória, limites e serviços Mach/Darwin |
| `src/lib/eom/proc/` | Processos, credenciais, threads e futex |
| `src/lib/eom/engine/` | Engines JIT nativas (ARM64, x86-64) e o backend HVF experimental |
| `src/lib/mom/` | MachOnMac: loader Mach-O, personalidade Darwin e motores de execução |
| `src/bin/eom/`, `src/bin/mom/` | Launchers das personalidades Linux e Darwin |
| `include/mrc/`, `include/eom/`, `include/mom/` | Headers públicos das três bibliotecas |
| `cmake/`, `scripts/` | Build do launcher, empacotamento e supervisão |
| `tests/`, `assets/` | Regressões, fixtures e resultados históricos de sweeps |
| `docs/` | Documentação técnica bilíngue |

As três bibliotecas são objetos compartilhados (`libmrc.dylib`, `libeom.dylib`,
`libmom.dylib`) em `build/lib`; `eom` e `mom` são executáveis launchers
separados.

[MachOnMac](docs/MOM.pt-BR.md) tem FEX opcional no ARM64 e Unicorn em ambos os hosts. Resultados históricos de jogos i386 com FEX e Rosetta/Unicorn estão em [Aplicativos MOM](docs/MOM_APPS.pt-BR.md). PPC é inicialmente um caminho estático experimental.

## Documentação

| Guia | Português | English |
| --- | --- | --- |
| Build, opções e configuração | [Uso](docs/USAGE.pt-BR.md) | [Usage](docs/USAGE.md) |
| `defconfig` e `menuconfig` do Linux no Alpine ARM64 | [Fontes do kernel](docs/USAGE.pt-BR.md#alpine-arm64-fontes-do-kernel-linux) | [Kernel sources](docs/USAGE.md#alpine-arm64-linux-kernel-sources) |
| Arquitetura do runtime | [Arquitetura](docs/ARCHITECTURE.pt-BR.md) | [Architecture](docs/ARCHITECTURE.md) |
| Entrada ELF e ABI | [Inicialização](docs/PROCESS_STARTUP.pt-BR.md) | [Process startup](docs/PROCESS_STARTUP.md) |
| Suporte e limitações | [Compatibilidade](docs/COMPATIBILITY.pt-BR.md) | [Compatibility](docs/COMPATIBILITY.md) |
| Testes host e convidados | [Testes](docs/TESTING.pt-BR.md) | [Testing](docs/TESTING.md) |
| Encaminhamento de display e áudio | [X11 e PulseAudio](docs/X11_PULSEAUDIO.pt-BR.md) | [X11 and PulseAudio](docs/X11_PULSEAUDIO.md) |
| Implementação do linker | [Loader ELF](src/lib/eom/core/elf/README.pt-BR.md) | [ELF loader](src/lib/eom/core/elf/README.md) |
| Desenvolvimento e contribuição | [Contribuição](CONTRIBUTING.pt-BR.md) | [Contributing](CONTRIBUTING.md) |

[Índice da documentação](docs/README.pt-BR.md) · [Instruções para agentes](AGENTS.md)

## Licença

[MIT](LICENSE).
