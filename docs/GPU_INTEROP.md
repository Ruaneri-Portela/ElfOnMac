# GPU interoperability and X11 presentation

Status: implemented pieces are listed per item. Nothing here is claimed as
verified unless it was measured on the machine described below. Experimental
interoperability is gated behind capability probes and is not enabled by
default.

Companion document: the low-latency X11 roadmap and the GPU interop guide that
motivated this work. This file records what the checkout actually does now.

## 1. Environment used for the measurements

| Item | Value |
|---|---|
| Host | MacBook Pro, Apple M4 Pro, macOS 27.3 (26C62), arm64 |
| X server | XQuartz 2.9.0_beta1, X.Org 26.0.99, stock installation at `/opt/X11` |
| Vulkan | Homebrew vulkan-loader 1.4.363; MoltenVK 1.4.2 (device API 1.2.357) and KosmicKrisp from the LunarG SDK (device API 1.4.370) |
| Guest rootfs | `assets/eom-alpine` (AArch64 musl), glxgears/glxinfo from Mesa demos |
| Test binary | `build/ElfOnMac`, Release |

The XQuartz installation was never modified. Only client libraries
(`libGL.1.dylib`, `libX11.6.dylib`) are loaded by ElfOnMac.

Not tested: x86-64 Intel hosts and x86-64/Rosetta runs (no such hardware was
available). The new code is portable C and host-architecture code; a successful
ARM64 run does not prove AMD64 parity.

## 2. What is implemented

### 2.1 Capability record (`src/lib/bind/graphics/gpu_caps.{c,h}`)

A single per-process record of what was actually probed (X11, MIT-SHM and
ShmCompletion, GLX direct/hardware, IOSurface, Metal, Vulkan Metal objects) plus
the backend policy from the environment. `EOM_GPU_REPORT=1` prints one
structured line; fields are only set by the module that performed the probe, so
"no" means either "not probed" or "probed and unavailable" according to the
documented source of each field.

### 2.2 Shared X11 presenter (`src/lib/bind/graphics/x11_present.c`)

The presenter used by the OpenGL, Vulkan and OpenCL bridges:

- per-window cache of GC, visual, depth, XImage and geometry;
- bounded ring of 2-3 MIT-SHM images, slot states `FREE -> IN_FLIGHT -> FREE`,
  driven by ShmCompletion when the server sends it;
- if the server never sends ShmCompletion, the first ring wrap performs an
  `XSync` (the server has then consumed every segment) and reuses the slots;
  this is recorded in the metrics as `completion=0`;
- fallback to a reusable `XImage` + `XPutImage` when MIT-SHM attach fails;
- opt-in metrics (`EOM_PRESENT_METRICS=1`): frames, transport, ring waits,
  conversion/enqueue time, pixel megabytes and completion support.

MIT-SHM removes the pixel payload from the X11 request stream. It does not
remove GPU readback, the format conversion, or XQuartz's internal copies.

### 2.2.1 Measured MIT-SHM vs XPutImage

`glxgears` through ElfOnMac, 300x300, 10 s per run, same machine, back to back:

| Transport | Frames | CPU (user+sys) | Enqueue ms/frame | Pixel MB |
|---|---:|---:|---:|---:|
| `EOM_PRESENT=xputimage` | 17,700 | 3.90 s | 0.22 | 6,077 |
| `EOM_PRESENT=auto` (MIT-SHM) | 18,900 | 3.84 s | 0.00 | 6,489 |

The workload is unpaced, so the frame difference is not a latency claim. The
direct measurements are: the pixel payload leaves the X11 request stream, and
the per-frame enqueue cost drops from 0.22 ms to below the timer resolution.
XPutImage has to copy the full frame into the Xlib output buffer; XShmPutImage
only enqueues a request.

### 2.3 Native GLX backend (`src/lib/bind/graphics/glx_backend.{c,h}`)

- Loads the stock XQuartz `libGL.1.dylib` (explicit `EOM_GLX_LIBRARY` override)
  and resolves GLX entry points with `dlsym`/`glXGetProcAddressARB`.
