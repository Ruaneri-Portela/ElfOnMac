# Servidores de display: XQuartz, eomxserver e Wayland

[English](DISPLAY_SERVERS.md) · **Português (BR)** · [Uso](USAGE.pt-BR.md) · [Documentação](README.pt-BR.md)

O ElfOnMac não implementa um servidor X11 ou Wayland. Ele liga o convidado
Linux a um servidor que roda no Mac, encaminha o socket do servidor para
dentro do convidado e mantém a pilha gráfica no lado do cliente (os shims
GL/Vulkan/VA-API do convidado ou o Mesa do convidado). O servidor cuida de
janelas, pixmaps, entrada e apresentação; não é onde o convidado renderiza.

Esta página é o mapa dos caminhos de servidor suportados. Encaminhamento e
PulseAudio estão em [X11 e PulseAudio](X11_PULSEAUDIO.pt-BR.md); o presenter
(transporte MIT-SHM, cache, medições) está em
[Apresentação X11](X11_PRESENTATION.pt-BR.md).

## Escolhendo um servidor

| Você quer | Servidor | Como selecionar |
| --- | --- | --- |
| O padrão autocontido (sem XQuartz instalado, sem cookie de autenticação) | `eomxserver` (derivado do MacXServer, empacotado ao lado do launcher) | `--x11` (`auto`) ou `--x11=embedded` |
| O servidor XQuartz do sistema | XQuartz stock em `/opt/X11` | `--x11=xquartz` (ou `--x11` quando `eomxserver` não está instalado) |
| HiDPI, GL sobre IOSurface e o gerenciador de janelas moderno do fork local | XQuartz custom em `~/Codes/xquartz-work` | inicie-o e use `DISPLAY=:1 … --x11=xquartz` |
| Um aplicativo Wayland nativo | Cocoa-Way (ou outro compositor Wayland) | `--wayland` |
| Toolkits X11 dentro de uma sessão Wayland | ambos | `--x11 --wayland` |

`--x11` e `--wayland` são encaminhadores independentes; combiná-los é normal
para toolkits que tentam Wayland primeiro e caem para X11.

## Como o `--x11` escolhe

`--x11[=MODO]` aceita três modos:

| Modo | Comportamento |
| --- | --- |
| `auto` (padrão) | Usa o `eomxserver` quando consegue encontrá-lo e iniciá-lo; senão usa o display do host indicado por `DISPLAY` |
| `xquartz` | Sempre usa o display do host indicado por `DISPLAY` (XQuartz stock ou custom) |
| `embedded` | Sempre inicia ou reutiliza o `eomxserver` compartilhado; falha se não conseguir |

O `eomxserver` é procurado nesta ordem:

1. `EOM_XSERVER` (caminho explícito);
2. `eomxserver` ao lado do launcher, depois `modules/eomxserver`;
3. `Contents/Resources/eomxserver` dentro de um bundle `.app`;
4. `eomxserver` no `PATH`.

Variáveis relacionadas: `EOM_XSERVER_DISPLAY` (padrão `9`, para nunca brigar
com o `:0` do XQuartz) e `EOM_XSERVER_IDLE_EXIT` (padrão `20` segundos).

Depois de escolher o servidor, o ElfOnMac abre o display no host, mascara o
socket e o `XAUTHORITY` em `/dev/x11` (com `--root`) e aponta o
`DISPLAY`/`XAUTHORITY` do convidado para lá. Displays TCP como `127.0.0.1:0`
são encaminhados sem alteração porque não têm socket Unix.

## XQuartz stock

O servidor X11 normal do macOS, instalado pelo cask do XQuartz
(`brew install --cask xquartz`) e enraizado em `/opt/X11`. O ElfOnMac o usa
sem modificação pelas APIs públicas Xlib/XCB/MIT-SHM.

```sh
open -a XQuartz
export DISPLAY=:0          # ou copie o valor publicado pelo XQuartz
xdpyinfo | head -5         # o display precisa responder no host
./build/ElfOnMac --root assets/eom-alpine --x11=xquartz /usr/bin/xdpyinfo
```

Use quando já houver uma sessão XQuartz, quando quiser o gerenciador de
janelas dele (`quartz-wm`) ou quando um aplicativo precisar das bibliotecas
X11 do sistema. O `XAUTHORITY` precisa ser legível; se não estiver definido, o
ElfOnMac tenta `$HOME/.Xauthority`.

## Fork custom do XQuartz

Um fork do XQuartz em espaço de usuário fica fora deste repositório em
`~/Codes/xquartz-work` (ajuste o caminho nos scripts se o checkout for outro).
Nada é instalado em `/opt/X11`; o fork fornece o próprio servidor X,
bibliotecas X, fontes/dados XKB e Mesa nesse diretório.

