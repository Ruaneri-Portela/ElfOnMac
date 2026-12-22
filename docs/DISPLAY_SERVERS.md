# Display servers: XQuartz, eomxserver and Wayland

**English** · [Português (BR)](DISPLAY_SERVERS.pt-BR.md) · [Usage](USAGE.md) · [Documentation](README.md)

ElfOnMac does not implement an X11 or Wayland server. It connects the Linux
guest to a server that runs on the Mac, forwards the server's socket into the
guest, and keeps the graphics stack client-side (the guest GL/Vulkan/VA-API
shims or the guest Mesa). The server owns windows, pixmaps, input and
presentation; it is not where the guest renders.

This page is the map of the supported server paths. Forwarding details and
PulseAudio are in [X11 and PulseAudio](X11_PULSEAUDIO.md); the presenter
(MIT-SHM transport, caching, measurements) is in
[X11 presentation](X11_PRESENTATION.md).

## Choosing a server

| You want | Server | How to select |
| --- | --- | --- |
| The default, self-contained setup (no XQuartz install, no auth cookie) | `eomxserver` (MacXServer-derived, bundled next to the launcher) | `--x11` (`auto`) or `--x11=embedded` |
| The system XQuartz server | stock XQuartz at `/opt/X11` | `--x11=xquartz` (or `--x11` when `eomxserver` is not installed) |
| HiDPI, IOSurface-backed GL and the modern window manager of the local fork | custom XQuartz in `~/Codes/xquartz-work` | start it, then `DISPLAY=:1 … --x11=xquartz` |
| A Wayland-native application | Cocoa-Way (or another Wayland compositor) | `--wayland` |
| X11 toolkits inside a Wayland session | both | `--x11 --wayland` |

`--x11` and `--wayland` are independent forwarders; combining them is normal
for toolkits that try Wayland first and fall back to X11.

## How `--x11` chooses

`--x11[=MODE]` accepts three modes:

| Mode | Behaviour |
| --- | --- |
| `auto` (default) | Uses `eomxserver` when it can be found and started; otherwise uses the host display named by `DISPLAY` |
| `xquartz` | Always uses the host display named by `DISPLAY` (stock or custom XQuartz) |
| `embedded` | Always starts or reuses the shared `eomxserver`; fails if it cannot |

`eomxserver` is searched in this order:

1. `EOM_XSERVER` (explicit path);
2. `eomxserver` beside the launcher, then `modules/eomxserver`;
3. `Contents/Resources/eomxserver` inside a `.app` bundle;
4. `eomxserver` on `PATH`.

