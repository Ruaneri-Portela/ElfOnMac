# eomxserver — eom's X server

A server-only build of [MacXServer](https://github.com/toddvernon/MacXServer)
(swift-x) customized for ElfOnMac. It is the X11 endpoint the guest connects
to; it has no Machines / VM / launcher UI.

## What it is

- `eomxserver` is a new executable target (`Sources/EOMXServer/main.swift`)
  that drives a shared `CocoaWindowBridge` + `Listener` directly. The
  `SwiftXServer` app target (Machines window, QEMU/Helios launchers, menus)
  is not linked or started.
- One instance serves every ElfOnMac run on the machine. The first one binds
  the display; later launches see the socket in use and exit 0, so callers
  reuse the running server.
- With no connected clients it exits by itself after `--idle-exit` seconds
  (default 20; `0`/`--no-idle-exit` keeps it alive). An ElfOnMac process holds
  a display connection for its lifetime, so the server stays up exactly while
  at least one `eom` run is alive.
- Listens on TCP (`--host`/`--port`) or a Unix-domain socket (`--unix PATH`,
  normally `/tmp/.X11-unix/XN`). Embedded `eom --x11=embedded` uses the Unix
  socket at display `:9` by default (`EOM_XSERVER_DISPLAY` overrides).
- The graphics stack stays client-side in ElfOnMac: GLX, EGL/OpenGL ES,
  Vulkan (MoltenVK) and OpenGL are served by the guest modules in
  `modules/gpu`; VAAPI by `modules/va` + the virtual DRM device in
  `src/lib/eom/fs/drm_device.c`. The X server speaks core X11 plus SHAPE,
  MIT-SHM, BIG-REQUESTS, RENDER, RANDR, XFIXES, SYNC, DAMAGE, Composite,
  Present, X-Resource and a query-only GLX bridge (see below).

## Changes carried by `patches/eom-xserver.patch`

Against MacXServer `a8bae9f`:

1. `eomxserver` target (server only, no Machines module).
2. Colormap aliases: `CreateColormap` on the single TrueColor visual is
   accepted as a read-only alias of the default colormap. Without this,
   Xlib's default error handler exits clients like `glxgears` on `BadAlloc`.
3. Server-global window table: X11 windows are server resources, so a
   second connection (ElfOnMac's presenter) can reference a window created
   by the guest connection. Previously every session had its own table and
   cross-client drawables were `BadDrawable`.
4. Event routing: `ConfigureNotify` from `ConfigureWindow` is delivered to
   the client that owns the window (and flushes on its protocol queue),
   not to the connection that requested the resize.
5. Resize handling: a programmatic `ConfigureWindow` resize does not push
   AppKit's rounded content size back to the X session; the guard is
   dropped on the next runloop turn (it used to leak and block every later
   user resize). User/live resizes now resize the internal bitmap and emit
   `ConfigureNotify` continuously instead of waiting for
   `windowDidEndLiveResize`, which never fires for zoom/tiling resizes.
6. Unix-domain listener (`--unix`), with stale-socket probing, plus shared
   single-instance and idle-exit behavior in `eomxserver`.
7. MIT-SHM: `QueryVersion`, `Attach`, `Detach`, `PutImage`,
   `ShmGetImage` and `ShmCompletion`. Guest-created SysV segments are
   mapped from `$EOM_IPC_ROOT/sysvipc/shm/<id>`; host-created segments
   (the ElfOnMac presenter calls the real macOS `shmget`) are attached
   with `shmat`. `QueryVersion` reports 1.1 so clients use the classic
   attach path instead of the unimplemented fd-passing 1.2 requests.
   `ShmCreatePixmap` stays unimplemented because the backing is a
   CGContext, not the client's X-format memory.
8. BIG-REQUESTS: `BigReqEnable` plus extended-length parsing for
   `PutImage` and `ChangeProperty` (other large requests get an honest
   `BadRequest`). The advertised maximum is 64 MiB.
9. RENDER 0.11: QueryVersion/QueryPictFormats (ARGB32, RGB24, A8, A1),
   picture create/change/free, clip rectangles, Composite and
   FillRectangles with a software Porter-Duff blend, solid fills, glyph
   sets with AddGlyphs/CompositeGlyphs8/16/32, and output properties.
   Non-identity transforms and alpha-map pictures are accepted but not
   applied yet.
10. RANDR 1.3: one output (`EOM`), CRTC and mode matching the screen,
    screen resources/info, CRTC info/gamma, panning, output primary.
    Configuration requests are accepted as no-ops.
11. Extra desktop extensions: XFIXES (regions, shape/clip, cursor names),
    SYNC (counters, Await), DAMAGE, Composite (redirect + NameWindowPixmap),
    Present (PresentPixmap + completion/idle events), X-Resource and RANDR
    1.5 (monitors, output properties, gamma, panning).
12. GLX: presence plus QueryVersion/GetVisualConfigs/GetFBConfigs and the
    drawable/queries replies. Real GLX contexts stay client-side in
    ElfOnMac's libGL shim; indirect Render is not implemented.
13. `QemuEngine.swift` Swift 6 concurrency fix (newer toolchains).

## Build

```sh
sh tools/macxserver-eom/build.sh
```

Requires Xcode (for the SwiftUI macro plugin) and macOS 14+. Override the
checkout location with `MACXSERVER_SRC` and the toolchain with
`DEVELOPER_DIR`.

## Run and test

```sh
# terminal 1
/path/to/MacXServer/.build/release/eomxserver --unix /tmp/.X11-unix/X9 \
  --display 9 --idle-exit 20 --accessory

# terminal 2 (XQuartz not involved)
DISPLAY=:9 ./build/ElfOnMac --root assets/eom-alpine --x11 --gpu \
  /usr/bin/glxgears
```

With `--x11=embedded`, ElfOnMac starts/reuses the server itself:

```sh
./build/ElfOnMac --root assets/eom-alpine --x11=embedded --gpu /usr/bin/glxgears
```

Verified against this build: `glxgears`, `es2gears_x11` (OpenGL ES),
`vulkaninfo` (Vulkan/MoltenVK), `vainfo` (VA-API) and `mpv --gpu-context=x11egl`.
The ElfOnMac presenter uses the MIT-SHM path (`backend=xshm`) when the
server offers it.

## Bundle

`scripts/eom-bundle.sh` assembles `dist/eom.app` with:

- `Contents/MacOS/eom` (the ElfOnMac launcher, following the `eom*` name),
  `Contents/MacOS/eomxserver` and the host dylibs under `MacOS/lib`.
- `Contents/Frameworks/libMoltenVK.dylib` (used in preference to a host
  install).
- `Contents/Resources/modules/<isa>/{gpu,va}` for the guest shims.
- `Contents/Resources/guest-mesa` (Mesa libGL/EGL/GLES/vulkan, DRI drivers
  and Vulkan ICD JSON staged from `assets/eom-alpine`; KosmicKrisp is
  included when the rootfs provides it).

## GLX and compositing

GLX in the server is query-only (presence, version, empty visual/FBConfig
lists). Real GL contexts come from ElfOnMac's `libGL` shim, which is also
exposed as `libGLX.so.0`/`libOpenGL.so.0` so epoxy finds a provider. That
shim-backed path is validated directly (FBConfig → visual → context →
make-current → swap).

xfwm4 does not select its GLX compositing path in this environment: epoxy
reports GLX 1.4, but `glXChooseFBConfig` is never reached, so the window
manager composites through XRender. This is the supported configuration for
now; server-side GLX contexts are not planned in this architecture.

## Known gaps

- GLX is query-only: no server-side contexts or indirect rendering.
  GLX/EGL/Vulkan clients work through ElfOnMac's client-side shims.
- XKEYBOARD 1.0 is advertised: GetMap returns the core US keymap,
  PerClientFlags tracks DetectableAutoRepeat, and the remaining queries
  (state, controls, names, compat, indicators, geometry) return minimal
  replies. DRI3 covers fd passing plus PixmapFromBuffer/BufferFromPixmap;
  XInput is query-level (XI1/XI2 version, device and event queries).
- MIT-SHM `CreatePixmap` is limited to depth 24/32; exotic RENDER filters
  and operators are incomplete. Depth-8 (A8) pixmaps are supported through
  PutImage/ShmPutImage so Cairo/GTK alpha masks render.
- HiDPI is configurable (`--hidpi`), but the default stays at the 3x
  logical scale.

## Português (BR)

Versão do MacXServer só com o X server, sem o módulo de máquinas, usada
pelo ElfOnMac. Uma instância atende todos os usos do `eom` na máquina; a
primeira abre o display, as seguintes saem com 0. Sem clientes, o servidor
sai sozinho após `--idle-exit` segundos (padrão 20). O patch aceita
colormaps alias, torna a tabela de janelas global entre conexões, roteia
`ConfigureNotify` para o dono da janela, corrige o redimensionamento
(bitmap interno e geometria X atualizados durante o arrasto; a trava de
resize programático não vaza mais), adiciona listener Unix, MIT-SHM
(QueryVersion/Attach/Detach/PutImage/ShmGetImage/ShmCompletion),
BIG-REQUESTS (BigReqEnable + PutImage/ChangeProperty estendidos), RENDER
(formatos ARGB32/RGB24/A8/A1, pictures, Composite, FillRectangles,
gradientes, glifos), RANDR 1.5, XFIXES, SYNC, DAMAGE, Composite, Present,
X-Resource, XKB 1.0 (GetMap com o teclado core, PerClientFlags e respostas
mínimas para o resto) e GLX apenas de consulta. Mantém o X autoritativo
sobre o tamanho da janela. Pixmaps depth-8 (A8) funcionam via
PutImage/ShmPutImage para as máscaras alfa do Cairo/GTK.
GLX/EGL/Vulkan/OpenGL/VAAPI continuam no lado do convidado (shims do
ElfOnMac + DRM virtual).
Pendências: operadores RENDER exóticos e HiDPI nativo por padrão.

### GLX e composição

O GLX do servidor é só de consulta (presença, versão e listas vazias de
visuais/FBConfigs). Os contextos GL reais vêm do shim `libGL` do ElfOnMac,
também exposto como `libGLX.so.0`/`libOpenGL.so.0` para o epoxy achar um
provedor. Esse caminho é validado diretamente (FBConfig → visual → contexto →
make-current → swap).

O xfwm4 não seleciona o caminho GLX de composição neste ambiente: o epoxy
reporta GLX 1.4, mas `glXChooseFBConfig` nunca é alcançado, então o compositor
usa XRender. Essa é a configuração suportada por enquanto; contextos GLX
server-side não estão planejados nesta arquitetura.