- Opens a dedicated GLX connection with the XQuartz `libX11.6.dylib`, because
  the GLX extension state lives in the Xlib image libGL was linked against.
- Matches an FBConfig to the drawable visual, creates legacy or core-profile
  (4.1, then 3.2) contexts, tracks one context per drawable, swaps the
  drawable directly.
- `EOM_GLX_NATIVE=auto|0|1` (`EOM_PRESENT=glx` forces it). It is only tried as
  part of the hardware path (`EOM_GL_HARDWARE`, set by `--gpu`) or when
  explicitly requested.
- Full-frame presentation goes through `gl_dispatch_aliases.h`: every GL entry
  point used by `opengl.c` is a pointer refreshed on context switch, because
  OpenGL.framework and XQuartz libGL do not share dispatch for a GLX context
  (measured, see 3.1).

### 2.4 IOSurface interoperability probes

Host-only probes under `tests/` (see section 4) validate, when the host
supports it:

- IOSurface -> GLX texture via `CGLTexImageIOSurface2D`, sampled by the GPU and
  verified with `glReadPixels`;
- Metal -> IOSurface -> GL and GL -> IOSurface -> Metal in both directions;
- MoltenVK `VkImage` imported from an IOSurface (`VK_EXT_metal_objects`),
  written by the Vulkan GPU and verified through Metal;
- NV12 `CVPixelBuffer` plane import into Metal and GPU YUV->RGB conversion.

These are validation probes. They do not make the corresponding guest-facing
paths production features.

## 3. Verified results

### 3.1 GLX and dispatch

Standalone host probe (stock XQuartz, Apple M4 Pro):

```text
B1 direct=1 vendor=Apple renderer=Apple M4 Pro version=2.1 Metal - 91.7
B1 cgl_current=<non-null>
glx ext=1 query=1 version=1.4 fbconfigs=64
```

With a GLX context current, `OpenGL.framework` entry points do **not** render
into the GLX drawable (a probe linked only against the framework, resolving
GLX with `dlopen`, read back zeros after a clear). The same calls resolved from
`libGL` returned the correct pixels. This is why the alias table exists.

### 3.2 IOSurface, Metal, Vulkan and NV12

| Probe | Result |
|---|---|
| B2 IOSurface -> GLX texture -> GPU sample | PASS: `CGLTexImageIOSurface2D=0`, center `255,0,255` (magenta) |
| B3a Metal writes IOSurface, GL samples | PASS: center `255,128,0` (orange) |
| B3b GL renders into IOSurface FBO, Metal reads | PASS: BGRA `0xff00ff00` (green) |
| B4 MoltenVK imports IOSurface, GPU clear, Metal reads | PASS: `vkCreateImage=0`, center BGRA `0xff00ff00` |
| B5 NV12 planes into GL (`plane=0/1`) | **FAIL**: `CGLTexImageIOSurface2D` returns `kCGLBadValue` (10008) |
| B5 NV12 planes into Metal (texture cache) | PASS: Y/UV textures, GPU conversion matched the expected gray |
| B6 MIT-SHM attach / put | PASS inside the ElfOnMac process (`completion=1`); one standalone probe received no completion events, which the presenter tolerates |

### 3.2 Vulkan driver comparison

Both ICDs load through the same loader in the ElfOnMac process and complete a
GPU clear with a verified readback:

| Driver | Device API | GPU clear + readback | `VK_EXT_metal_objects` | Other interop extensions |
|---|---|---:|---|---|
| MoltenVK 1.4.2 | 1.2.357 | PASS (`0xff00ff00`) | **yes** (rev 2) | `VK_EXT_external_memory_metal`, `VK_KHR_external_{memory,semaphore,fence}`, `VK_KHR_portability_subset` |
| KosmicKrisp (LunarG SDK) | 1.4.370 | PASS (`0xff00ff00`) | no | `VK_EXT_external_memory_metal`, `VK_KHR_external_{memory,semaphore_fd,fence_fd}` |

