# X11 e PulseAudio

[English](X11_PULSEAUDIO.md) · **Português (BR)** · [Uso](USAGE.pt-BR.md) · [Servidores de display](DISPLAY_SERVERS.pt-BR.md) · [Documentação](README.pt-BR.md)

Este guia mostra como dar display e áudio a um convidado Linux: como
iniciar o XQuartz e o PulseAudio no Mac, como configurar o ambiente e
como verificar que o convidado enxerga os dois.

As duas opções só funcionam com um convidado da **mesma arquitetura** do
host (macOS arm64 → Linux AArch64, macOS x86_64 → Linux x86-64).

## Visão geral

| Opção | O que faz |
| --- | --- |
| `--x11` | Confirma que o display do XQuartz em `DISPLAY` abre; com `--root`, mascara o socket do display e o `XAUTHORITY` em `/dev/x11`, e aponta `DISPLAY`/`XAUTHORITY` do convidado para lá |
| `--pulseaudio` | Localiza o socket nativo do PulseAudio, confirma que o servidor responde (`pactl` + `PULSE_COOKIE`); com `--root`, mascara socket, cookie e config do cliente em `/dev/pulseaudio` |

O encaminhamento é feito pela VFS, não por montagens: `/proc/mounts` e
`df` do convidado não ganham entradas extras, e não há symlinks. A
máscara existe apenas com `--root`; sem ele o convidado roda no namespace
do host e usa os caminhos reais do macOS.

```sh
ElfOnMac [--root DIR] [--x11] [--pulseaudio] [--net IFACE] GUEST_ELF [ARGS...]
```

## Requisitos

No Mac (host):

- XQuartz para X11 (`brew install --cask xquartz`);
- PulseAudio e `pactl` para áudio (`brew install pulseaudio`);
- o ElfOnMac compilado (`cmake --build build -j4`).

Na raiz do convidado (`--root`):

- X11: `libX11`/`libxcb`, `xauth` e o aplicativo desejado (`mpv`,
  `xset`, `xdpyinfo`, `glxgears`, ...);
- áudio: `libpulse` e o aplicativo (`mpv`, ...). O `pactl` usado na
  verificação é o do host, não o do convidado.

## X11

### 1. Inicie o XQuartz

```sh
open -a XQuartz
```

O XQuartz define `DISPLAY` (algo como `:0`, `/tmp/.X11-unix/X0` ou
`/private/var/run/.../org.xquartz:0`) e cria o socket correspondente.
Confirme no host:

```sh
xdpyinfo | head -5        # deve imprimir "name of display: ..."
```

Se `DISPLAY` não estiver definido no seu shell, copie-o do ambiente do
XQuartz ou use `export DISPLAY=:0`.

### 2. Ambiente

```sh
export DISPLAY=:0                     # ajuste ao valor mostrado por xdpyinfo
export XAUTHORITY="$HOME/.Xauthority" # só se não estiver definido
```

O `XAUTHORITY` precisa ser legível; quando não é definido, o ElfOnMac
tenta `$HOME/.Xauthority`.

### 3. Execute o convidado

```sh
./build/ElfOnMac --root assets/eom-alpine --x11 /usr/bin/xdpyinfo
```

Com `--x11`, o convidado recebe:

| Variável | Valor no convidado (com `--root`) |
| --- | --- |
| `DISPLAY` | `/dev/x11/<nome-do-socket>:N` |
| `XAUTHORITY` | `/dev/x11/Xauthority` |

Dentro do convidado, `/dev/x11` lista o socket (sob o nome com e sem
`:N`) e o `Xauthority`. Tudo é resolvido no VFS para os arquivos reais do
host.

### 4. Aplicativo gráfico

```sh
./build/ElfOnMac --root assets/eom-alpine --x11 \
  /usr/bin/mpv --no-config --vo=x11 --vd-lavc-threads=1 /tmp/video.mp4
```

Para aplicativos que usam MIT-SHM, use `DISPLAY=unix/:0`:

```sh
DISPLAY=unix/:0 ./build/ElfOnMac --root assets/eom-alpine --x11 /usr/bin/xset q
```

Para OpenGL, veja `--gpu` em [USAGE](USAGE.pt-BR.md).

### 5. Problemas comuns (X11)

| Mensagem | Causa e solução |
| --- | --- |
| `[-] --x11: cannot use DISPLAY=...: ... (check XQuartz and XAUTHORITY)` | O XQuartz não está rodando, `DISPLAY` está errado ou o cookie não abre. Rode `xdpyinfo` no host com o mesmo ambiente e reinicie o XQuartz se preciso. |
| `Authorization required, but no authorization protocol specified` | O cookie não foi encontrado. Defina `XAUTHORITY` para o arquivo do usuário que iniciou o XQuartz. |
| `cannot open display` | `DISPLAY` inválido dentro do convidado ou XQuartz sem o display `:N`. Confira `ls /tmp/.X11-unix`. |
| Conecta mas a janela não aparece | O aplicativo pode estar usando outro backend (Wayland/DRM). Force `--vo=x11`/backend X11. |
| `Cannot attach shared memory segment` | MIT-SHM não funciona com segmentos SysV emulados: use `DISPLAY=unix/:0`. |

## PulseAudio

### 1. Instale e inicie o servidor

```sh
brew install pulseaudio
```

