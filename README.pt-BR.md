# ElfOnMac

[English](README.md) · **Português (BR)**

Launcher experimental de userland Linux ELF64 para macOS na mesma arquitetura. O ElfOnMac carrega executáveis Linux em um processo macOS nativo e traduz chamadas de sistema Linux para Darwin. Não exige uma máquina virtual Linux, emulação de CPU ou recompilação dos convidados suportados.

> **Estado do desenvolvimento:** compatibilidade parcial com a ABI Linux. As regressões nativas no macOS ainda não foram repetidas para as alterações mais recentes. Use apenas binários confiáveis: o ElfOnMac não é um sandbox.

| Host macOS | Convidado Linux | Estado |
| --- | --- | --- |
| Apple Silicon (arm64) | AArch64 ELF64 | Desenvolvimento ativo; convidados estáticos e dinâmicos selecionados demonstrados historicamente |
| Intel (x86-64) | x86-64 ELF64 | Desenvolvimento ativo; convidados estáticos e shims gráficos selecionados demonstrados historicamente; threads experimentais |

Convidados de outra arquitetura ou de 32 bits não são suportados. Consulte a [matriz de compatibilidade](docs/COMPATIBILITY.pt-BR.md) para conhecer os subconjuntos implementados, a validação e as lacunas.

## Início rápido

Instale as ferramentas de linha de comando do Xcode, CMake 3.16+ e as dependências de desenvolvimento X11. No Intel, instale também Capstone. Com Homebrew:

```sh
xcode-select --install
brew install cmake libx11 xorgproto
# Apenas Intel:
brew install capstone
```

Configure e compile um executável nativo:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

No Apple Silicon, use a fixture BusyBox AArch64 incluída para um teste básico com limite de tempo:

```sh
python3 scripts/supervise.py --wall-seconds 10 -- \
  ./build/ElfOnMac ./assets/busybox.elf echo OK
```

No Intel, compile um convidado compatível seguindo os [testes Intel](docs/TESTING.pt-BR.md). Não use o ELF ARM64 incluído no Intel.

## Executar um userland Linux

```sh
python3 scripts/supervise.py --wall-seconds 120 --rss-mib 1536 -- \
  ./build/ElfOnMac --root ./rootfs \
  --bind "$HOME/elfonmac-share:/mnt/shared" /bin/busybox sh
```

Prepare um rootfs Linux da arquitetura correta. Com `--root`, crie antes
o diretório de origem e o diretório pai convidado. Sem raiz, caminhos abaixo
do destino do bind são traduzidos mesmo quando os ancestrais do ponto de
montagem não existem no host. Binds dão acesso direto de leitura e escrita
ao host por tradução de caminhos; não são montagens do kernel nem isolamento.
Use uma pasta temporária dedicada, sem dados sensíveis.

No backend nativo, reabrir `/proc/self/fd/N` com outro modo de acesso pode
retornar `EOPNOTSUPP`. Se a memória compartilhada precisar de descritores
separados para escrita e somente leitura, abra o arquivo temporário nos
dois modos antes de removê-lo.
Em Apple Silicon, `MADV_DONTNEED` em páginas JIT anônimas e privadas preserva
o endereço do mapeamento e a proteção de escrita/execução por thread do Darwin.
Essas páginas também podem alternar entre escrita e execução sem perder
seu conteúdo.

Execute `python3 tests/virtual_fs_guest_smoke.py build/ElfOnMac assets/busybox.elf`
e `python3 tests/bind_no_root_smoke.py build/ElfOnMac assets/busybox.elf`
para testar filesystem virtual traduzido e binds sem raiz convidada.
`python3 tests/lzo_guest_roundtrip.py build/ElfOnMac assets/busybox.elf`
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
| `src/lib/core/` | Loader ELF, relocação, JIT, trampolins e reescrita ASM |
| `src/lib/bind/` | Libc substituta, shims X11/GL e bibliotecas de compatibilidade |
| `src/lib/syscall/` | Tradução de syscalls independente da arquitetura |
| `src/lib/fs/` | VFS, caminhos, root/bind e descritores |
| `src/lib/net/` | Rede e netlink |
| `src/lib/sys/` | Memória, limites e serviços Mach/Darwin |
| `src/lib/proc/` | Processos, credenciais, threads e futex |
| `src/lib/engine/` | Engines JIT nativas (ARM64, x86-64) e o backend HVF experimental |
| `include/` | Interfaces compartilhadas |
| `cmake/`, `scripts/` | Build do launcher, empacotamento e supervisão |
| `tests/`, `assets/` | Regressões, fixtures e resultados históricos de sweeps |
| `docs/` | Documentação técnica bilíngue |

## Documentação

| Guia | Português | English |
| --- | --- | --- |
| Build, opções e configuração | [Uso](docs/USAGE.pt-BR.md) | [Usage](docs/USAGE.md) |
| Arquitetura do runtime | [Arquitetura](docs/ARCHITECTURE.pt-BR.md) | [Architecture](docs/ARCHITECTURE.md) |
| Entrada ELF e ABI | [Inicialização](docs/PROCESS_STARTUP.pt-BR.md) | [Process startup](docs/PROCESS_STARTUP.md) |
| Suporte e limitações | [Compatibilidade](docs/COMPATIBILITY.pt-BR.md) | [Compatibility](docs/COMPATIBILITY.md) |
| Testes host e convidados | [Testes](docs/TESTING.pt-BR.md) | [Testing](docs/TESTING.md) |
| Encaminhamento de display e áudio | [X11 e PulseAudio](docs/X11_PULSEAUDIO.pt-BR.md) | [X11 and PulseAudio](docs/X11_PULSEAUDIO.md) |
| Implementação do linker | [Loader ELF](src/lib/core/elf/README.pt-BR.md) | [ELF loader](src/lib/core/elf/README.md) |
| Desenvolvimento e contribuição | [Contribuição](CONTRIBUTING.pt-BR.md) | [Contributing](CONTRIBUTING.md) |

[Índice da documentação](docs/README.pt-BR.md) · [Instruções para agentes](AGENTS.md)

## Licença

[MIT](LICENSE).

### Ponte OpenAL nativa (experimental)

O linker ELF interno suporta `libopenal.so` e `libopenal.so.1` (inclusive `dlopen`/`dlsym` do fallback de libc). Instale OpenAL Soft com `brew install openal-soft`; o framework descontinuado da Apple é o fallback. Selecione `EOM_OPENAL_BACKEND=auto|soft|apple|off` ou defina `EOM_OPENAL_LIBRARY=/caminho/host/biblioteca.dylib`. Para convidados compatíveis com runtime Linux completo, use `ELFONMAC_LIBC_STUB=1`. OpenAL 1.1 AL/ALC, EFX, contexto por thread e loopback são encaminhados conforme o backend. Integração arbitrária com ld.so Linux, HVF, extensões com callbacks e ALSA/PulseAudio/PipeWire não são suportados. Veja [ponte OpenAL](src/lib/bind/audio/README.pt-BR.md).