Measured surface support (`VK_EXT_metal_surface`, a `CAMetalLayer`, no window):

| Driver | `VK_EXT_metal_surface` | Surface created | Surface caps | Formats |
|---|---:|---:|---|---:|
| MoltenVK | yes | yes | 2..3 images, 1x1..16384x16384 | 60 |
| KosmicKrisp | yes | yes | 3 images, app-chosen extent | 5 |

Consequence: the IOSurface import/export used by the GPU interop path is
MoltenVK-only today. KosmicKrisp can be used as the host Vulkan renderer (it is
selected through the loader like any ICD), but it cannot be the Vulkan side of
the IOSurface bridge without a new adapter based on its external-memory
extensions (not implemented here).

Selecting drivers (the ICD manifests in the downloaded packages contain
relative `library_path` values that do not resolve in the extracted layout; use
a manifest with the absolute dylib path or install it into the loader's search
directory):

```sh
export VK_DRIVER_FILES=/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json
# KosmicKrisp instead:
export VK_DRIVER_FILES=/path/to/libkosmickrisp_icd.json
# both: colon-separated; the loader enumerates one device per ICD
```

### 3.2.1 XGetImage cannot verify AppleGL output

With a stock XQuartz direct context, X11 pixel reads return the window's X11
backing content, not the GLX-rendered surface. A GL clear followed by
`glXSwapBuffers` leaves `XGetImage` unchanged, while a plain X11 GC fill is
visible. GL output therefore has to be verified with GL-side readback (as the
probes and the regression do); the X11 pixel path is used only for the
presenter, which does write the X11 drawable.

## 4. Tests

Host regression (added to CTest):

```sh
ctest --test-dir build -R 'glx_native|gpu_interop' --output-on-failure
```

`glx_native_regression`:

- rejects a drawable created by a different libX11 image (see 5.1);
- creates a direct GLX context on a drawable from the GLX connection, verifies
  the renderer string, clears to red, verifies the readback and swaps;
- imports an IOSurface and verifies sampled pixels when the context supports
  it, otherwise prints an explicit `SKIP` reason.

`gpu_interop_regression` (headless, no X server): imports an IOSurface into a
CGL context, verifies GL rendering into it by reading the IOSurface memory,
verifies GL sampling of a Metal-written IOSurface and Metal reading of a
GL-written one. The Vulkan IOSurface import is not in CTest; it was validated
with the probe recorded in section 3.2.

The test exits 77 (CTest skip) when no X display is available, which is the
normal headless CI case. The full existing suite is run with:

```sh
ctest --test-dir build --output-on-failure
```

## 5. Blockers and limitations (with reproduction)

### 5.1 Native GLX cannot present into guest-created windows in the current process layout

There are up to three libX11 images in one ElfOnMac process: the bundled macOS
libX11 (linked by the launcher), the XQuartz libX11 (used by XQuartz libGL),
and the guest's Linux libX11 (a separate ELF). Measured behavior:

- same Xlib image, two X connections, window from one connection, GLX on the
  other: rendering works (`glReadPixels` returns the cleared color);
- two different Xlib images, window from one, GLX from the other:
  `glXMakeCurrent` returns success but the read buffer is `GL_NONE` and all
  pixels are silently discarded (`glReadPixels` returns zeros).

Reproduction (host-only, no ElfOnMac internals): link a test against one
libX11, `dlopen` XQuartz `libGL.1.dylib` and `libX11.6.dylib`, create a window
with the linked Xlib, get the matching visual from the GLX display, create the
context on the GLX display and make it current on that window. Observed:
`made=1 draw=0x405 read=0 err=0x500 readback=0,0,0,0`. With both connections on
the same Xlib: `read=0x405 readback=255,0,0,255`.

Consequence: the backend refuses drawables whose creator does not share the
GLX Xlib (`same_xlib_image()`), instead of reporting a swap that shows
nothing. It is enabled only where that condition holds (the host regression,
and any future configuration that unifies the Xlib, for example windows created
through the GLX connection). The existing CGL FBO + presenter path remains the
production fallback for guests.