O servidor precisa de um socket Unix e de um cookie estáveis. Um caminho
fixo evita depender de diretórios temporários:

```sh
mkdir -p "$HOME/.config/pulse/runtime"

pulseaudio -n --daemonize=yes --exit-idle-time=-1 --disable-shm=yes \
  -L module-coreaudio-detect \
  -L "module-native-protocol-unix \
       socket=$HOME/.config/pulse/runtime/native \
       auth-cookie=$HOME/.config/pulse/cookie"
```

`module-coreaudio-detect` expõe os alto-falantes e microfones do Mac.
`--disable-shm=yes` evita a memória compartilhada do Darwin, incompatível
com o cliente Linux. Quando o cookie ainda não existe, o servidor (ou o
primeiro cliente) cria um automaticamente.

Se preferir o layout padrão do PulseAudio (`~/.config/pulse/*-runtime`
ou `$XDG_RUNTIME_DIR/pulse`), basta iniciar com
`pulseaudio --start --exit-idle-time=-1`; o ElfOnMac procura o socket
nesses caminhos também.

### 2. Ambiente

```sh
export PULSE_SERVER="unix:$HOME/.config/pulse/runtime/native"
export PULSE_COOKIE="$HOME/.config/pulse/cookie"

pactl info        # deve imprimir "Server String" e "Default Sink"
pactl list short sinks
```

O ElfOnMac procura o socket, nesta ordem:

1. `PULSE_SERVER` (`unix:/caminho/native`);
2. `PULSE_RUNTIME_PATH/native`;
3. `XDG_RUNTIME_DIR/pulse/native`;
4. `~/.config/pulse/*-runtime/native`.

O cookie é lido de `PULSE_COOKIE` ou, por padrão,
`~/.config/pulse/cookie` (ou `$XDG_CONFIG_HOME/pulse/cookie`).

### 3. Execute o convidado

```sh
./build/ElfOnMac --root assets/eom-alpine --pulseaudio /usr/bin/mpv --ao=pulse arquivo.mp4
```

Com `--pulseaudio`, o convidado recebe:

| Variável | Valor no convidado (com `--root`) |
| --- | --- |
| `PULSE_SERVER` | `/dev/pulseaudio/native` |
| `PULSE_COOKIE` | `/dev/pulseaudio/cookie` |
| `PULSE_CLIENTCONFIG` | `/dev/pulseaudio/client.conf` (quando definido) |

Dentro do convidado, `ls /dev/pulseaudio` mostra o socket, o cookie e a
config do cliente, todos resolvidos no VFS para os arquivos do host.

### 4. Problemas comuns (PulseAudio)

| Mensagem | Causa e solução |
| --- | --- |
| `[-] --pulseaudio: No such file or directory (check pactl, PULSE_COOKIE and PULSE_SERVER)` | Nenhum socket vivo foi encontrado. Inicie o servidor e exporte `PULSE_SERVER`; `pactl info` deve funcionar no host com o mesmo ambiente. |
| `Connection refused` | Socket antigo de um servidor morto. Reinicie o PulseAudio e confirme com `pgrep -alf pulseaudio`. |
| `Access denied` / `Connection failure: Access denied` | Cookie diferente do servidor. Use o mesmo `PULSE_COOKIE` com que o servidor foi iniciado. |
| `pactl: No such file or directory` | O `pactl` do host não está no `PATH`: `brew install pulseaudio`. |
| Conecta mas não há som | O sink padrão não é o CoreAudio: `pactl list short sinks` e `pactl set-default-sink <nome>`. |
| Áudio picotado | Use `--disable-shm=yes` no servidor e um sink de saída local. |

## X11 e PulseAudio juntos

```sh
DISPLAY=unix/:0 \
PULSE_SERVER="unix:$HOME/.config/pulse/runtime/native" \
PULSE_COOKIE="$HOME/.config/pulse/cookie" \
./build/ElfOnMac --root assets/eom-alpine --x11 --pulseaudio \
  --bind "$HOME/Videos:/media" \
  /usr/bin/mpv --no-config --vo=x11 --ao=pulse --vd-lavc-threads=1 \
  /media/episodio-01.mkv
```

## Como funciona o mascaramento

Com `--root`, o `path_resolver` mantém uma tabela de caminhos do
convidado → caminhos do host. Os diretórios `/dev/x11` e
`/dev/pulseaudio` são virtuais: a listagem vem dessa tabela e cada
open/stat/connect no nome listado resolve direto para o arquivo real do
host. Não há symlink, hard link nem bind mount, então:

- `df` e `/proc/mounts` do convidado não mostram nada além de `/dev/eom`;
- `ls -la /dev/x11` e `/dev/pulseaudio` mostram arquivos normais (sem
  setas para caminhos do host);
- `cd /dev/x11 && ls` também funciona.

## Limites e segurança

- O servidor X11 e o servidor PulseAudio precisam responder **no host**
  antes de o convidado iniciar; `--x11`/`--pulseaudio` abortam com uma
  mensagem clara quando não respondem.
- O convidado ganha acesso ao seu display X11 e ao seu servidor de áudio
  de usuário. Um convidado não confiável pode capturar teclado/tela pelo
  X11 e ouvir/gravar pelo PulseAudio: execute apenas convidados em que
  confia.
- Sem `--root`, o convidado usa os caminhos reais do host; a máscara em
  `/dev` existe apenas no modo com raiz.
