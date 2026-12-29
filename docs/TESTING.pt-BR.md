# Testes

[English](TESTING.md) · **Português (BR)** · [Uso](USAGE.pt-BR.md) · [Documentação](README.pt-BR.md)

## Regressões de motores e PPC

Configure Unicorn nas duas arquiteturas do host conforme [Motores](ENGINES.pt-BR.md). Testes novos:

```sh
ctest --test-dir build -R 'mom_ppc|mom_unicorn|eom_unicorn|eom_fex_i386' --output-on-failure
```

Os casos PPC32/PPC64 verificam parsing thin/fat, saída e código de retorno; PPC64 usa um endereço acima de 4 GiB. Testes ELF/i386 verificam saída e exit; FEX i386 requer o adaptador ARM64. Não trate testes cadastrados como testes aprovados. A CI macOS configura Unicorn nas duas arquiteturas; resultados nativos novos ainda precisam ser verificados.

O ElfOnMac tem duas camadas de teste:

1. **Regressões de host** (`ctest`): testes C portáveis das peças do loader,
   tabelas ABI, filesystems, contabilidade de processos, emissores JIT e
   helpers do HVF. Não executam um convidado Linux.
2. **Testes nativos de convidado**: executam um ELF Linux compatível sob o
   launcher. Precisam de um binário convidado (ou rootfs) da ISA do host.

Um recurso não é "validado" porque um hook existe ou um teste portável passa;
veja [Compatibilidade](COMPATIBILITY.pt-BR.md) para a política de evidências.

## Requisitos

- macOS com Xcode Command Line Tools e CMake 3.16+.
- Headers/biblioteca X11 (`brew install libx11 xorgproto`) e Capstone
  (`brew install capstone`; builds Intel precisam da fatia x86-64).
- Python 3 para os scripts de integração.
- Opcional: Zig (`zig cc`) para compilar fixtures Linux, e as ferramentas de
  cross-compilação de `tests/linux_amd64` para convidados Intel.

## Compilar e rodar as regressões de host

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

As suítes registradas em `tests/CMakeLists.txt` cobrem:

| Área | Suítes |
| --- | --- |
| Threads e sincronização | `threading`, `guest_shared_futex` |
| ABI da ponte libc | `libc_stub_pure`, `libc_stat_abi`, `stub_alloc` |
| Filesystem e caminhos | `guest_fcntl`, `guest_paths`, `lfs_cursor` |
| Stack, VM e limites | `guest_stack`, `guest_vm`, `guest_limits`, `guest_root_session` |
| Processos, credenciais e exec | `guest_cred`, `guest_cred_exec`, `guest_process`, `guest_exec` |
| ELF e linkagem dinâmica | `elf_reloc`, `dynload` |
| Política de rede | `network_policy` |
| Serviços do host | `host_compat`, `guest_supervisor`, `guest_service` |
| Gráficos e computação | `software_gl`, `opencl_handles`, `opencl_memory`, `opencl_dispatch`, `vulkan_host_probe`, `vulkan_dispatch` |
| Helpers HVF (portáveis) | `hvf_memory`, `hvf_descriptors`, `hvf_image` |

Suíte individual: `ctest --test-dir build -R guest_paths --output-on-failure`.

## Testes nativos de convidado

Sempre limite execuções do convidado (pelo shell ou `scripts/supervise.py`).
Um convidado com falha pode girar no caminho de recuperação de crash do loader.

### Smoke básico no Apple Silicon

```sh
timeout -k 1 10 ./build/eom ./assets/busybox.elf echo OK
timeout -k 1 10 ./build/eom ./assets/busybox.elf uname -a
timeout -k 1 10 ./build/eom ./assets/busybox.elf sh -c 'echo abc | tr a-z A-Z'
```

`tests/linux_arm64/hello.elf` é uma fixture conhecida-quebrada e não deve ser
usada como smoke test; `tests/linux_arm64/test.elf` precisa de um loader
dinâmico do setup de rootfs.

### Regressões de loader e ABI

```sh
python3 tests/loader_regression.py build/eom
python3 tests/loader_regression.py build/eom --busybox assets/busybox.elf
python3 tests/libc_stub_regression.py build/eom /tmp/elfonmac-fixtures/aarch64
python3 tests/event_wait_regression.py build/eom /tmp/elfonmac-fixtures/aarch64/event_wait.elf
```

