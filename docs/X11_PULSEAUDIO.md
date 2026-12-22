# X11 and PulseAudio

**English** · [Português (BR)](X11_PULSEAUDIO.pt-BR.md) · [Usage](USAGE.md) · [Display servers](DISPLAY_SERVERS.md) · [Documentation](README.md)

This guide shows how to give a Linux guest a display and audio: how to
start XQuartz and PulseAudio on the Mac, how to set up the environment and
how to verify that the guest sees both.

Both options only work with a guest of the **same architecture** as the
host (macOS arm64 → Linux AArch64, macOS x86_64 → Linux x86-64).

## Overview

| Option | What it does |
| --- | --- |
| `--x11` | Checks that the XQuartz display in `DISPLAY` opens; with `--root`, masks the display socket and `XAUTHORITY` under `/dev/x11` and points the guest `DISPLAY`/`XAUTHORITY` there |
| `--pulseaudio` | Finds the PulseAudio native socket, checks that the server answers (`pactl` + `PULSE_COOKIE`); with `--root`, masks the socket, cookie and client config under `/dev/pulseaudio` |

Forwarding goes through the VFS, not through mounts: the guest's
`/proc/mounts` and `df` gain no extra entries, and there are no symlinks.
The masking only exists with `--root`; without it the guest runs in the
host namespace and uses the real macOS paths.

```sh
ElfOnMac [--root DIR] [--x11] [--pulseaudio] [--net IFACE] GUEST_ELF [ARGS...]
```

## Requirements

On the Mac (host):

- XQuartz for X11 (`brew install --cask xquartz`);
- PulseAudio and `pactl` for audio (`brew install pulseaudio`);
- the ElfOnMac build (`cmake --build build -j4`).

Inside the guest root (`--root`):

- X11: `libX11`/`libxcb`, `xauth` and the desired application (`mpv`,
  `xset`, `xdpyinfo`, `glxgears`, ...);
- audio: `libpulse` and the application (`mpv`, ...). The `pactl` used for
  the probe is the host one, not the guest's.

## X11

### 1. Start XQuartz

```sh
open -a XQuartz
```

XQuartz sets `DISPLAY` (something like `:0`, `/tmp/.X11-unix/X0` or
`/private/var/run/.../org.xquartz:0`) and creates the matching socket.
Confirm on the host:

```sh
xdpyinfo | head -5        # must print "name of display: ..."
```

If `DISPLAY` is not set in your shell, copy it from XQuartz's environment
or use `export DISPLAY=:0`.

### 2. Environment

```sh
export DISPLAY=:0                     # adjust to the value xdpyinfo reports
export XAUTHORITY="$HOME/.Xauthority" # only if not already set
```

`XAUTHORITY` must be readable; when it is unset, ElfOnMac tries
`$HOME/.Xauthority`.

### 3. Run the guest

```sh
./build/ElfOnMac --root assets/eom-alpine --x11 /usr/bin/xdpyinfo
```

With `--x11`, the guest receives:

| Variable | Guest value (with `--root`) |
| --- | --- |
| `DISPLAY` | `/dev/x11/<socket-name>:N` |
| `XAUTHORITY` | `/dev/x11/Xauthority` |

Inside the guest, `/dev/x11` lists the socket (with and without the `:N`
suffix) and `Xauthority`. Everything resolves through the VFS to the real
host files.

### 4. Graphical application

```sh
./build/ElfOnMac --root assets/eom-alpine --x11 \
  /usr/bin/mpv --no-config --vo=x11 --vd-lavc-threads=1 /tmp/video.mp4
```

For applications that use MIT-SHM, use `DISPLAY=unix/:0`:

```sh
DISPLAY=unix/:0 ./build/ElfOnMac --root assets/eom-alpine --x11 /usr/bin/xset q
```

For OpenGL, see `--gpu` in [USAGE](USAGE.md).

### 5. Common X11 problems

| Message | Cause and fix |
| --- | --- |
| `[-] --x11: cannot use DISPLAY=...: ... (check XQuartz and XAUTHORITY)` | XQuartz is not running, `DISPLAY` is wrong or the cookie cannot be opened. Run `xdpyinfo` on the host with the same environment and restart XQuartz if needed. |
| `Authorization required, but no authorization protocol specified` | The cookie was not found. Set `XAUTHORITY` to the file of the user that started XQuartz. |
| `cannot open display` | Invalid `DISPLAY` inside the guest, or XQuartz without that `:N` display. Check `ls /tmp/.X11-unix`. |
| Connects but no window appears | The application may use another backend (Wayland/DRM). Force `--vo=x11`/an X11 backend. |
| `Cannot attach shared memory segment` | MIT-SHM does not work with emulated SysV segments: use `DISPLAY=unix/:0`. |

## PulseAudio

### 1. Install and start the server