### 5.2 IOSurface import into the GLX context used by the backend

`CGLTexImageIOSurface2D` succeeds and samples correctly in a single-Xlib GLX probe
(B2), but returns `kCGLBadValue` for the backend's GLX context in the
multi-Xlib test process. The exact configuration difference has not been
isolated. The regression reports the skip instead of claiming success, and no
production path depends on it.

### 5.3 NV12 plane import into OpenGL

`CGLTexImageIOSurface2D` rejects both NV12 planes of a `CVPixelBuffer`
(`kCGLBadValue`), while Metal imports the same planes through
`CVMetalTextureCache`. A VA-API -> GL fast path therefore has to go through a
GPU color conversion (Metal) into a BGRA IOSurface, then GL. No VA-API
interop path was enabled in this checkout.

### 5.4 ShmCompletion

XQuartz delivered ShmCompletion in the ElfOnMac runs (`completion=1`) but not
in one standalone probe. The presenter treats it as optional: without
completion events it synchronizes with `XSync` before reusing a segment. It
never overwrites a segment the server may still be reading when completions
are known to work.

### 5.5 Vulkan X11 presentation

The Xlib Vulkan present path still copies the acquired image to a
host-visible buffer, waits for the queue and then submits the pixels through
the X11 presenter. Resource reuse across frames and virtual WSI semantics
(timeout, out-of-date, shared wait semaphores) are unchanged by this work. The
Vulkan -> IOSurface -> GLX route is proven only as a host probe (B4); it is not
wired into the guest WSI because the GLX presentation side is blocked (5.1).

### 5.6 VA-API

The VA-API driver already uses VideoToolbox and retains IOSurface-backed
frames. There is no `vaPutSurface` implementation and no guest external-handle
interop (DMA-BUF-style descriptors) in this checkout. `vaapi-copy` remains the
supported path for unmodified clients.

## 6. Backend selection

| Setting | Meaning |
|---|---|
| `EOM_PRESENT=auto` | MIT-SHM when attach succeeds, else XPutImage |
| `EOM_PRESENT=shm` | require MIT-SHM (falls back only if attach fails) |
| `EOM_PRESENT=xputimage` | force the compatibility transport |
| `EOM_PRESENT=glx` | request native GLX (subject to the Xlib gate) |
| `EOM_PRESENT_BUFFERS=1..3` | presenter ring size |
| `EOM_GLX_NATIVE=auto|0|1` | native GLX policy |
| `EOM_GLX_LIBRARY=/path` | explicit XQuartz libGL |
| `EOM_GPU_INTEROP=auto|off|required` | interop policy record |
| `EOM_GPU_REPORT=1` | print the capability record |
| `EOM_PRESENT_METRICS=1` | per-window presenter metrics |
| `EOM_PRESENT_VERIFY=1` | opt-in X11 pixel verification of presented frames |

## 7. Acceptance status

| Criterion | Status |
|---|---|
| XQuartz untouched, stock display/authentication | PASS (client libraries only) |
| Existing tests | PASS: 41/41 before the change, 43/43 after (41 existing + `glx_native` + `gpu_interop`) |
| No per-frame diagnostic XGetImage in production | PASS (verification is opt-in) |
| MIT-SHM avoids the full pixel payload in X11 requests | PASS when attach succeeds; measured |
| Ring bounded, slots never overwritten before server completion | PASS when completions are delivered; XSync-paced reuse otherwise |
| Native GLX with zero ElfOnMac readback | PASS in the validated same-Xlib configuration (host regression); **blocked for guest windows** (5.1) |
| Vulkan/IOSurface/VA-API guest-facing fast paths | NOT ENABLED; host probes only |
| AMD64 / Rosetta parity | NOT TESTED |
| Measured improvement without hidden regressions | MIT-SHM vs XPutImage measured (2.2.1); no wall-clock claim for GLX |