Em host Intel use os caminhos de fixture `x86_64`. `tests/build_libc_stub_guests.sh
DIR` compila as fixtures ELF reais no Linux (ou com as ferramentas de
cross-compilação) para as duas arquiteturas de convidado.

### Filesystem virtual, binds e BusyBox

```sh
python3 tests/virtual_fs_guest_smoke.py build/eom assets/busybox.elf
python3 tests/bind_no_root_smoke.py build/eom assets/busybox.elf
python3 tests/no_root_identity_smoke.py build/eom assets/busybox.elf
python3 tests/lzo_guest_roundtrip.py build/eom assets/busybox.elf
python3 tests/ssl_client_loopback.py build/eom assets/busybox.elf
python3 tests/bb_functional.py [APPLET...]
python3 tests/bb_shell_chain.py build/eom assets/eom-alpine
```

### Visibilidade de processos, segmentação e políticas

```sh
python3 tests/root_process_visibility_integration.py \
  --launcher ./build/eom --guest ./assets/busybox.elf
python3 tests/process_segmentation_integration.py \
  --launcher ./build/eom --guest ./assets/busybox.elf
sh tests/network_policy_e2e.sh
python3 tests/block_policy_e2e.py
python3 tests/block_partition_policy_e2e.py
```

Os testes de bloco anexam imagens raw descartáveis e não devem ser rodados
contra discos reais. `tests/chroot_hard_privileged.sh` checa o caminho nativo
`--chroot-hard macos` e o encaminhamento de `SUDO_UID`/`SUDO_GID` com
`--no-root`; precisa de `sudo`.

### Serviço e supervisor

```sh
python3 tests/service_test.py
python3 tests/supervisor_test.py
```

### Engine HVF (Apple Silicon)

```sh
cmake -S . -B build-hvf -DEOM_ENABLE_HVF=ON
cmake --build build-hvf
python3 tests/hvf_smoke.py build-hvf/eom build-hvf/fixtures/hvf_guest.elf
```

O HVF também precisa de um binário assinado com o entitlement de hipervisor;
veja o [README da engine HVF](../src/lib/eom/engine/hvf/arm64/README.md) para os
resultados medidos em hardware e os limites.

### Desktop Alpine e VA-API

Execute em uma sessão do XQuartz com FFmpeg instalado no host. A varredura
lê os arquivos `.desktop` gráficos instalados, salva o log de cada app e
verifica se apareceu uma nova janela X11 visível. Ela também exige que
ffplay e mpv concluam a reprodução de um clipe gerado e saiam com sucesso.
Uma janela do Parole confirma somente a inicialização.

```sh
cmake --build build --target modules
python3 tests/alpine_gui_smoke.py build/eom assets/eom-alpine \
  build/modules/gpu build/alpine-gui-results
python3 tests/vaapi_roundtrip.py build/eom assets/eom-alpine build/modules/va
```

Selecione entradas repetindo `--app ID`, ou adicione `--pulseaudio` para
usar um servidor PulseAudio configurado. O teste de VA-API requer
VideoToolbox por hardware: codifica e decodifica H.264 pelo shim, e
decodifica VP9, AV1 e JPEG (codificados pelo FFmpeg do host) comparando a
saída NV12 com a decodificação por software.

### Convidados Intel

```sh
cd tests/linux_amd64 && sh build.sh && cd ../..
timeout -k 1 10 ./build/eom tests/linux_amd64/test_amd64.elf
sh tests/linux_amd64/run_busybox.sh echo hello-from-busybox
sh tests/linux_amd64/sweep.sh        # 401 applets com --help; esperado OK=401 FAIL=0
```

Os scripts de fixture X11 (`build_glxgears.sh`, `run_glxgears.sh`,
`build_x11.sh`, `run_x11.sh`, `build_x11_widgets.sh`, `run_x11_widgets.sh`)
precisam de um rootfs x86-64 compatível e do XQuartz.

## Integração contínua