O que ele acrescenta ao XQuartz stock, conforme verificado em
`~/Codes/xquartz-work/NATIVE_LAYER_STATUS.md`:

- HiDPI de ponta a ponta pela camada NSWindow (`xprWindow.c`/`xprWindowUI.m`);
- superfícies de janela sobre IOSurface com import direto de textura GL
  (GLX sem cópia para clientes que não vinculam o framebuffer 0);
- captura relativa do ponteiro e um chrome moderno do `quartz-wm`;
- Mesa com EGL habilitado e SDL2 compilado com suporte X11/EGL.

Inicie-o (display padrão `:1`) e rode um convidado contra ele:

```sh
sh ~/Codes/xquartz-work/bin/eom-xquartz        # ou: eom-xquartz 2
DISPLAY=:1 ./build/ElfOnMac --root assets/eom-alpine --x11=xquartz \
  /usr/bin/glxgears
```

O script para qualquer servidor anterior naquele display, remove lock e
socket e grava `/tmp/eom_xquartz_<N>.log`. O servidor roda com `-ac` (sem
autorização), então `XAUTHORITY` não é necessário.

Para clientes GL que devem usar o Mesa/libGL do fork em vez do sistema, use
`~/Codes/xquartz-work/bin/eom-gl-wrap <app>` ou defina `SDL_OPENGL_LIBRARY`
para o `libGL.1.dylib` do fork. `bin/eom-gl` executa um programa com as
bibliotecas do fork em `DYLD_LIBRARY_PATH`.

Este fork é um checkout de desenvolvimento, não um componente lançado do
ElfOnMac: seu estado muda independentemente e seu documento de status não é
controlado por este repositório.

## eomxserver (derivado do MacXServer)