Related variables: `EOM_XSERVER_DISPLAY` (default `9`, so it never fights
XQuartz's `:0`) and `EOM_XSERVER_IDLE_EXIT` (default `20` seconds).

After the server is chosen, ElfOnMac opens the display on the host, masks its
socket and `XAUTHORITY` under `/dev/x11` (with `--root`) and points the guest
`DISPLAY`/`XAUTHORITY` there. TCP displays such as `127.0.0.1:0` are forwarded
unchanged because they have no Unix socket.

## Stock XQuartz

The normal macOS X11 server, installed from the XQuartz cask
(`brew install --cask xquartz`) and rooted at `/opt/X11`. ElfOnMac uses it
unmodified through the public Xlib/XCB/MIT-SHM APIs.

```sh
open -a XQuartz
export DISPLAY=:0          # or copy the value XQuartz publishes
xdpyinfo | head -5         # the display must answer on the host
./build/ElfOnMac --root assets/eom-alpine --x11=xquartz /usr/bin/xdpyinfo
```

Use it when you already have an XQuartz session, when you want its window
manager (`quartz-wm`), or when an application needs the system X11 libraries.
`XAUTHORITY` must be readable; when unset, ElfOnMac tries
`$HOME/.Xauthority`.

## Custom XQuartz fork

A user-space XQuartz fork is kept outside this repository in
`~/Codes/xquartz-work` (override the path in its scripts if your checkout is
elsewhere). Nothing is installed into `/opt/X11`; the fork provides its own
X server, X libraries, fonts/XKB data and Mesa under that directory.

What it adds over stock XQuartz, as verified in
`~/Codes/xquartz-work/NATIVE_LAYER_STATUS.md`:

- HiDPI end-to-end through the NSWindow layer (`xprWindow.c`/`xprWindowUI.m`);
- IOSurface-backed window surfaces with direct GL texture import (zero-copy
  GLX for clients that do not bind framebuffer 0);
- relative pointer capture and a modern `quartz-wm` chrome;
- an EGL-enabled Mesa and an SDL2 built with X11/EGL support.

Start it (default display `:1`) and run a guest against it:

```sh
sh ~/Codes/xquartz-work/bin/eom-xquartz        # or: eom-xquartz 2
DISPLAY=:1 ./build/ElfOnMac --root assets/eom-alpine --x11=xquartz \
  /usr/bin/glxgears
```

The script stops any previous server on that display, removes its lock and
socket, and writes `/tmp/eom_xquartz_<N>.log`. The server runs with `-ac`
(no authorization), so `XAUTHORITY` is not needed.

For GL clients that should use the fork's Mesa/libGL instead of the system
one, use `~/Codes/xquartz-work/bin/eom-gl-wrap <app>` or set
`SDL_OPENGL_LIBRARY` to the fork's `libGL.1.dylib`. `bin/eom-gl` runs a
program with the fork's libraries on `DYLD_LIBRARY_PATH`.

This fork is a development checkout, not a released component of ElfOnMac:
its state changes independently and its status document is not controlled by
this repository.

## eomxserver (MacXServer-derived)

`eomxserver` is a server-only build of
[MacXServer](https://github.com/toddvernon/MacXServer) customized for
ElfOnMac. It has no Machines/VM/launcher UI; it is the X11 endpoint the guest
connects to. Source, patch and build instructions live in
[`tools/macxserver-eom`](../tools/macxserver-eom/README.md).

```sh
sh tools/macxserver-eom/build.sh        # clones/patches MacXServer, builds release
./build/ElfOnMac --root assets/eom-alpine --x11=embedded --gpu /usr/bin/glxgears
```

- One instance serves every ElfOnMac run on the machine. The first binds the
  display; later launches reuse it.
- It exits by itself after `--idle-exit` seconds without clients (default 20;
  `EOM_XSERVER_IDLE_EXIT=0` keeps it alive).
- It listens on a Unix socket (`/tmp/.X11-unix/XN`) by default, or on TCP with
  `--host`/`--port`. Its log is `$TMPDIR/eomxserver.log`.
- The server speaks core X11 plus SHAPE, MIT-SHM, BIG-REQUESTS, RENDER, RANDR,
  XFIXES, SYNC, DAMAGE, Composite, Present, X-Resource and a query-only GLX
  bridge. GLX contexts, EGL/GLES, Vulkan and OpenGL stay client-side in the
  ElfOnMac shims. DRI3, XKB and XInput are not implemented.
- `sh scripts/eom-bundle.sh` assembles `dist/eom.app` with the `eom`
  launcher, `eomxserver`, MoltenVK and the guest graphics modules.

Use it when you want a self-contained, per-user X server with no XQuartz
dependency and no authentication setup.

## Wayland (Cocoa-Way)

`--wayland` forwards a running Wayland compositor into the guest. The socket
is masked under `/dev/wayland` and the guest receives an absolute
`WAYLAND_DISPLAY`, so no network interface (not even loopback) is involved.
When `SDL_VIDEODRIVER` is unset, ElfOnMac also selects SDL's Wayland driver.

The socket is looked up from `WAYLAND_DISPLAY` (absolute, or relative to
`XDG_RUNTIME_DIR`), then in `$XDG_RUNTIME_DIR`, `$COCOA_WAY_RUNTIME_DIR`,
`$TMPDIR/cocoa-way` and `/tmp/cocoa-way`. The last two match
[Cocoa-Way](https://github.com/J-x-Z/cocoa-way), a native macOS Wayland
compositor with a Metal renderer:

```sh
# Start Cocoa-Way first; it publishes $TMPDIR/cocoa-way/wayland-N.
./build/ElfOnMac --root assets/eom-alpine --wayland \
  /usr/bin/your-wayland-app
```

`wl_shm` clients work through the forwarded socket: guest memfd buffers travel
over `SCM_RIGHTS` and the compositor maps them. With `--gpu`, the EGL/GLES
shims render through Apple's CGL/Metal stack and present each frame through
`wl_shm`; the Vulkan shim presents MoltenVK/KosmicKrisp swapchain images
through the guest's Wayland surface. Without `--gpu`, the guest Mesa stack
(llvmpipe/lavapipe) is used. `tests/wayland/` contains xdg-shell/`wl_shm` and
GLES2 probes (`build.sh`, `run.sh`).

## GPU interaction

- `--x11` implies `--gpu` unless `EOM_NO_GPU=1`; `--wayland` does not imply it.
- `--gpu` exposes the host GL/GLES/Vulkan shims. `EOM_NO_GPU=1` keeps the guest
  Mesa stack for both X11 and Wayland.
- `ELFONMAC_VULKAN_LIBRARY` selects MoltenVK or KosmicKrisp; `VK_ICD_FILENAMES`
  / `VK_DRIVER_FILES` select an ICD manifest.
- The server is authoritative for the window size: a programmatic resize can
  be rounded or deferred by the window manager, so frames are clipped to the
  current drawable size.

## Inventory, cleanup and troubleshooting

List what is running before deleting anything:

```sh
echo "DISPLAY=$DISPLAY WAYLAND_DISPLAY=$WAYLAND_DISPLAY"
ls -l /tmp/.X11-unix
pgrep -alf 'X11.bin|XQuartz|eomxserver|quartz-wm|cocoa-way'
```

- A socket or lock left by a dead server (`XN`, `.eom-xserver-N.lock`) makes
  the next start look busy. Confirm that no process owns it, then remove it:

  ```sh
  rm -f /tmp/.X11-unix/X7 /tmp/.X11-unix/.eom-xserver-7.lock
  ```

- Logs: `$TMPDIR/eomxserver.log`, `/tmp/eom_xquartz_<N>.log`, `/tmp/eom_order.log`.
- `./build/ElfOnMac --kill` ends every process of the current `--root`
  session (all sessions of the user without `--root`).
- Do not remove `/tmp/.X11-unix/X0` while XQuartz is using it.
- Regenerable junk (build trees, `dist/`, `.DS_Store`, `__pycache__`) is
  ignored by git; delete it freely when it is not needed, but never delete a
  dirty work tree's sources.

Common errors:

| Message | Cause and fix |
| --- | --- |
| `[-] --x11: cannot use DISPLAY=...: ... (check XQuartz and XAUTHORITY)` | No server on `DISPLAY`, wrong display, or unreadable cookie. Run `xdpyinfo` on the host with the same environment. |
| `[-] --x11=embedded: ... (check eomxserver/EOM_XSERVER)` | `eomxserver` not found or did not start. Build it, set `EOM_XSERVER`, and read `$TMPDIR/eomxserver.log`. |
| `Authorization required, but no authorization protocol specified` | Set `XAUTHORITY` to the file used by the server that owns the display. |
| `[-] --wayland: cannot find a running Wayland compositor` | Start Cocoa-Way or set `WAYLAND_DISPLAY`/`XDG_RUNTIME_DIR`. |
| Connects but no window appears | The app may use another backend. Force the X11 or Wayland backend (`--vo=x11`, `--wsi wayland`). |
| `Cannot attach shared memory segment` | MIT-SHM cannot use the emulated SysV segments: use `DISPLAY=unix/:0` or the fd-backed transport. |

## Validation

- The tree with the current changes builds with `cmake --build build -j4`.
- `ctest --test-dir build` passes 79 of 81 tests, with
  `glx_native_regression` skipped (no native GLX display available to the
  test) and `x11_present_regression` failing against the stock XQuartz
  `:0` instance on this host: `XGetImage` returns black for freshly drawn
  windows there. The same binary passes against the custom XQuartz fork on
  `:1` (`x11_present: ok`, including the fd-backed MIT-SHM and 4K paths), so
  the failure is a property of that stock server instance, not of the
  presenter.