- `.github/workflows/macos.yml`: builds nativos no macOS em `macos-15` (arm64)
  e `macos-15-intel`, CTest, checagens de ELF malformado, fallback libc e
  binds, esperas de eventos, smoke HVF quando disponível e smoke BusyBox ARM64.
- `.github/workflows/threading.yml`: as regressões portáveis de host com
  ASan/UBSan no macOS e Ubuntu Linux, mais uma checagem de sintaxe do linker
  de fallback da libc.

## Interpretando resultados

- Regressões de host passando não são evidência de compatibilidade de convidado.
- Registre observações nativas com SHA do commit, arquitetura host/convidado,
  versão do macOS, binário/versão do convidado, comando, código de saída e
  timeout em [Compatibilidade](COMPATIBILITY.pt-BR.md).
- `scripts/supervise.py` adiciona limites de wall-clock, RSS e CPU e limpa o
  grupo de processos; é um auxiliar, não um sandbox.
- Se você não conseguiu rodar os testes nativos, diga isso na mensagem de
  commit ou no PR.

### Superfícies VA-API nativas (experimental)

O bridge VideoToolbox retém os quadros NV12 do decodificador respaldados por IOSurface e os encaminha diretamente ao encoder quando as dimensões coincidem. VPP identidade de quadro inteiro também compartilha a superfície retida. A alocação NV12 do convidado é preenchida quando há acesso pela CPU (`vaDeriveImage`, `vaGetImage`, `vaPutImage` e VPP por software). Imagens derivadas preservam o layout compacto e impedem substituição por uma superfície nativa enquanto existirem. Exportação DMA-BUF e apresentação zero-copy ainda não são implementadas; não há garantia de ausência de cópias internas do VideoToolbox.

Recompile o launcher e o shim juntos e execute no macOS:

```sh
python3 tests/vaapi_roundtrip.py build/eom assets/eom-alpine build/modules/va --codec h264 --native-transcode
```

O teste verifica a contagem de quadros no caminho nativo, ausência de download de pixels durante a transcodificação e contagem de quadros na saída decodificada. `EOM_VAAPI_DEBUG=1` ativa os diagnósticos. Defina `EOM_VAAPI_DISABLE_ZERO_COPY=1` no ambiente convidado para testar o caminho compacto anterior. Execute a suíte existente em ARM64 e x86-64 (Rosetta) antes do merge.

### Regressão de paridade x86-64 / Rosetta

Configure uma fatia x86-64 no Apple Silicon com **BusyBox Linux estático
x86-64** (ELF machine 62, sem PT_INTERP), e as fatias x86-64 do Capstone e
do X11. O rootfs convidado também deve corresponder à arquitetura.

```sh
cmake -S . -B build-x64 -DCMAKE_OSX_ARCHITECTURES=x86_64 \
  -DEOM_TEST_BUSYBOX="$PWD/tests/linux_amd64/busybox-linux-x64"
cmake --build build-x64 --parallel 4
ctest --test-dir build-x64 --output-on-failure
python3 tests/chroot_nested_smoke.py --launcher build-x64/eom \
  --guest tests/linux_amd64/busybox-linux-x64 --machine 62
```

A regressão de chroot cobre dois/três níveis, binds rebaseados, chroot dentro
de bind, /dev/eom, visibilidade fora da raiz e exec real. BusyBox ausente
gera skip (77); ELF incompatível gera erro. Skip não comprova paridade.

O cache AOT de candidatos ARM64 é opt-in via `EOM_AOT_CACHE=1`; teste
desligado, frio e quente com `EOM_AOT_CACHE_DIR` privado. O cache guarda
offsets das instruções, não código executável host. Não há ganho ARM64
medido. Futexes compartilhados usam dispositivo/inode e offset do arquivo
ou nonce herdado de mapeamento anônimo; o broker v2 exige a mesma versão
de registro em todos os launchers participantes.

Para testar a inicialização do AssaultCube, instale no rootfs x86-64
correspondente e selecione seu ID real de desktop em
`tests/alpine_gui_smoke.py --app`. Use primeiro x86-64/Rosetta; HVF/FEX é
um alvo independente. Janela visível comprova apenas inicialização, não
jogabilidade ou renderização correta. Este patch não foi executado no macOS.