O `eomxserver` é uma compilação só do servidor do
[MacXServer](https://github.com/toddvernon/MacXServer) customizada para o
ElfOnMac. Ele não tem a UI de Machines/VM/launcher; é o endpoint X11 ao qual o
convidado se conecta. Código, patch e instruções de build ficam em
[`tools/macxserver-eom`](../tools/macxserver-eom/README.md).

```sh
sh tools/macxserver-eom/build.sh        # clona/patcheia o MacXServer e compila release
./build/ElfOnMac --root assets/eom-alpine --x11=embedded --gpu /usr/bin/glxgears
```

- Uma instância atende todos os usos do ElfOnMac na máquina. A primeira abre
  o display; as seguintes o reutilizam.
- Ele sai sozinho após `--idle-exit` segundos sem clientes (padrão 20;
  `EOM_XSERVER_IDLE_EXIT=0` o mantém vivo).
- Escuta num socket Unix (`/tmp/.X11-unix/XN`) por padrão, ou em TCP com
  `--host`/`--port`. Seu log é `$TMPDIR/eomxserver.log`.
- O servidor fala X11 core mais SHAPE, MIT-SHM, BIG-REQUESTS, RENDER, RANDR,
  XFIXES, SYNC, DAMAGE, Composite, Present, X-Resource e uma ponte GLX apenas
  de consulta. Contextos GLX, EGL/GLES, Vulkan e OpenGL continuam no lado do
  cliente nos shims do ElfOnMac. DRI3, XKB e XInput não estão implementados.
- `sh scripts/eom-bundle.sh` monta `dist/eom.app` com o launcher `eom`, o
  `eomxserver`, o MoltenVK e os módulos gráficos do convidado.

Use quando quiser um servidor X autocontido, por usuário, sem depender do
XQuartz e sem configurar autenticação.

## Wayland (Cocoa-Way)

`--wayland` encaminha um compositor Wayland em execução para o convidado. O
socket é mascarado em `/dev/wayland` e o convidado recebe um
`WAYLAND_DISPLAY` absoluto, sem envolver nenhuma interface de rede (nem
loopback). Quando `SDL_VIDEODRIVER` não está definido, o ElfOnMac também
seleciona o driver Wayland do SDL.

O socket é procurado a partir de `WAYLAND_DISPLAY` (absoluto, ou relativo a
`XDG_RUNTIME_DIR`), depois em `$XDG_RUNTIME_DIR`, `$COCOA_WAY_RUNTIME_DIR`,
`$TMPDIR/cocoa-way` e `/tmp/cocoa-way`. Os dois últimos correspondem ao
[Cocoa-Way](https://github.com/J-x-Z/cocoa-way), compositor Wayland nativo do
macOS com renderizador Metal:

```sh
# Inicie o Cocoa-Way antes; ele publica $TMPDIR/cocoa-way/wayland-N.
./build/ElfOnMac --root assets/eom-alpine --wayland \
  /usr/bin/seu-app-wayland
```

Clientes `wl_shm` funcionam pelo socket encaminhado: buffers memfd do
convidado viajam por `SCM_RIGHTS` e o compositor os mapeia. Com `--gpu`, os
shims EGL/GLES renderizam pela pilha CGL/Metal da Apple e apresentam cada
quadro via `wl_shm`; o shim Vulkan apresenta imagens da swapchain do
MoltenVK/KosmicKrisp pela superfície Wayland do convidado. Sem `--gpu`,
usa-se o Mesa do convidado (llvmpipe/lavapipe). `tests/wayland/` contém
sondas xdg-shell/`wl_shm` e GLES2 (`build.sh`, `run.sh`).

## Interação com a GPU

- `--x11` implica `--gpu` a menos que `EOM_NO_GPU=1`; `--wayland` não implica.
- `--gpu` expõe os shims GL/GLES/Vulkan do host. `EOM_NO_GPU=1` mantém o Mesa
  do convidado nos dois caminhos.
- `ELFONMAC_VULKAN_LIBRARY` escolhe MoltenVK ou KosmicKrisp; `VK_ICD_FILENAMES`
  / `VK_DRIVER_FILES` escolhem um manifesto ICD.
- O servidor é autoritativo quanto ao tamanho da janela: um resize
  programático pode ser arredondado ou adiado pelo gerenciador de janelas, e
  os quadros são recortados para o drawable atual.

## Inventário, limpeza e solução de problemas

Liste o que está rodando antes de apagar qualquer coisa:

```sh
echo "DISPLAY=$DISPLAY WAYLAND_DISPLAY=$WAYLAND_DISPLAY"
ls -l /tmp/.X11-unix
pgrep -alf 'X11.bin|XQuartz|eomxserver|quartz-wm|cocoa-way'
```

- Um socket ou lock deixado por um servidor morto (`XN`,
  `.eom-xserver-N.lock`) faz a próxima inicialização parecer ocupada.
  Confirme que nenhum processo o possui e remova:

  ```sh
  rm -f /tmp/.X11-unix/X7 /tmp/.X11-unix/.eom-xserver-7.lock
  ```

- Logs: `$TMPDIR/eomxserver.log`, `/tmp/eom_xquartz_<N>.log`, `/tmp/eom_order.log`.
- `./build/ElfOnMac --kill` encerra todos os processos da sessão `--root`
  atual (todas as sessões do usuário sem `--root`).
- Não remova `/tmp/.X11-unix/X0` enquanto o XQuartz o estiver usando.
- Lixo regenerável (árvores de build, `dist/`, `.DS_Store`, `__pycache__`) é
  ignorado pelo git; apague à vontade quando não precisar, mas nunca apague
  fontes de uma árvore de trabalho suja.

Erros comuns:

| Mensagem | Causa e correção |
| --- | --- |
| `[-] --x11: cannot use DISPLAY=...: ... (check XQuartz and XAUTHORITY)` | Nenhum servidor no `DISPLAY`, display errado ou cookie ilegível. Rode `xdpyinfo` no host com o mesmo ambiente. |
| `[-] --x11=embedded: ... (check eomxserver/EOM_XSERVER)` | `eomxserver` não encontrado ou não iniciou. Compile-o, defina `EOM_XSERVER` e leia `$TMPDIR/eomxserver.log`. |
| `Authorization required, but no authorization protocol specified` | Defina `XAUTHORITY` para o arquivo usado pelo servidor dono do display. |
| `[-] --wayland: cannot find a running Wayland compositor` | Inicie o Cocoa-Way ou defina `WAYLAND_DISPLAY`/`XDG_RUNTIME_DIR`. |
| Conecta mas nenhuma janela aparece | O aplicativo pode usar outro backend. Force X11 ou Wayland (`--vo=x11`, `--wsi wayland`). |
| `Cannot attach shared memory segment` | O MIT-SHM não usa os segmentos SysV emulados: use `DISPLAY=unix/:0` ou o transporte por fd. |

## Validação

- A árvore com as mudanças atuais compila com `cmake --build build -j4`.
- `ctest --test-dir build` passa 79 de 81 testes, com
  `glx_native_regression` pulado (sem display GLX nativo disponível para o
  teste) e `x11_present_regression` falhando contra a instância XQuartz stock
  `:0` deste host: o `XGetImage` retorna preto para janelas recém-desenhadas
  ali. O mesmo binário passa contra o fork custom do XQuartz em `:1`
  (`x11_present: ok`, incluindo os caminhos MIT-SHM por fd e 4K), então a
  falha é uma propriedade daquela instância stock, não do presenter.