```sh
brew install pulseaudio
```

The server needs a stable Unix socket and cookie. A fixed path avoids
depending on temporary directories:

```sh
mkdir -p "$HOME/.config/pulse/runtime"

pulseaudio -n --daemonize=yes --exit-idle-time=-1 --disable-shm=yes \
  -L module-coreaudio-detect \
  -L "module-native-protocol-unix \
       socket=$HOME/.config/pulse/runtime/native \
       auth-cookie=$HOME/.config/pulse/cookie"
```

`module-coreaudio-detect` exposes the Mac speakers and microphones.
`--disable-shm=yes` avoids Darwin shared memory, which the Linux client
cannot use. When the cookie does not exist yet, the server (or the first
client) creates one automatically.

If you prefer the default PulseAudio layout
(`~/.config/pulse/*-runtime` or `$XDG_RUNTIME_DIR/pulse`), just start it
with `pulseaudio --start --exit-idle-time=-1`; ElfOnMac also looks for the
socket in those paths.

### 2. Environment

```sh
export PULSE_SERVER="unix:$HOME/.config/pulse/runtime/native"
export PULSE_COOKIE="$HOME/.config/pulse/cookie"

pactl info        # must print "Server String" and "Default Sink"
pactl list short sinks
```

ElfOnMac looks for the socket in this order:

1. `PULSE_SERVER` (`unix:/path/native`);
2. `PULSE_RUNTIME_PATH/native`;
3. `XDG_RUNTIME_DIR/pulse/native`;
4. `~/.config/pulse/*-runtime/native`.

The cookie comes from `PULSE_COOKIE` or, by default,
`~/.config/pulse/cookie` (or `$XDG_CONFIG_HOME/pulse/cookie`).

### 3. Run the guest

```sh
./build/ElfOnMac --root assets/eom-alpine --pulseaudio /usr/bin/mpv --ao=pulse file.mp4
```

With `--pulseaudio`, the guest receives:

| Variable | Guest value (with `--root`) |
| --- | --- |
| `PULSE_SERVER` | `/dev/pulseaudio/native` |
| `PULSE_COOKIE` | `/dev/pulseaudio/cookie` |
| `PULSE_CLIENTCONFIG` | `/dev/pulseaudio/client.conf` (when set) |

Inside the guest, `ls /dev/pulseaudio` shows the socket, the cookie and
the client config, all resolved through the VFS to the host files.

### 4. Common PulseAudio problems

| Message | Cause and fix |
| --- | --- |
| `[-] --pulseaudio: No such file or directory (check pactl, PULSE_COOKIE and PULSE_SERVER)` | No live socket was found. Start the server and export `PULSE_SERVER`; `pactl info` must work on the host with the same environment. |
| `Connection refused` | Stale socket from a dead server. Restart PulseAudio and check with `pgrep -alf pulseaudio`. |
| `Access denied` / `Connection failure: Access denied` | Cookie does not match the server. Use the same `PULSE_COOKIE` the server was started with. |
| `pactl: No such file or directory` | The host `pactl` is not on `PATH`: `brew install pulseaudio`. |
| Connects but there is no sound | The default sink is not CoreAudio: `pactl list short sinks` and `pactl set-default-sink <name>`. |
| Choppy audio | Use `--disable-shm=yes` on the server and a local output sink. |

## X11 and PulseAudio together

```sh
DISPLAY=unix/:0 \
PULSE_SERVER="unix:$HOME/.config/pulse/runtime/native" \
PULSE_COOKIE="$HOME/.config/pulse/cookie" \
./build/ElfOnMac --root assets/eom-alpine --x11 --pulseaudio \
  --bind "$HOME/Videos:/media" \
  /usr/bin/mpv --no-config --vo=x11 --ao=pulse --vd-lavc-threads=1 \
  /media/episode-01.mkv
```

## How the masking works

With `--root`, `path_resolver` keeps a table of guest paths → host paths.
The `/dev/x11` and `/dev/pulseaudio` directories are virtual: their
listing comes from that table and every open/stat/connect on a listed
name resolves straight to the real host file. There is no symlink, hard
link or bind mount, so:

- the guest's `df` and `/proc/mounts` show nothing beyond `/dev/eom`;
- `ls -la /dev/x11` and `/dev/pulseaudio` show ordinary files (no arrows
  to host paths);
- `cd /dev/x11 && ls` works too.

## Limits and security

- The X11 server and the PulseAudio server must answer **on the host**
  before the guest starts; `--x11`/`--pulseaudio` abort with a clear
  message when they do not.
- The guest gains access to your X11 display and your user audio server.
  An untrusted guest could capture the keyboard/screen through X11 and
  listen/record through PulseAudio: only run guests you trust.
- Without `--root`, the guest uses the real host paths; the `/dev`
  masking only exists in rooted mode.
