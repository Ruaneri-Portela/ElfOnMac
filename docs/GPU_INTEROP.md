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

### 2.1 Capability record (`src/lib/eom/bind/graphics/gpu_caps.{c,h}`)

A single per-process record of what was actually probed (X11, MIT-SHM and
ShmCompletion, GLX direct/hardware, IOSurface, Metal, Vulkan Metal objects) plus
the backend policy from the environment. `EOM_GPU_REPORT=1` prints one
structured line; fields are only set by the module that performed the probe, so
"no" means either "not probed" or "probed and unavailable" according to the
documented source of each field.

### 2.2 Shared X11 presenter (`src/lib/eom/bind/graphics/x11_present.c`)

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

### 2.3 Native GLX backend (`src/lib/eom/bind/graphics/glx_backend.{c,h}`)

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
- draws a magenta frame through the overlay of an application-created window,
  captures every XQuartz window through the WindowServer and asserts at least
  500 magenta pixels on the main display; on a secondary display it reports
  the measured count and exits 77 (8.13). A blank capture (no screen-recording
  permission) also exits 77;
- imports an IOSurface and verifies sampled pixels when the context supports
  it, otherwise prints an explicit `SKIP` reason.

`gpu_interop_regression` (headless, no X server): imports an IOSurface into a
CGL context, verifies GL rendering into it by reading the IOSurface memory,
verifies GL sampling of a Metal-written IOSurface and Metal reading of a
GL-written one. It also uploads both NV12 planes of a `CVPixelBuffer` through
`eom_gpu_nv12_plane_upload` and compares the destination texture readback with
the plane bytes, and checks the fallback contract: an invalid plane returns an
error and leaves the destination texture intact, and a thread without a current
CGL context declines instead of touching GL. `gpu_cgl_share_regression`
measures the CGL import across target/format combinations on the main thread and
on a pthread with a shared context, and asserts that the imported texture is
visible and sampleable there. `gpu_vulkan_interop_regression` imports a BGRA IOSurface into
MoltenVK, clears it on the GPU and verifies the pixels through Metal.
`vulkan_import_regression` runs the guest Vulkan shim against the bridge and
MoltenVK: it imports a native VA-API token as BGRA and as per-plane R8/RG8
NV12 (with a Vulkan readback compared with the `CVPixelBuffer` planes),
rejects NV12/BGRA format mismatches, checks token lifetime and malformed
descriptors, and asserts the advertised device extension list stays the
filtered WSI set (no external-memory/DMA-BUF extension) and that the
`DMA_BUF` handle type is rejected. `vulkan_prime_guest_regression` is the
real guest consumer: a zig-cross-compiled ELF decodes H.264 on the virtual
VA-API device through FFmpeg, maps the surface to DRM PRIME, imports both
NV12 planes through the guest Vulkan shim and compares them with the CPU
download (details in 8.7). It is only registered when zig, matching FFmpeg
headers and the guest rootfs are available, and exits 77 without an ICD.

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

The Xlib Vulkan present path copies the acquired image to a host-visible
buffer, waits for that readback and then submits the pixels through the X11
presenter. The virtual WSI now implements the parts the bridge can honor:

- every wait semaphore of a `vkQueuePresentKHR` batch is consumed exactly
  once: a semaphore shared by several swapchains is deduplicated, and the
  aggregate result follows Vulkan precedence (first error, else
  `VK_SUBOPTIMAL_KHR`, else `VK_SUCCESS`) while `pResults` keeps the
  per-swapchain results;
- when the batch contains an X11 swapchain, wait semaphores are attached to
  the staging copy itself if the batch has a single X11 swapchain (one
  submission and one fence wait per frame); a batch with several swapchains
  still consumes all waits in one empty submission first (they may share a
  semaphore), and an all-native batch goes to a single host
  `vkQueuePresentKHR` call with the full swapchain and semaphore arrays;
- `VkPresentInfoKHR` pNext chains are walked bounded and validated
  (`VkPresentTimesInfoGOOGLE`, `VkPresentIdKHR`,
  `VkSwapchainPresentModeInfoEXT`, `VkSwapchainPresentFenceInfoEXT` payload
  arrays); well-formed hints are ignored because their extensions are not
  advertised, unreadable chains are rejected;
- `VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR` /
  `SHARED_CONTINUOUS_REFRESH_KHR` are filtered from the present-mode list and
  rejected at swapchain creation: `VK_KHR_shared_presentable_image` requires
  one permanently acquired image that the presentation engine accesses while
  the application renders (`VK_IMAGE_LAYOUT_SHARED_PRESENT_KHR`), and this
  presenter instead reads the image back at present time and blits a snapshot
  through X11; continuous refresh would never show later rendering, and
  `vkGetSwapchainStatusKHR` alone does not make the image shared.
  `VK_KHR_present_wait` / `VK_KHR_present_id` are likewise not advertised:
  `vkWaitForPresentKHR` has to complete when the image is presented to the
  user, the X11 presenter has no presentation-timing feedback (no X Present
  integration; `XSync` only confirms the request was processed), and the
  native present completes on an offscreen drawable, not the X11 window.
  `vkGetSwapchainStatusKHR` and `vkWaitForPresentKHR` resolve to NULL, the
  corresponding host feature bits are masked, and present hints are
  validated then ignored.

`vulkan_present_regression` (host CTest, real guest shim + bridge +
MoltenVK, exits 77 without an ICD/Metal) covers acquire, present with a wait
semaphore, a shared wait semaphore across two swapchains, multiple wait
semaphores, `pResults`, pNext validation of all four modeled hint structures
(unreadable nested arrays rejected), the masked present wait/id features and
the NULL `vkGetSwapchainStatusKHR`/`vkWaitForPresentKHR` entry points,
OUT_OF_DATE on resize, old-swapchain retirement and swapchain/device
destruction without `vkDeviceWaitIdle`. MoltenVK keeps spare drawables beyond the enumerated
images, so a deterministic `VK_TIMEOUT` cannot be forced in that test; the
bridge forwards the native acquire result unchanged.

The BGRA readback is handed to the presenter as ARGB32 (`EOM_X11_FMT_ARGB32`),
so no intermediate RGBA allocation or per-pixel swap happens; a staging ring
slot is reused only after its fence signals, and no `vkQueueWaitIdle` is issued
on that path. `EOM_PRESENT_METRICS=1` prints copy-wait, native-present and X11
times plus ring hits and folded/consumed waits. Measured on
`vulkan_present_regression` (64x64, 11 presents, three runs each): attaching
the waits to the copy reduces the empty wait submissions from 10 to 2
(`EOM_VK_NO_FOLD_WAITS=1` restores the old behaviour), while total present
time stays at 0.38-0.48 ms in both configurations - the removed submissions
are below the noise at this workload size. The readback itself remains: the
X11 presenter needs CPU/shared memory for MIT-SHM, and an IOSurface handoff
would have to go through GLX, whose IOSurface import still fails with
`kCGLBadValue` (5.2).

The Vulkan -> IOSurface -> GLX route is proven only as a host probe (B4); it
is not wired into the guest WSI because the GLX presentation side is blocked
(5.1).

### 5.6 VA-API

The VA-API driver already uses VideoToolbox and retains IOSurface-backed
frames. `vaPutSurface` is implemented for X11 drawables (8.16): the surface is
converted and scaled on the host and presented through the shared X11
transport; P010 surfaces are refused instead of being miscoloured. The
external-handle interop is the ElfOnMac descriptor contract (8.5-8.9), not a
generic Linux DMA-BUF. `vaapi-copy` remains the supported path for clients that
need CPU image access.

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
| `EOM_GLX_SWAP_TRACE=1` | per-swap trace: overlay geometry/map state and absolute X root position, swap timing, GL readback checksum |
| `EOM_GLX_SWAP_SYNC=0` | do not `XSync` after `glXSwapBuffers` (default is to sync) |
| `EOM_GPU_INTEROP=auto|off|required` | interop policy record |
| `EOM_GPU_IMPORT=0` | force the CPU plane upload (GPU upload is the default) |
| `EOM_GPU_VERIFY=1` | compare the GPU-uploaded plane with the decoded bytes (diagnostic readback) |
| `EOM_GPU_REPORT=1` | print the capability record |
| `EOM_PRESENT_METRICS=1` | per-window presenter metrics |
| `EOM_PRESENT_VERIFY=1` | opt-in X11 pixel verification of presented frames |

## 7. Acceptance status

| Criterion | Status |
|---|---|
| XQuartz untouched, stock display/authentication | PASS (client libraries only) |
| Existing tests | PASS: 56/56 (host CTest suite, XQuartz libX11 build) |
| No per-frame diagnostic XGetImage in production | PASS (verification is opt-in) |
| MIT-SHM avoids the full pixel payload in X11 requests | PASS when attach succeeds; measured |
| Ring bounded, slots never overwritten before server completion | PASS when completions are delivered; XSync-paced reuse otherwise |
| Native GLX with zero ElfOnMac readback | Opt-in; overlay presentation into guest windows works but is intermittent (8.3). CGL + presenter remains the default |
| Vulkan/IOSurface/VA-API guest-facing fast paths | VA-API DRM PRIME export + EGL/GL import enabled (8.5, 8.6); Vulkan descriptor import with per-plane R8/RG8 views works through IOSurface (MoltenVK) and host-pointer aliasing (KosmicKrisp); mpv `--hwdec=vaapi` with Vulkan output verified on both ICDs without a CPU pixel copy (8.9); multi-planar NV12 images are served virtually over the two plane images (bind, plane views, barriers, clears, image->buffer, buffer->image and plane-aware image->image copies, per-plane subresource layout), while combined COLOR views and blits stay unsupported (8.7); descriptor-backed memory can be re-exported with `vkGetMemoryFdKHR` for a round-trip whose token lifetime is the `VkDeviceMemory`. |
| AMD64 / Rosetta parity | NOT TESTED |
| Measured improvement without hidden regressions | MIT-SHM vs XPutImage measured (2.2.1); no wall-clock claim for GLX |

## 8. Update 2026-12-21: XQuartz Xlib, MIT-SHM fd transport, GLX overlay

### 8.1 Host Xlib comes from XQuartz

The build now prefers `/opt/X11` for X11 headers and libraries when XQuartz is
installed (MacPorts/Homebrew remain fallbacks). XQuartz `libGL` links its own
`libX11`; a drawable created by a different libX11 image makes GLX discard the
rendering even when `glXMakeCurrent` succeeds. With this change the launcher and
`libGL` share one libX11 image. `ctest`: 47/47 pass.

### 8.2 MIT-SHM fd transport (XCB)

`x11_present.c` can move pixels over XCB shared-memory file descriptors:
`xcb_shm_create_segment` first (server allocates), and if the server refuses it,
`xcb_shm_attach_fd` with a descriptor created by ElfOnMac. It uses a separate
XCB connection because libX11 cannot track XCB sequence numbers on the same
connection. Measured on XQuartz 2.9.0 with `x11_present_test`:

| Resolution | Backend | Ring | ms/frame | MiB/s |
|---|---|---:|---:|---:|
| 1280x720 | xshm-fd | 2 | 2.867 | 1226.3 |
| 1920x1080 | xshm-fd | 2 | 9.805 | 806.8 |
| 1920x1080 | xshm-fd | 3 | 10.291 | 768.6 |
| 2560x1440 | xshm-fd | 2 | 10.323 | 1362.3 |
| 3840x2160 | xshm-fd | 2 | 10.230 | 3092.9 |
| 1920x1080 | xputimage | 2 | 8.463 | 934.7 |

1920x1080 is above the 4 MiB macOS SysV per-segment limit and still presents
through `xshm-fd`. The numbers are enqueue throughput under bounded-ring
backpressure after a warm-up, not frame latency, and they are not asserted by
the test. No host `sysctl` is changed by the code or the test.

### 8.3 Native GLX into guest windows

Measured with a magenta frame: XQuartz displays GLX output only for drawables
created on the GLX connection. A window created by the application's own X11
connection renders and reads back correctly, but the swap never reaches the
window; a window created by the GLX connection displays the frame.

The backend now creates an override-redirect child of the guest window on the
GLX connection, sized to the guest client area, with an empty XShape input
region so the guest keeps input. `glXCreateContext` also returns a
compatibility context now: the old core marker forced a core-to-legacy context
switch that discarded display lists recorded in the core context. `glxgears`
then renders its red/green/blue gears into the guest window.

A direct measurement of what reaches the screen (WindowServer capture of the
XQuartz window) changes the reliability picture:

- the GL back-buffer readback is not a proxy for presentation: XQuartz's
  AppleGL returns black from `glReadPixels` on a viewable window drawable even
  when the swapped frame is on screen (a magenta frame was visible in the
  capture while the readback stayed `0x000000`), so the earlier
  "non-black back buffer" counts did not measure presentation;
- with the native window on the main Retina display, 12 of 12 `glxgears` runs
  displayed the gears (`screencapture` region capture, more than 1,000
  colored pixels); with the default placement at X root (0,0), which this
  machine maps to the secondary 1x display, only 6 of 12 runs did (3 of 8 and
  1 of 8 in two more series on that display);
- moving the same window to the main display flips the outcome, so the lost
  frames come from the WindowServer/XQuartz path of the secondary display,
  not from the GLX swap: `glXSwapBuffers` completes without an X error, the
  overlay is `IsViewable`, and the swap trace (`EOM_GLX_SWAP_TRACE=1`) shows
  no failed swap.

Native GLX therefore stays opt-in (`EOM_PRESENT=glx` or `EOM_GLX_NATIVE=1`);
the default remains CGL FBO + X11 presenter, verified with `xwd` (25,526
non-black pixels, repeated runs). The host regression now asserts the overlay
path end to end: it draws magenta through the GLX overlay and requires a
WindowServer capture to gain at least 500 magenta pixels, exiting 77 when no
X display or capture is available (headless CI).

`CGLTexImageIOSurface2D` still fails with `kCGLBadValue` (10008) in the GLX
context for both `GL_TEXTURE_2D` and `GL_TEXTURE_RECTANGLE`, so Vulkan and
VA-API IOSurface import into GLX is not enabled.

### 8.4 OpenCL

The guest shim exports `clCreateSubBuffer` (OpenCL 1.1) and `clCreateImage`
(OpenCL 1.2), forwarded to the host. `clinfo` (`--gpu`) reports one Apple
platform, "OpenCL 1.2", device "Apple M4 Pro", 16 compute units, a 256 max
work-group size and image support. The three host OpenCL regressions
(`opencl_handles`, `opencl_memory`, `opencl_dispatch`) pass, and two guest
CTest entries now record the runtime behavior:

- `opencl_vector_add_regression` builds an 8-element vector-add kernel through
  the shim (`clCreateProgramWithSource`, `clBuildProgram`,
  `clEnqueueNDRangeKernel`, `clEnqueueReadBuffer`) and verifies every result is
  9. This covers real kernel execution and a buffer roundtrip, not only
  dispatch.
- `opencl_clinfo_regression` runs `clinfo` through `--gpu` and requires the
  "OpenCL 1.2" device report with a non-zero platform count.

`clCreateImage` and `clEnqueueReadImage`/`clEnqueueWriteImage` are exported
and forwarded to the host. The guest vector-add probe also round-trips a 3x2
RGBA8 (`CL_UNSIGNED_INT8`) image with a padded row pitch of 16 bytes and
verifies every pixel. Events are bridged since 2026-12-22: every enqueue
accepts a wait list and an optional event output, and the shim exports
`clWaitForEvents`, `clGetEventInfo`, `clGetEventProfilingInfo`,
`clCreateUserEvent`, `clSetUserEventStatus`, `clRetainEvent` and
`clReleaseEvent`. The guest handle is an opaque token (`0xe04c...` tag) for a
host `cl_event`; the handle table keeps the reference count, `CL_EVENT_COMMAND_QUEUE`
and `CL_EVENT_CONTEXT` are translated back to the guest queue/context tokens
(NULL when the guest already released that object),
and `CL_EVENT_REFERENCE_COUNT` reports the guest-visible count (not the host
count, which also includes references held by queued commands). A blocking
enqueue with a wait list is issued non-blocking and then waited with the
bridge dispatch lock dropped, so a guest thread can still submit the commands
it depends on. Measured on the Apple M4 Pro GPU: event output, wait lists,
status, retain/release, user events and profiling on a
`CL_QUEUE_PROFILING_ENABLE` queue all work; profiling on a non-profiling
event returns `CL_PROFILING_INFO_NOT_AVAILABLE` (-7). Out-of-order queues
remain unsupported: the device reports `CL_DEVICE_QUEUE_PROPERTIES=0x2`
(`CL_QUEUE_PROFILING_ENABLE` only) and `clCreateCommandQueue` with
`CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE` returns NULL with `err=-30`, so
queues stay in order. The guest probe asserts all of these.

### 8.5 Virtual DRM device and VA-API surface export

`/dev/dri/card0` and `/dev/dri/renderD128` now exist in the guest (rooted and,
through exact path masks, native mode). They are ordinary files carrying the
shared `eom_drm_descriptor`; `hook_ioctl` serves the DRM `VERSION`, `GET_CAP`,
`PRIME_HANDLE_TO_FD`/`PRIME_FD_TO_HANDLE`, `GEM_CLOSE` and the basic mode
resource queries (`GETRESOURCES`, `GETCONNECTOR`, `GETENCODER`, `GETCRTC`,
`SETCRTC`). No native pointer, Mach port or IOSurface id is exposed to the
guest: `objects[]` are opaque in-process tokens.

`vaExportSurfaceHandle` is implemented for read-only `DRM_PRIME_2`/`DRM_PRIME_3`
exports. A native VideoToolbox frame is exported as a token; a CPU-only surface
carries its NV12 payload after the descriptor header. The returned fd is a
`dup` owned by the caller, so `dup`/`close`/`fcntl` have real descriptor
semantics. This is an ElfOnMac interop contract, not Linux DMA-BUF: an
IOSurface is not a DMA-BUF and no standard extension is advertised. Without
`VA_EXPORT_SURFACE_COMPOSED_LAYERS` the export returns one single-plane layer
per plane (the VLC consumer passes `flags = 0` and expects separate R8/GR88).

`vaAcquireBufferHandle`/`vaReleaseBufferHandle` are implemented for
`VAImageBufferType` buffers (standalone `vaCreateImage` images and images
derived from a surface by `vaDeriveImage`, the path VLC's GL converter uses).
The buffer is exported as the same virtual descriptor as above: a native token
when the surface still has a VideoToolbox frame, NV12 payload otherwise.
`VABufferInfo.handle` is the descriptor fd, owned by the caller until
`vaReleaseBufferHandle`, which closes it exactly once. Only
`VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME` is accepted (0 means "any"); other
memory types return `VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE`, and buffers
that are not image backing stores return
`VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE`.

Verified:

- `drm_device_regression` (host): node identification, `VERSION`, PRIME
  capability, mode resources, fd-to-handle/handle-to-fd round-trip, `dup`,
  `GEM_CLOSE`, and rejection of an ordinary fd.
- `va_prime_export_regression` (guest Python probe through
  `/dev/dri/renderD128`): `vaInitialize` 1.24, NV12 64x64 surface,
  `vaExportSurfaceHandle` with separate R8/GR88 layers (including
  `flags = 0`), descriptor header and plane layout, payload size and `dup`
  semantics.
- `va_buffer_handle_regression` (guest Python probe): derived and standalone
  images, descriptor header/planes/payload from `vaAcquireBufferHandle`,
  `dup`, second acquire/release rejection, unsupported memory type, and fd
  closure on release and on image destruction.

EGL DMA-BUF import is implemented in 8.6.

### 8.6 EGL DMA-BUF import and VA-API pure playback

`eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT)` now accepts the virtual DRM
descriptors from 8.5, and `glEGLImageTargetTexture2DOES` /
`glEGLImageTargetTexStorageEXT` bind them to textures through the GL bridge.
`EGL_EXT_image_dma_buf_import` and `EGL_KHR_image_base` are advertised, and
`GL_OES_EGL_image` / `GL_EXT_EGL_image_storage` are appended to the host GL
extension list (including `glGetStringi`/`GL_NUM_EXTENSIONS`). Y is uploaded as
`GL_R8`, interleaved UV as `GL_RG8`; the plane index is recovered from the
offset/pitch of the descriptor because consumers such as mpv always fill the
`PLANE0_*` attribute slots. `GL_TEXTURE_EXTERNAL_OES` is mapped to
`GL_TEXTURE_2D` on Apple GL.

Verified with mpv v0.42.0 (not the existing `vaapi-copy` mode):

```sh
./build/ElfOnMac --root assets/eom-alpine --x11 --gpu --vaapi \
  --bind /tmp/eomvid:/mnt/vid /usr/bin/mpv --no-audio --hwdec=vaapi \
  --vaapi-device=/dev/dri/renderD128 --vo=gpu --gpu-api=opengl \
  --gpu-context=x11egl --script=/mnt/vid/shot.lua --length=2 /mnt/vid/test.mp4
```

The log shows `Using hardware decoding (vaapi)` and `Using EGL dmabuf interop
via GL_EXT_EGL_image_storage`; the captured window screenshot matches the
software-decoded screenshot (same test pattern, colors and OSD). mpv opened its
VA display through X11 in this run; the `/dev/dri` DRM display is covered by
the probes in 8.5.

Remaining optimization: the plane upload still read the locked
`CVPixelBuffer` on the CPU with `glTexImage2D`. Decode and presentation stay on
the GPU, but a Metal conversion to BGRA IOSurface (or a working per-plane
IOSurface import into GL) removes that CPU copy.

GPU plane upload is now the default: Metal converts NV12 into cached BGRA IOSurfaces, `CGLTexImageIOSurface2D` imports them as `GL_TEXTURE_RECTANGLE_ARB` (`GL_RGBA8`/`GL_BGRA`/`GL_UNSIGNED_INT_8_8_8_8_REV`, the documented combination), and the result is copied into the application's texture. `EOM_GPU_VERIFY=1` compares every uploaded plane against the decoder frame (`max_diff=0` measured); `EOM_GPU_IMPORT=0` restores the CPU path.

**Correction (2026-12-21, re-measured): the failures came from an unsupported
target, not from the thread.** Apple's `CGLIOSurface.h` documents
`GL_TEXTURE_RECTANGLE_ARB` as the only accepted target, and the probes used
`GL_TEXTURE_2D`. With the documented combination (`GL_TEXTURE_RECTANGLE_ARB`,
`GL_RGBA8`, `GL_BGRA`, `GL_UNSIGNED_INT_8_8_8_8_REV`):

| Where | Import result |
|---|---|
| process main thread (standalone probe) | 0 (success) |
| secondary pthread, fresh CGL context | 0 (success) |
| secondary pthread, CGL context sharing the main-thread context | 0 (success) |
| mpv VO thread inside ElfOnMac | 0 (success) |
| `GL_TEXTURE_2D` + `GL_BGRA` + `GL_UNSIGNED_BYTE` (any thread) | 10008 |

The shared-context probe also verifies the design premise: a context created on
a pthread with the main-thread context as its share group reports
`glIsTexture(T)=1` for the imported texture and samples its content (magenta,
verified by drawing into an FBO). There is no main-thread affinity to work
around.

Implemented: `eom_gpu_nv12_plane_upload()` in `gpu_interop.m` imports the
Metal-converted BGRA IOSurface as a rectangle texture, attaches it to an FBO
and copies it into the application's R8/RG8 texture with
`glCopyTexSubImage2D`. The rectangle texture and FBO are created and deleted per
call, so no GL object outlives its context; only the IOSurface slots are cached
for the process lifetime. If the import, the Metal conversion or the copy
fails, the function returns non-zero and `opengl.c` falls back to the existing
CPU `glTexImage2D` upload. Verified in the ElfOnMac process with mpv VA-API:
both NV12 planes matched the CPU upload byte for byte
(`[EGL-GPU-VERIFY] plane=... bad=0 max_diff=0`), and paused-frame window
screenshots of the CPU and GPU paths are identical (320x240, 0 differing
bytes; the software decode differs from VA-API by at most 1 per channel). The
UV Metal import had been reading plane 0 because of a hardcoded plane index;
that is fixed.

Decision (2026-12-21): Vulkan interop is pursued in parallel (8.7). The CGL
route stays opt-in, not because of thread affinity but because it is newer than
the verified CPU fallback.

### 8.7 Vulkan DRM PRIME import (VA-API frames)

The Vulkan bridge understands the `eom_drm_descriptor` fd exported by
`vaExportSurfaceHandle` as an external memory handle. The guest only ever sees
opaque `VkDeviceMemory`/`VkImage` tokens.

Implemented:

- Guest shim (`src/lib/eom/bind/vulkan_shim.c`): `vkGetMemoryFdPropertiesKHR` and
  `VkImportMemoryFdInfoKHR` (`VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT`) in
  the `vkAllocateMemory` pNext chain. Before forwarding, the shim reads the
  descriptor and rejects wrong magic/ABI, non-surface kinds, foreign pids,
  bad object/plane indices, zero pitch and zero/oversized extents. Rejections
  return `VK_ERROR_INVALID_EXTERNAL_HANDLE`; they never dereference a native
  pointer.
- Host bridge (`src/lib/eom/bind/graphics/vulkan.c`): re-validates the descriptor,
  resolves `objects[0]` through the video token registry
  (`eom_video_token_retain_iosurface`), retains the `CVPixelBuffer` until the
  guest destroys the memory object, and consumes the import node instead of
  forwarding it to MoltenVK. Dedicated allocation info is dropped for imports
  because the `VkImage` is replaced at bind time.
- External-memory export (`vkGetMemoryFdKHR`): only a `VkDeviceMemory`
  created by importing one of these descriptors can be exported. The bridge
  mints a fresh opaque token for the imported native frame
  (`eom_video_token_register`), ties it to the memory object and writes an
  `eom_drm_descriptor` to a new unlinked file. The returned fd is an ordinary
  descriptor owned by the caller (dup/close are the host's file descriptor
  semantics; two exports are independent fds carrying the same token). The
  token is unregistered by `vkFreeMemory`, so fds that outlive the memory stop
  resolving. `OPAQUE_FD` and `DMA_BUF` both name the same descriptor
  transport; other handle types, plain (non-imported) memories and
  CPU-payload imports return `VK_ERROR_INVALID_EXTERNAL_HANDLE`.
- NV12 is exposed as per-plane views and as a virtual multi-planar image,
  never as NV12 or BGRA host memory: `VK_FORMAT_R8_UNORM` (Y) and
  `VK_FORMAT_R8G8_UNORM` (interleaved UV) are GPU-copied by a Metal kernel into
  their own single-plane IOSurfaces (`L008`/`RG88`, bytes per element 1/2) and
  imported through `VK_EXT_metal_objects` (`VkImportMetalIOSurfaceInfoEXT` in
  the `VkImageCreateInfo` pNext). A guest image of
  `VK_FORMAT_G8_B8R8_2PLANE_420_UNORM` is virtual: the bridge creates the two
  host plane images and translates memory requirements, bind (the same guest
  memory at two plane offsets), plane views, layout barriers, clears,
  image->buffer and buffer->image copies (a COLOR region is split into Y and
  UV), plane-aware image->image copies (COLOR/COLOR or matching plane
  aspects, also to/from the matching R8/RG8 plane view image) and
  `vkGetImageSubresourceLayout` (per-plane offset/row pitch/size; COLOR
  reports plane 0). It accepts one mip level, one array layer and
  non-disjoint images only; a combined COLOR view of the NV12 image and
  blits are rejected with `VK_ERROR_FORMAT_NOT_SUPPORTED` and an
  `EOM_VULKAN_TRACE` log (see the Vulkan constraints below). A BGRA image
  fed an NV12 token is rejected with `VK_ERROR_INVALID_EXTERNAL_HANDLE`; the
  bridge never relabels the planes as BGRA. The bridge enables
  `VK_EXT_metal_objects` internally when the ICD supports it.
- MoltenVK re-initializes the imported IOSurface contents during
  `vkBindImageMemory` when the guest memory type is host-visible (measured:
  the plane pattern is zeroed by the bind with memory type 1, flags `0xf`,
  while device-local type 0 keeps it). The plane copy therefore runs after the
  bind, not before it.

#### What the guest is told

The instance extension list is the static WSI set in `vulkan_shim.c`
(`VK_KHR_surface`, `VK_KHR_xlib_surface`, `VK_KHR_xcb_surface`). The device
extension list comes from the host enumeration filtered by the bridge
allowlist: `VK_KHR_swapchain`, `VK_KHR_image_format_list` and, when the host
has a transport for the descriptor import (`VK_EXT_metal_objects` or
`VK_EXT_external_memory_host`), `VK_KHR_external_memory`,
`VK_KHR_external_memory_fd`, `VK_EXT_external_memory_dma_buf` and
`VK_EXT_image_drm_format_modifier`.

`VK_KHR_shared_presentable_image`, `VK_KHR_present_wait` and
`VK_KHR_present_id` are never advertised, not even when
`EOM_VULKAN_EXTRA_EXTENSIONS` names them: the guest shim resolves neither
`vkGetSwapchainStatusKHR` nor `vkWaitForPresentKHR` (`vkGetDeviceProcAddr`
returns NULL instead of the generic no-op), the presentation path cannot keep
an image shared, and present timing is not tracked. The corresponding feature
bits (`VkPhysicalDevicePresentWaitFeaturesKHR`,
`VkPhysicalDevicePresentIdFeaturesKHR` and their present_wait2/present_id2
variants) are therefore explicitly reported false from
`vkGetPhysicalDeviceFeatures2`, regardless of what the host ICD supports. A guest that requests the extensions at
device creation has them dropped before the host device is created. Present
timing/id hints in the `vkQueuePresentKHR` pNext chain (all four modeled
structures, matched by their real Vulkan sType values) are validated and then
ignored, never forwarded.

The fd contract is an ElfOnMac descriptor, not a generic Linux DMA-BUF:
`vkGetMemoryFdPropertiesKHR`, the import path and `vkGetMemoryFdKHR` accept
`OPAQUE_FD` and `DMA_BUF` handle types only for descriptors produced by this
process. Only the linear modifier, single-plane R8/R8G8 images and virtual
multi-planar NV12 images are importable; foreign fds are rejected with the
documented Vulkan errors. Imported memory can be exported back (the token is
owned by the `VkDeviceMemory`), which makes import -> export -> import
round-trip; `VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT` is still not advertised
for image formats because an arbitrary image cannot be exported, only
descriptor-backed memory. See 8.9 for the measured contract and the two
backing transports. No generic DMA-BUF/PRIME interoperability is claimed.
External buffer handles are not bridged either:
`vkGetPhysicalDeviceExternalBufferProperties` reports no importable or
exportable handle types for any handle type (the descriptor import is
image-only), like the zeroed external fence/semaphore queries.

#### Verified consumers

`vulkan_import_regression` (host CTest, runs the real guest shim against the
real bridge and MoltenVK; exits 77 without an ICD):

- a valid native descriptor is accepted by `vkGetMemoryFdPropertiesKHR`;
- the token is retained once and released on `vkFreeMemory`;
- the BGRA IOSurface import succeeds and a Vulkan clear is read back through
  the `CVPixelBuffer`;
- R8 (64x64) and RG8 (32x32) imports of the same NV12 token succeed, and a
  Vulkan image-to-buffer copy matches the Y/UV planes of the `CVPixelBuffer`
  byte for byte;
- a multi-planar NV12 image binds to the NV12 token (two host plane images),
  its plane views are created and both planes read back correctly, while a
  BGRA image bound to an NV12 token is rejected at bind;
- the virtual NV12 image reports per-plane subresource layouts (COLOR aliases
  plane 0), accepts a COLOR buffer->image upload that lands Y then UV, and
  records a plane-aware image->image COLOR copy (the copy readback is skipped
  when the ICD silently drops texture-to-texture copies; measured on
  MoltenVK 1.4.2 here);
- a combined COLOR view of the virtual NV12 image and a `vkCmdBlitImage` on it
  are rejected with `VK_ERROR_FORMAT_NOT_SUPPORTED`;
- CPU-payload descriptors are rejected by both entry points;
- ordinary fds, bad magic, device-kind, foreign-pid and unknown-token
  descriptors are rejected with `VK_ERROR_INVALID_EXTERNAL_HANDLE`;
- an imported memory exports back through `vkGetMemoryFdKHR`: the fd carries
  a valid descriptor with a fresh token that resolves, a second export
  survives closing the first fd, `dup` shares the descriptor, the exported fd
  re-imports and binds, unsupported handle types and non-imported memory are
  rejected, and `vkFreeMemory` unregisters the token (a remaining fd no
  longer validates);
- the advertised device extension list is exactly the implemented WSI +
  descriptor-import set (swapchain, image_format_list, external_memory,
  external_memory_fd, external_memory_dma_buf, image_drm_format_modifier,
  plus the host's vertex_attribute_divisor when present); no generic
  external-memory extension and no shared-presentable-image/present-wait/
  present-id extension is advertised, and
  `vkGetPhysicalDeviceExternalBufferProperties` reports no importable or
  exportable buffer handle types.

`vulkan_prime_guest_regression` is the real guest consumer of the per-plane
path. It is a small ELF cross-compiled with zig (registered only when zig, host
FFmpeg headers matching the guest libav* and the guest rootfs are present). It
runs inside ElfOnMac and:

1. decodes one H.264 frame on the virtual VA-API device with FFmpeg's VA-API
   hwcontext (guest `libavcodec.so.63`/`libavutil.so.61`; the host FFmpeg 9.1
   headers are the same 63.24.100/61.19.100 versions);
2. maps the decoded surface to `AV_PIX_FMT_DRM_PRIME` **before** downloading it
   to the CPU: the CPU download hands the pixels back and drops the native
   frame, after which the export is a CPU-payload descriptor the Vulkan path
   rejects by design;
3. imports the Y plane as `VK_FORMAT_R8_UNORM` and the UV plane as
   `VK_FORMAT_R8G8_UNORM` from the exported descriptor, copies each back on the
   GPU and compares it byte for byte with the CPU NV12 download;
4. clears each imported image on the GPU and verifies the readback;
5. binds a multi-planar NV12 image, reads both planes back and compares them
   with the CPU NV12 download, and checks the `DMA_BUF` handle type.

Measured output (64x64 H.264, one keyframe):

```text
[VK-PRIME-GUEST] H.264 frame decoded on VA-API                        PASS
[VK-PRIME-GUEST] DRM PRIME descriptor mapped                          PASS
[VK-PRIME-GUEST] header magic=0x454f4d44 abi=1 kind=2 pid=... fourcc=0x3231564e 64x64 objects=1 planes=2 flags=0
[VK-PRIME-GUEST] DESCRIPTOR import extensions advertised              PASS
[VK-PRIME-GUEST] vkGetMemoryFdPropertiesKHR(OPAQUE_FD descriptor)     PASS
[VK-PRIME-GUEST] vkGetMemoryFdPropertiesKHR(DMA_BUF handle) accepted  PASS
[VK-PRIME-GUEST] plane content matches decoded frame                  PASS
[VK-PRIME-GUEST] clear readback matches                               PASS
[VK-PRIME-GUEST] multi-planar NV12 memory requirements                PASS
[VK-PRIME-GUEST] multi-planar NV12 memory imported                    PASS
[VK-PRIME-GUEST] multi-planar NV12 bind succeeds                      PASS
[VK-PRIME-GUEST] multi-planar NV12 plane 0 matches                    PASS
[VK-PRIME-GUEST] multi-planar NV12 plane 1 matches                    PASS
[VK-PRIME-GUEST] PASS (0 failures)
```

Remaining blockers and limitations:

- The virtual NV12 image covers only what the translation implements.
  Buffer<->image copies, plane-aware image->image copies, clears and
  `vkGetImageSubresourceLayout` are translated per plane. One mip level, one
  array layer and non-disjoint images only. Two view/blit cases remain
  unrepresentable and return `VK_ERROR_FORMAT_NOT_SUPPORTED`:
  - A combined COLOR view (`G8_B8R8_2PLANE_420_UNORM`) has no single host
    image to reference: a `VkImageView` names exactly one `VkImage`
    (`VkImageViewCreateInfo::image`) while the virtual image is two. The
    multi-plane view format must equal the image format
    (VUID-VkImageViewCreateInfo-format-12398), and once sampled the view
    requires a `VkSamplerYcbcrConversionInfo`
    (VUID-VkImageViewCreateInfo-format-06415) whose conversion matches the
    sampler (VUID-VkImageViewCreateInfo-pNext-06658). The guest shim exports
    no `vkCreateSamplerYcbcrConversion`, so the only legal use of a combined
    view (sampling with Y'CBCR conversion) cannot be expressed, and transfer
    commands take images rather than views. A BGRA temporary image is not
    that view either: its format differs from the Y'CBCR conversion, and it
    would have to be filled by a GPU conversion pass synchronized with every
    plane write, which the bridge does not record. A combined view also
    cannot be a render target or a storage/input attachment: a 4:2:0
    multi-planar format has no color-attachment or storage format features.
  - `vkCmdBlitImage` is invalid for multi-planar formats: they require a
    sampler Y'CBCR conversion, which blit forbids
    (VUID-vkCmdBlitImage-srcImage-06421,
    VUID-vkCmdBlitImage-dstImage-06422). The bridge records nothing for a
    virtual NV12 source or destination and returns
    `VK_ERROR_FORMAT_NOT_SUPPORTED`.
- The plane IOSurface is a snapshot filled at `vkBindImageMemory` time. A
  decoder that reuses the `CVPixelBuffer` for later frames must export and
  import again; the bridge does not track frame updates.
- mpv/libplacebo selects the per-plane R8/RG8 path (measured: mpv
  `--hwdec=vaapi` with Vulkan output completed playback with
  `VO: [gpu] ... vaapi[nv12]`). FFmpeg's Vulkan hwcontext is not usable on
  this host (see below).

Real guest consumer attempts:

mpv 0.42.0 / libplacebo 7.387, Vulkan `x11vk` output inside ElfOnMac:

```sh
timeout -k 1 30 ./build/ElfOnMac --root assets/eom-alpine --x11 --gpu --vaapi \
  /usr/bin/mpv --no-audio --hwdec=vaapi --vaapi-device=/dev/dri/renderD128 \
  --vo=gpu --gpu-api=vulkan --gpu-context=x11vk --length=1 /tmp/eom-test.mp4
```

The Vulkan device is created (MoltenVK 1.4.2, device API 1.2.357) with only
`VK_KHR_swapchain`, and VA-API hardware decoding is refused before any DRM
PRIME import:

```text
[vo/gpu/vaapi] libplacebo dmabuf interop requires support for PL_HANDLE_DMA_BUF import.
[vo/gpu] Loading failed.
```

FFmpeg 9.1 Vulkan hwcontext inside the same guest:

```sh
timeout -k 1 90 ./build/ElfOnMac --root assets/eom-alpine --gpu --vaapi \
  --bind /tmp/eomvid:/mnt/vid /usr/bin/ffmpeg -init_hw_device vulkan=vk \
  -init_hw_device vaapi=va:/dev/dri/renderD128 -hwaccel vaapi \
  -hwaccel_output_format vaapi -i /mnt/vid/test.mp4 \
  -vf hwmap=derive_device=vulkan -f null -
```

It fails at Vulkan device creation, before `hwmap`:
`[Vulkan] Device creation failure: VK_ERROR_INITIALIZATION_FAILED`. This is
not specific to the import path: on the native host (no ElfOnMac) FFmpeg 9.1
with MoltenVK also fails `-init_hw_device vulkan` (`Device creation failed:
-12` / `VK_ERROR_OUT_OF_HOST_MEMORY`), so FFmpeg's Vulkan hwcontext is not a
usable consumer here regardless of the bridge.

### 8.8 Guest API coverage and X11 roadmap audit

Every guest run below uses `timeout -k 1 N ./build/ElfOnMac --root
assets/eom-alpine ...` on the host from section 1, with the shims built by
`modules-gpu`/`modules-va`.

| API | App / command | Measured result |
|---|---|---|
| OpenCL | `/usr/bin/clinfo` (`--gpu`), `opencl_vector_add_regression` | PASS: one Apple platform, "OpenCL 1.2", device "Apple M4 Pro", 16 compute units, image support. The three host OpenCL regressions and the guest kernel-execution/buffer+image-roundtrip probe pass (8.4). |
| OpenGL | `glxinfo -B`, `glxgears`, `glxgears_fbconfig`, `glxgears_pixmap` (`--x11 --gpu`) | PASS: renderer "Apple M4 Pro", "4.1 Metal - 91.7". glxgears 3135.9 FPS, glxgears_fbconfig 2493.4 FPS (`GLX_SGIX_fbconfig` unsupported, it uses the first matching fbconfig), glxgears_pixmap 5053.4 FPS. `glxinfo -B` prints `Warning: GL error 0x500 at line 516` (a `GL_INVALID_ENUM` from its own core-profile query) and still exits 0. |
| GLES2 | `es2_info`, `es2gears_x11`, `mpv --opengl-es=yes` (`--x11 --gpu`); `libGLESv2.so.2` resolves to the GL shim (`ldd`: `/run/eom/gl/libGLESv2.so.2`) | PASS after the shim fix below: `EGL_VERSION: 1.5 ElfOnMac`, GL 4.1 Metal. `es2gears_x11` presented 9,600 frames in 10 s through `xshm-fd` with `waits=0 errors=0` (presenter metrics; it is a continuous benchmark, killed by `timeout`). `mpv --opengl-es=yes --vo=gpu --gpu-api=opengl --gpu-context=x11egl` logs "Trying to create GLES 2.x + context", exits 0 and writes its window screenshot; the shim underneath reports desktop `GL_VERSION='4.1 Metal - 91.7'`. `gles_depth_regression` and `gles_resize_regression` are the focused CTest probes (8.10). |
| OpenAL | `/usr/bin/openal-info` (`--gpu`), `openal_smoke_regression`, `openal_bridge_regression` | PASS: the smoke test reaches `AL_PLAYING`, `AL_SEC_OFFSET` and listener gain and is now a CTest entry; `openal_bridge_regression` covers the ABI and extension allowlist against a mock. openal-info reports ALC 1.1 with Apple's extensions plus `ALC Invalid Device`; its "0 Hz" and `0xFEFEFEFE` source counts are openal-info's own fallbacks, not values from Apple or ElfOnMac: `alcGetIntegerv` on Apple's OpenAL returns `ALC_ATTRIBUTES_SIZE=0` and leaves the `ALC_FREQUENCY`/source-count buffers untouched (the smoke probe asserts the untouched buffers). |
| VA-API | `vainfo` (X11 and DRM display), `mpv --hwdec=vaapi` | PASS: VA-API 1.24, "ElfOnMac VideoToolbox", H.264/HEVC/VP9/AV1/JPEG. mpv logs `Using hardware decoding (vaapi)` and `VO: [gpu] ... vaapi[nv12]`; `EOM_GPU_VERIFY=1` reports `bad=0` and `max_diff=0` for both NV12 planes. |
| Vulkan | `vulkaninfo --summary` and full `vulkaninfo` (`--x11 --gpu`) | PASS for device and surface enumeration: MoltenVK device API 1.2.357, Apple M4 Pro, Xlib and XCB surface types with 20 formats. The bridge still advertises only the filtered WSI set (8.7). |
| ffplay | `/usr/bin/ffplay`, software decode vs `-hwaccel vaapi` | Software decode + SDL window works. `-hwaccel vaapi` fails before decoding because ffplay initializes a Vulkan renderer (`Device creation failure: VK_ERROR_INITIALIZATION_FAILED`), the same FFmpeg 9.1 Vulkan hwcontext limitation recorded in 8.7; it is not an ElfOnMac VA-API failure. |

GLES2 shim fix: `es2gears_x11` exited 127 with `Error relocating
/usr/bin/es2gears_x11: glGetProgramInfoLog: symbol not found` (also
`glGetShaderInfoLog` and `eglCreatePixmapSurface`). `gl_shim.c` now forwards
the two info-log entry points and `egl_shim.c` exports
`eglCreatePixmapSurface` (returns `EGL_NO_SURFACE`: this shim presents to an
X11 window and has no pixmap backing). No other change was needed for the app
to run.

#### X11 roadmap audit

| Item | Status | Evidence |
|---|---|---|
| Asynchronous PBO readback | Implemented, on by default | `src/lib/eom/bind/graphics/opengl.c:459-466` (two-slot ring), `:499-539` (probe), `:639-666` (fence + map), `:710-745` (used by `hw_present`). Measured `[GL-PBO] enabled fence=glFenceSync` from es2gears_x11; `EOM_PBO=0` falls back to the blocking path (no `[GL-PBO]` line) and still presented 5,400 frames in 8 s (~675 FPS) through `xshm-fd` with 0 errors. |
| MIT-SHM / XCB fd presenter | Implemented and tested | `src/lib/eom/bind/graphics/x11_present.c:420-461` (`xcb_shm_create_segment` / `xcb_shm_attach_fd`), `:535-557` (completion drain, sync-paced reuse), `:806-851` (present). `x11_present_regression` verifies 1080p over the fd transport and now also the forced SysV path (`EOM_SHMFD=0` -> `backend=xshm` at 320x240). The XCB completion state is recorded from the first real completion (`:104-110`, `:535-556`); it was previously assumed at setup while the metrics showed `completion=-1`. |
| Native GLX reliability | Opt-in; deterministic on the main display, environment-dependent elsewhere | `src/lib/eom/bind/graphics/glx_backend.c` (overlay + bounded `IsViewable` wait, per-swap trace, `XSync` after swap). The WindowServer capture, not the GL back buffer, is the measurement: a magenta frame was on screen while `glReadPixels` on the viewable window drawable returned `0x000000`. glxgears displayed in 12/12 runs with the window on the main Retina display, 6/12 at the default X root (0,0) placement on the secondary 1x display (3/8 and 1/8 in two more series there). `glx_native_regression` asserts the overlay path through a capture (>=500 magenta pixels) and exits 77 without a display/capture; it places the test window on the main display (computed from the CoreGraphics display union, `EOM_GLX_TEST_X/Y` overrides) and passed 5/5 consecutive CTest runs with `magenta=0->49152 gained=49152`. The secondary-display loss remains a WindowServer/XQuartz behavior: the overlay is viewable and the swap completes without an X error, so the overlay sizing/placement code cannot correct it; re-measured 2026-12-22 (8.13) with the position hint: 12/12 on a virtual 1x secondary display, the physical 6/12 was not reproduced. |
| Vulkan virtual WSI | Implemented and tested where the bridge can honor it | `src/lib/eom/bind/graphics/vulkan.c` staging ring per swapchain (one fence per slot), X11 present path reads the image back and hands it to the X11 presenter. A single X11 swapchain attaches the present waits to the copy (no extra empty submission) and the BGRA readback goes to the presenter as ARGB32 without an RGBA conversion; `EOM_PRESENT_METRICS=1` reports the split. Present batches consume every wait semaphore exactly once (deduplicated), fill per-swapchain `pResults`, aggregate with Vulkan precedence, validate bounded pNext hint chains, and filter/reject shared-presentable-image modes. `vulkan_present_regression` (host CTest, real shim + bridge + MoltenVK, 77 without ICD/Metal) passes 21 checks: shared present-mode filtering and rejection, acquire, present with a wait semaphore, one wait semaphore shared by two swapchains, two wait semaphores, `pResults`, pNext hint acceptance and nested-array rejection for all four modeled hint structures, masked present wait/id features, absent `vkGetSwapchainStatusKHR`/`vkWaitForPresentKHR` entry points, image indices, zero-timeout acquire, OUT_OF_DATE on resize, old-swapchain retirement and teardown without `vkDeviceWaitIdle`. Still unsupported: shared-presentable images, present wait/id, and forwarding timing hints to the host (their extensions are never advertised, even through the `EOM_VULKAN_EXTRA_EXTENSIONS` debug hook). MoltenVK hands out spare drawables beyond the enumerated images, so a deterministic acquire timeout is not testable. Measured with `EOM_PRESENT_METRICS=1`: strict run `frames=11 ring=11/11 fold_waits=7 consume_waits=2 copy_wait_ms=0.50 present_ms=0.02 x11_ms=0.00 total_ms=0.56 pixel_mb=0.2`; resize run `frames=12 ring=12/12 fold_waits=8 consume_waits=2 copy_wait_ms=0.35 present_ms=0.01 x11_ms=0.00 total_ms=0.38`. The staged path waits only on its own submission fence; the remaining `vkQueueWaitIdle` is the no-ring allocation fallback, and the image-to-buffer readback is required by the X11 presenter. |

### 8.9 Vulkan VA-API hwdec on both ICDs, import-fd lifetime and WSI resize

Measured 2026-12-21 on the machine of section 1, mpv 0.42 / libplacebo 7.387,
with the KissXsis 960x720 H.264 opening.

#### Import contract

- The external-memory names of 8.7 are advertised only when the host has a
  transport for the import. Two transports are implemented: IOSurface through
  `VK_EXT_metal_objects` (MoltenVK), and the decoded plane aliased as host
  memory through `VK_EXT_external_memory_host` (KosmicKrisp).
- `vkGetMemoryFdPropertiesKHR`, `vkAllocateMemory` and `vkGetMemoryFdKHR`
  accept the `OPAQUE_FD` and `DMA_BUF` handle types only for
  `eom_drm_descriptor` fds produced by this process. Ordinary/foreign fds,
  bad magic, device-kind and foreign-pid descriptors are still rejected with
  `VK_ERROR_INVALID_EXTERNAL_HANDLE`.
- A memory imported this way can be exported back with `vkGetMemoryFdKHR`
  (`OPAQUE_FD` or `DMA_BUF`): the returned fd is a descriptor with a token
  owned by the `VkDeviceMemory`, so the round-trip import -> export ->
  `vkGetMemoryFdPropertiesKHR`/import works and `vkFreeMemory` invalidates the
  token. Exporting a memory that was not imported, or a CPU-payload import,
  returns `VK_ERROR_INVALID_EXTERNAL_HANDLE`.
- No other external handle type has a guest representation. Metal objects
  (IOSurface, MTLBuffer/Heap/Texture) and host pointers are names inside the
  host process that a Linux guest has no ABI for, and Win32/D3D, Android,
  Zircon and RDMA handles do not exist on this host. `OPAQUE_FD`/`DMA_BUF`
  over the ElfOnMac descriptor is the complete honest set; nothing else is
  advertised or accepted.
- Only `DRM_FORMAT_MOD_LINEAR`, single-plane R8/R8G8 images and NV12
  descriptors are importable. Multi-planar NV12 guest images are virtual (two
  host plane images) and support bind, plane views, barriers, clears,
  buffer<->image and plane-aware image->image copies and the per-plane
  subresource layout; a combined COLOR view and blits return
  `VK_ERROR_FORMAT_NOT_SUPPORTED` (the combined view can only be sampled
  through a Y'CBCR conversion the shim does not expose, and blitting
  multi-planar formats is forbidden by the spec; see 8.7). Other modifiers,
  handle types and formats also return `VK_ERROR_FORMAT_NOT_SUPPORTED` from
  the format queries or image creation.
  `vkGetImageDrmFormatModifierPropertiesEXT` reports LINEAR for DRM-imported
  images and `VK_ERROR_FORMAT_NOT_SUPPORTED` otherwise.
- The host-pointer transport is a linear image bound to the CVPixelBuffer
  plane. Measured pitch: 960 for the 960x720 Y plane and 960 for the 480x360 UV
  plane, i.e. exactly the plane width, so rows match without repacking.

#### Verified mpv commands

Both ICDs, one extracted frame, no `hwdec-copy`:

```text
Using hardware decoding (vaapi).
VO: [gpu] 960x720 => 1280x720 vaapi[nv12]
```

The KosmicKrisp `vo=gpu` window screenshot is identical to the MoltenVK one
(PSNR inf), and KosmicKrisp `gpu-next` against MoltenVK `vo=gpu` is 49.6 dB
(different scaling/dither, same content).

#### Import fd lifetime

libplacebo documents the fd in `VkImportMemoryFdInfoKHR` as ownership
transferred to the driver, dups it for its slab, and never closes the dup.
The bridge now closes that fd when the `VkDeviceMemory` is destroyed, guarded
by the recorded device/inode and by other live import records. Measured on a
looping playback: before the fix the guest process had 527 descriptor fds
backed by 11 files after 6 s; after it stays at 11-13 for the whole run. The
VA export master fd stays cached per surface and is closed with it
(`export_fd = -1` after close).

#### Window resize

`vkgears` aborted when the window manager changed the window from 301x303 to
302x303 (`Assertion failed: result == VK_SUCCESS (../src/vulkan/vkgears.c:
main: 1466)`) because acquire returned OUT_OF_DATE.

The default policy now keeps the valid swapchain images and presents them
scaled into the window (nearest neighbour, same 4-byte layout), returning
SUCCESS. `EOM_VK_WSI_STRICT=1` restores OUT_OF_DATE for acquire and present;
`vulkan_present_regression` runs with it and the new
`vulkan_resize_regression` runs the same binary in the default mode. `vkgears`
survived four resizes (500x400, 700x500, 400x300, 800x600) and kept presenting
(5680 frames in 5 s after the last resize, no assertion).

#### API version clamp

KosmicKrisp reports device API 1.4. libplacebo then uses core-1.3/1.4 entry
points (`vkQueueSubmit2`, `vkCmdPipelineBarrier2`, host image copy) that the
shim does not provide, and the generic no-op stub swallowed them: the first
frame was black and the process hung polling a timeline semaphore. The bridge
now reports at most 1.2 (the entry-point subset it implements) from
`vkGetPhysicalDeviceProperties`/`Properties2`. With the clamp, KosmicKrisp
presents the same one-frame video as MoltenVK (PSNR 95 dB).

The full suite is 77/77 with `ctest --test-dir build --output-on-failure`.

### 8.10 EGL/GLES2 depth buffer and drawable resize (regression-tested)

Two defects in the EGL/GLES2 path were found with guest probes:

- The core-profile FBO created for EGL had a color texture but no depth
  attachment, while `eglGetConfigAttrib(EGL_DEPTH_SIZE)` already returned 24.
  `GL_DEPTH_TEST` therefore always passed and 3D ES2 scenes (`es2gears`) drew
  in submission order. `core_fbo_ensure()` in `opengl.c` now attaches a
  `GL_DEPTH_COMPONENT24` renderbuffer; with `ELFONMAC_DEBUG` the bridge prints
  `depth_attach=36161` (`GL_RENDERBUFFER`). `glClear` now forwards the caller's
  mask instead of always clearing color and depth.
- The core FBO kept the size from `eglMakeCurrent`. After an X11 window resize
  the app's `glViewport` was forwarded but the FBO stayed small, and the
  presenter re-attached its SHM segments on every frame because it compared
  the frame size with the window size. The bridge now tracks the X11 drawable
  on `glViewport`/`eglSwapBuffers` (`core_resize`, without touching the app's
  viewport), refreshes the cached window geometry for resize tracking, and the
  presenter only reconfigures when a frame is larger than its transport
  buffer. The segment churn also removed the ring-full `GetInputFocus` wait
  that could block `es2gears_x11` indefinitely on the XCB fd transport
  (measured after the fix: 14,700 frames in 12 s, `waits=380`, no stall).

CTest (guest probes built with zig; `SKIP_RETURN_CODE 77` without a display):

- `gles_depth_regression`, headless EGL pbuffer: `EGL_DEPTH_SIZE=24`; the
  control draw without depth testing leaves the later far quad red, and with
  depth testing the center pixel stays green (`0,255,0,255`) after the far
  quad is drawn; a color-only `glClear` keeps depth, and `glDepthMask(FALSE)`
  suppresses depth writes (the second equal-depth quad wins only then).
- `gles_resize_regression`, override-redirect X11 window resized from 200x200
  to 400x300: the app viewport survives the swap and a pixel at (350,250),
  outside the old FBO, reads green.

ES3 is now served by the same bridge: the EGL config advertises
`EGL_OPENGL_ES3_BIT_KHR`, `eglCreateContext` accepts
`EGL_CONTEXT_CLIENT_VERSION=3` (and the minor-version attribute) and
`eglQueryContext` reports it back, and `libGLESv2.so.2` exports the ES3 core
entry-point set. Integer/pointer arguments are forwarded verbatim; scalar
float entry points have exact prototypes; `glClearDepthf`/`glDepthRangef` map
to the desktop forms. `#version 300 es` shaders go through the existing
ES-to-desktop translator, and `glTexStorage2D` resolves to the host's
`GL_ARB_texture_storage`. `gles3_regression` (headless EGL pbuffer) checks the
config/context bits, VAOs, sampler objects, `glTexStorage2D` +
`glTexSubImage2D`, `glClearBufferfv`, and samples a 2x2 texture at four points
with the expected colours.

Multisampling is offered by the EGL config: the shim advertises three configs
- single-sampled (id 1; the default and fallback), 2x (id 2) and 4x (id 3) -
sorted per EGL 1.5 (fewer sample buffers first, then more samples), with
`EGL_SAMPLES`/`EGL_SAMPLE_BUFFERS` answered per config by
`eglGetConfigAttrib` and `eglQuerySurface`. Sample counts are matched as
minimums, so a 0-sample request still gets the single-sampled config (it sorts
first), a 3x request is served by the 4x config, and a request above the host's
`GL_MAX_SAMPLES` matches nothing so the app can fall back. The 2x/4x configs
are backed by a multisampled bridge FBO (RGBA8 color plus 24-bit depth
renderbuffers, clamped to `GL_MAX_SAMPLES`, 4 on this host) that the app's
default framebuffer maps to; `hw_present` and direct default-framebuffer
readbacks resolve it with a blit into the single-sampled presentation texture
first, and `glGetIntegerv(GL_SAMPLES)` reports 4 while it is current. If the
multisampled renderbuffers cannot be allocated the bridge keeps the
single-sampled FBO.

The ES3 probe (`gles3_regression`, headless EGL pbuffer) checks the config
advertisement/selection rules, the 4x renderbuffer attachment, the front
primitive's exact color after the app-side resolve blit (blue quad over green
triangle over red), that the diagonal edge keeps 100 partially covered pixels
(0 on the single-sampled control), and the implicit resolve of a direct
readback; it also keeps the app-level path (`GL_MAX_SAMPLES=4`, a 2x
renderbuffer FBO resolves to 64,128,191). `gles_msaa_present_regression`
(window; SKIP 77 without a display) renders the same scene on a 4x window
surface, swaps twice (the PBO readback is one frame deep), reads the window
back with `XGetImage` and verifies the presented blue front quad, green
triangle, red background and 100 blended edge pixels, i.e. the resolve
reaches the presented window.

ES 3.1 is not offered: a 3.1 context request is clamped to
3.0 and none of `glDispatchCompute`, `glMemoryBarrier`,
`glShaderStorageBlockBinding`, `glTexStorage2DMultisample` or
`glBindVertexBuffer` is exported, because the bridge is desktop GL 4.1 (no
compute shaders, SSBOs or image load/store).

The multisample probe exposed an argument-ABI defect in the universal GL
forwarder: the guest toolchain (zig, aarch64 musl) puts 32-bit stack arguments
in 8-byte slots while the Darwin host packs two of them per slot. The forwarder
moves raw stack slots, so `glBlitFramebuffer`, `glTexSubImage3D` and
`glCompressedTexSubImage3D` lost their 32-bit stack arguments. They now forward
with those arguments pre-packed, which is the layout the host ABI reads.

VLC GL output exposed a capability-advertisement defect: the core-profile
extension string omitted `GL_ARB_texture_non_power_of_two`, so VLC padded
textures to powers of two and set `GL_UNPACK_ROW_LENGTH` to
`pitch * tex_width / visible_pitch`. For a 320-wide video plane (pitch 384)
uploaded into a 512-wide texture that is 614, i.e. each row starts 230 bytes
past the real one; OSD/subtitle text and software-decoded frames were sheared
while `xcb_x11` output (no GL upload) stayed crisp. Advertising NPOT - an
Apple GL 2.0+ capability that is core in 4.1 - makes VLC use exact texture
sizes. Measured on the same 4 s H.264 clip before/after: Y plane 512x256 with
row length 614 -> 320x240 with row length 384; subpicture 128x32 RGBA with
row length 237 -> 69x17 with row length 128. VLC 3.0.23 GL output then renders
the subtitle text and software-decoded frames correctly (frame dumps), and
VA-API GL output keeps correct colours. `gl_rowlen_regression` covers the
capability string and padded-pitch uploads for RGBA and GL_RED at pixel level
(SKIP 77 without a display).

### 8.11 VLC GL output: P010 pool surfaces and 10-bit fallback

VLC 3.0.23's `glconv_vaapi_x11` asks for `VA_RT_FORMAT_YUV420_10BPP` (P010)
whenever the decoder output is 10-bit. The shim rejected that pool, so the
video output died before the decoder could fall back:

```text
[glconv_vaapi_x11 gl error: vaCreateSurfaces: the requested RT Format is not supported
main video output error: video output creation failed
```

`vaCreateSurfaces` now accepts `VA_RT_FORMAT_YUV420` (NV12) and
`VA_RT_FORMAT_YUV420_10` (P010) with the matching `VASurfaceAttribPixelFormat`;
other RT formats (`YUV422`, `RGB32`, ...) still return
`VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT`, and a mismatched PixelFormat returns
`VA_STATUS_ERROR_ATTR_NOT_SUPPORTED`. P010 surfaces are real 16-bit two-plane
allocations (twice the NV12 bytes, pitch `2 * width`, chroma offset
`2 * width * height`): `vaDeriveImage` returns a P010 image,
`vaExportSurfaceHandle` returns R16/GR32 layers for separate exports (or one
P010 layer with two planes when composed), `vaAcquireBufferHandle` carries the
P010 payload, `vaPutImage`/`vaGetImage` copy 16-bit rows, and EGL import binds
R16/GR32 to `GL_R16`/`GL_RG16`.

10-bit decoding is still not implemented - the VideoToolbox bridge produces
8-bit NV12 only - and writing an NV12 frame into P010 storage is refused with
`VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT` instead of corrupting the frame. With
the pool allocation working, VLC's hwaccel setup fails cleanly and VLC falls
back to its software 10-bit decoder. Measured with a 320x240 HEVC Main10 test
pattern: the vout was recreated as `I0AL`, `Received first picture` was
logged, and the captured X11 window showed the expected
green/white/red/blue quadrants. For 8-bit H.264 the VA-API GL path stayed
active and the same quadrant pattern was correct in the captured window.

`va_surface_formats_regression` (guest Python probe) covers NV12 and P010
surface creation, derivation, export layers and plane layout, the 16-bit
put/get roundtrip, buffer-handle descriptor and payload, and the
YUV422/RGB32 plus mismatched-attribute rejections. The full suite is 77/77
with `ctest --test-dir build --output-on-failure`.

### 8.12 VLC shutdown stall after playback

This one is not a graphics defect. With `-I dummy --play-and-exit
--vout=dummy` (and also with `--aout=dummy`) VLC 3.0.23 finishes decoding
and then stalls in teardown; `-vvv` ends with:

```text
main input debug: waiting decoder fifos to empty
main libvlc debug: exiting
main playlist debug: deactivating the playlist
main playlist debug: incoming request - stopping current input
```

Sampling the process at the stall shows the main thread in
`rt_sigtimedwait` for `{SIGHUP,SIGINT,SIGQUIT,SIGTERM}`, the playlist thread
in `playlist_Deactivate` waiting for `input_dead`, the input thread in
`input_DecoderDelete` joining a decoder, and that decoder parked in musl's
private-condvar futex wait (`vlc_fifo_Wait` in `DecoderThread`) with a
cancellation pending and cancellation state `PTHREAD_CANCEL_MASKED`.

Root cause: musl implements `pthread_cancel` with an internal real-time
signal (`SIGCANCEL` = 33) that must make the target's blocking syscall
return `EINTR`. ElfOnMac queues RT signals itself and carries them with a
`SIGEMT` handler bridge. Once musl's cancel handler has run it masks
`SIGCANCEL` and re-raises it, and the carrier can no longer run a handler
for it. When the cancellation was requested while the decoder was already
parked, the futex never returned: musl never reached its cancellation
bookkeeping and the `vlc_testcancel()` after `vlc_fifo_Wait` never ran. A
bounded spurious wake (`EOM_COND_POLL_MS`) hid the bug by letting the wait
return; restricting it to `libvlccore.so.9.0.1+0x4cab8` identified that wait.

Fixes in the futex layer (`src/lib/eom/proc/threading.c`):

- the Linux tid of the waiting thread is recorded with the waiter, and a
  `SIGCANCEL` sent to another thread interrupts its innermost futex wait
  directly (wake word + wake), like the kernel's `EINTR`, instead of
  depending on the carrier signal being deliverable;
- `eom_futex_interrupt` only uses async-signal-safe primitives: no
  `getenv`/`stdio` (libsystem's `getenv` takes a lock the interrupted code
  may hold, which aborted the new stress test with a recursive
  `os_unfair_lock`);
- on Darwin arm64 a waiter sleeps on its own ulock word, whose wake the
  kernel checks atomically with the sleep, so an interrupt that lands
  between the last flag check and the sleep cannot be lost.

Measured after the fix, with no `EOM_COND_POLL_MS`: 9/9 runs exited 0 in
6.9-7.3 s (8 plain runs and one with `--aout=dummy`). Before the fix the
same command never exited in 20 s (8 consecutive plain runs killed by the
timeout, plus the debug/watchdog variants). `vlc_shutdown_regression` runs
the player without the poll bound and skips (77) when the rootfs or clip is
absent; `futex_interrupt_regression` is the host-level stress test for the
interrupt/sleep race.

### 8.13 GLX presentation: window placement, capture instrumentation and a 1x secondary display

Measured 2026-12-22 on the host of section 1. A virtual 1x secondary display
(`CGVirtualDisplay`, 1280x800 at (-1280,0), visible to
`CGGetActiveDisplayList` and to XQuartz as part of a 2792x949 X root) was
added next to the built-in Retina display (1512x982 points, 2x backing), so
the secondary-display question could be measured again.

- **Placement:** quartz-wm ignores the `XCreateWindow` position of a normal
  top-level window; every run landed at the main display's top-left. The
  regression now sets `USPosition|PPosition`, which quartz-wm honors:
  X root `(80,80)` -> macOS window `(-1200,113)` on the virtual display,
  X root `(1360,80)` -> `(80,113)` on the main display.
- **Client side:** the swap trace now reports the X root size, the screen,
  and the absolute root position of the guest window and of the overlay.
  Over 30 consecutive swaps the overlay and its parent were at the same root
  coordinate, both `IsViewable`, with `xerror=0` and 3.8-10.5 ms swap times
  (vsync-paced). The client swaps a frame into a viewable drawable.
- **WindowServer side:** a window capture (`screencapture -l`, decoded with
  ImageIO) showed the magenta frame in 12/12 runs on the main Retina display
  (49,152 magenta pixels = 256x192, the 128x96 window at 2x) and in 12/12
  runs on the virtual 1x display (12,288 = 128x96 at 1x). The 6/12 measured
  earlier on a physical secondary display was **not reproduced**; on this
  virtual display neither "secondary" nor "1x" alone loses frames. A
  physical display's scanout/compositing path may differ from a virtual
  one, so this does not disprove the earlier number - it just does not
  reproduce it.
- **Capture source:** `CGWindowListCreateImage`, resolved at runtime
  (obsoleted in the SDK), blocks in the ScreenCaptureKit proxy and returns a
  window image without the GLX content (magenta=0 after 2+ minutes, while
  `screencapture` of the same window returns the frame). The regression
  keeps `screencapture` as the WindowServer capture.
- **Regression:** `glx_native_regression` identifies the display of each
  captured XQuartz window from the CoreGraphics display list (bounds,
  main-display flag, backing scale) and maps the X root position with the
  measured offset (the X root spans the display union below the menu bar).
  It asserts at least 500 magenta pixels only on the main display and exits
  77, reporting the measurement, on secondary displays.

Screen-recording permission is an environment prerequisite. In this session a
capture launched from inside the test process returned an all-black image
while an external `screencapture` of the same held window returned the full
frame; the regression then reports `SKIP: WindowServer capture is blank` and
exits 77 instead of making a false claim. In that state the CTest suite is 76
passed plus `glx_native_regression` skipped.

### 8.15 Presenter benchmark matrix (p50/p95/p99)

`build/tests/x11_present_test` now records per-frame present times and prints
p50/p95/p99 in addition to the mean. Two consecutive runs on the machine of
section 1, ring=2 unless noted, 24-120 frames per size after warm-up; the
numbers are enqueue/backpressure times of `eom_x11_present_window_fmt`, not
scanout latency. They are printed, never asserted.

| Resolution | Transport | p50 ms (run1/run2) | p95 ms | p99 ms | MiB/s |
|---|---|---|---|---|---|
| 1280x720 | xshm-fd | 1.290 / 1.526 | 6.692 / 6.245 | 7.059 / 7.001 | 1221.8 / 1175.8 |
| 1280x720 | xputimage | 3.301 / 3.292 | 6.830 / 6.616 | 23.556 / 6.691 | 749.8 / 825.7 |
| 1920x1080 | xshm-fd | 9.994 / 10.079 | 11.700 / 11.978 | 23.097 / 25.249 | 783.3 / 772.9 |
| 1920x1080 | xshm-fd ring3 | 10.274 / 10.326 | 11.634 / 11.546 | 11.955 / 12.048 | 761.7 / 758.1 |
| 1920x1080 | xputimage | 9.684 / 9.566 | 15.329 / 14.293 | 16.151 / 15.511 | 834.5 / 862.9 |
| 2560x1440 | xshm-fd | 10.134 / 10.044 | 11.122 / 10.926 | 11.613 / 11.754 | 1382.8 / 1421.4 |
| 2560x1440 | xputimage | 9.415 / 9.900 | 14.572 / 14.127 | 22.721 / 16.857 | 1513.2 / 1479.8 |
| 3840x2160 | xshm-fd | 10.338 / 10.380 | 11.597 / 11.789 | 11.618 / 12.224 | 2996.7 / 3012.4 |
| 3840x2160 | xputimage | 9.910 / 10.182 | 10.639 / 15.353 | 14.670 / 16.139 | 3328.7 / 3168.9 |

Reading of the measurements:

- 720p is the only size where the transport itself is the bottleneck:
  MIT-SHM halves the median (1.3-1.5 ms vs 3.3 ms) and keeps the p99 at
  ~7 ms.
- From 1080p up the p50 is ~10 ms for both transports: the bounded ring
  waits for XQuartz/WindowServer to consume the image, so removing the
  protocol payload does not remove the server-side copy. XPutImage is not
  slower in the median there, but its p95 is consistently higher
  (14-15 ms vs 11-12 ms).
- The 1080p ring=2 p99 spikes (23-25 ms) were not present with ring=3
  (12 ms) in both runs; the p50 does not change. That is the measured reason
  to keep two slots as the default and three as an option, not a general
  latency claim.
- 4K is not slower than 1440p because the ring, not the pixel rate, limits
  the loop.

### 8.16 `vaPutSurface` for X11 drawables

The driver vtable had no `vaPutSurface` entry, while libva-x11 calls it
unconditionally: a guest using the legacy presentation API dereferenced NULL.
It is now implemented and covered by `va_put_surface_regression`.

- The shim validates the surface and rectangles (`srcw/srch = 0` means the
  whole surface; a zero destination is
  `VA_STATUS_ERROR_INVALID_PARAMETER`), refuses P010 with
  `VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT`, registers the surface with the
  host and forwards one `EOM_VIDEO_PRESENT_SURFACE` request (video ABI 5).
  Clip rectangles and deinterlacing flags are accepted and ignored (the X
  server clips drawing).
- The host converts NV12 to BGRA (BT.601 limited range, or BT.709 when the
  decoded frame carries `kCVImageBufferYCbCrMatrix_ITU_R_709_2`), scales
  nearest-neighbour into the destination rectangle and presents through the
  shared X11 transport at the requested offset (MIT-SHM when attached,
  reusable XImage/XPutImage otherwise).
- Measured: `va_put_surface_regression` creates a real X11 window, fills a
  64x64 NV12 surface (Y=81 U=90 V=240 -> red) and verifies with `XGetImage`
  a full-window present, a 32x32 present at (16,16) that leaves the rest of
  the window untouched, the zero-destination rejection and the P010
  rejection: `PASS (0 failures)`.
- Limitation: this is a CPU colour conversion feeding the X11 transport,
  not the GPU interop path; presentation is clipped to the window.

With the new regression the suite has 78 tests: 77 passed plus
`glx_native_regression`, which skips when the WindowServer capture is blank
(8.13).

### 8.17 Native Cocoa/Metal presentation verified (D4)

The native window path (`VK_EXT_metal_surface` with a NULL `pLayer`, which
makes ElfOnMac create the NSWindow and CAMetalLayer) now has an end-to-end
regression: `vulkan_native_present_regression`, the same
`vulkan_present_test` binary run with `EOM_VK_NATIVE_TEST=1`. It creates the
window, a real swapchain on it, clears an acquired image to magenta on the GPU
(`vkCmdClearColorImage`), presents it, resizes the window and recreates the
swapchain.

Measured:

```text
[VK-PRESENT] native metal surface created                               PASS
[VK-PRESENT] native Cocoa window exists                                 PASS
[VK-PRESENT] native surface capabilities                                PASS
[VK-PRESENT] native surface presents on the graphics queue              PASS
[VK-NATIVE] window=14378 extent=1600x1200 images=2..3
[VK-PRESENT] native swapchain created                                   PASS
[VK-PRESENT] native swapchain images                                    PASS
[VK-PRESENT] native frame cleared and presented                         PASS
[VK-PRESENT] native window resized                                      PASS
[VK-NATIVE] after resize drawable=642x482 surface=642x482
[VK-NATIVE] acquire after resize=1000001003
[VK-PRESENT] native frame presented after resize                        PASS
[VK-PRESENT] PASS (0 failures)
```

- Visible pixels: a WindowServer capture of the held window
  (`screencapture -l`, converted with `sips` and counted per pixel) has
  1,919,490 magenta pixels for the 1600x1200 content area at 2x (a run on a
  1x backing: 477,942 magenta pixels for 800x600). The content area is
  completely magenta; the remainder of the captured window is the title bar
  and shadow. This is capture evidence, not a renderer string.
- Resize: `eom_macos_window_resize()` changes the NSWindow content size and
  the CAMetalLayer drawable size; the surface extent follows exactly
  (drawable 642x482, surface 642x482, an odd size chosen so it differs at any
  backing scale) and the next acquire returns `VK_SUBOPTIMAL_KHR`
  (1000001003), not `OUT_OF_DATE` - the test accepts either and recreates the
  swapchain, which presents again.
- Fixed while testing:
  `eom_macos_offscreen_metal_layer_is()` returned true for any pointer when
  the offscreen layer list was nil (a message to nil returns 0, which is not
  `NSNotFound`), so creating a swapchain on the on-screen view sent
  `drawableSize` to an NSView and raised an NSException.

The extension remains internal to ElfOnMac: a Linux guest cannot supply a
real `CAMetalLayer`, so the bridge ignores `pLayer` and owns the window. A
guest app reaches it only through the shim's `vkCreateMetalSurfaceEXT`; it is
not in the advertised instance extension list.

### 8.18 EGL over the native GLX backend: renders opt-in, presentation not verifiable here

The EGL window-surface path tries the native GLX backend when it is opted in
(`EOM_PRESENT=glx` or `EOM_GLX_NATIVE=1`): `GL_OP_EGL_MAKECURRENT` calls
`native_make_current()` and `GL_OP_EGL_SWAP` calls `eom_glx_swap()`.

First measurement: swaps succeeded on a viewable overlay (823 in 6 s, 0 X
errors), but every draw returned `GL_INVALID_OPERATION` (0x502) and the GLX
back buffer stayed black. Two bridge caches are context-local but were reused
across the CGL/GLX switch:

- `resolve_gl_proc()` cached entry points for the process lifetime, so a name
  resolved against OpenGL.framework stayed bound after GLX became current
  (and the reverse);
- the emulated VAO and index VBO were created in the CGL context and their
  names were mapped into the GLX context.

Both are per-backend now: `gl_dispatch_aliases_refresh()` clears the proc
cache, and `gl_emu_context_sync()` drops the emulated VAO/index VBO when
`eom_glx_is_current()` changes; the VAO behind the app's "bind 0" is created
lazily in the current context (the abandoned names leak once per switch,
because the old context is no longer current to delete them).

After the fix, `es2gears_x11` on the GLX backend reads back animated frames
from the GLX back buffer (`EOM_PRESENT_VERIFY=1`, every 60 frames):

```text
verify frame=60  vp=300x300 nonblack=1340 colored=759 checksum=0x66abae762d7c42ef
verify frame=120 vp=300x300 nonblack=1340 colored=758 checksum=0xaebce8379f89efc0
verify frame=180 vp=300x300 nonblack=1340 colored=763 checksum=0xbcf5d3dcb0df3a45
```

Visible presentation could not be asserted in this session: the WindowServer
capture of GLX content is blank here - the same environment limitation that
makes `glx_native_regression` skip (8.13) - for the EGL overlay as well as for
the plain GLX test. The back-buffer readback is not a presentation proof.

The CGL FBO path remains the default and the one with captured-pixel
evidence. EGL-over-GLX is opt-in, now renders, and is not advertised as
visually verified until a capture on the main display is available.

#### EGL semantics on the GLX path (measured)

`egl_glx_semantics_guest.py` (CTest `egl_window_semantics_regression`, and
`egl_glx_semantics_regression` with `EOM_PRESENT=glx`) creates an X11 window,
an EGL window surface and an ES2 context, and measures the same items on both
backends:

| Item | CGL default | GLX opt-in |
|---|---|---|
| `EGL_WIDTH`/`EGL_HEIGHT` after `XResizeWindow` 200x150 -> 260x190 | 260x190 (follows) | 260x190 (follows) |
| `eglSwapInterval(1)` / `(0)` | accepted; median swap 0.55 / 0.54 ms - the pixel present never waits for vsync | forwarded to `glXSwapIntervalEXT`: median swap 5.9 ms (0) vs 8.3 ms (1) |
| `EGL_SWAP_BEHAVIOR` query | `EGL_BUFFER_DESTROYED` (0x3095) | same |
| set `EGL_SWAP_BEHAVIOR=PRESERVED` | refused (0) | refused (0) |
| `EGL_KHR_buffer_age` after a swap | advertised; age 1 (0 after a resize, 1 again after the next swap) | advertised; age 0 (window back buffer undefined) |
| `eglCreateContext` handles | 0x1, 0x2 (share=0x1), 0x3 (share=None) | same |
| object visibility | ctx2 sees ctx1's shader, ctx3 does not, ctx1 keeps it | same |

Three shim defects were found and fixed while measuring:

- `eglQuerySurface(EGL_WIDTH/HEIGHT)` returned a fixed 320x240 for window
  surfaces; it now follows the live X11 geometry (`XGetGeometry`).
- `EGL_SWAP_BEHAVIOR` returned an invalid 0 while `PRESERVED` was silently
  accepted; `DESTROYED` is now reported and `PRESERVED` is refused.
- `EGLNativeDisplayType` was `int`, truncating the `Display *` to 32 bits and
  breaking any X11 query made from EGL; it is `void *` now.

Each EGL context now owns a CGL context (`CGLCreateContext` with the parent
as the share context when a share handle is given) plus its FBO/VAO/buffer-age
state, swapped into the bridge globals on make-current; `gles3_probe` now asks
for the real share group instead of relying on the old single context.

Remaining limitations: `eglSwapInterval` is applied (GLX swap control on the
overlay drawable, `kCGLCPSwapInterval` on the CGL context), but the CGL
present path is an X11 pixel put and never waits for vsync, so the interval
has no observable pacing effect there; buffer age is meaningful only on the
CGL path (the GLX window back buffer is undefined after a swap and XQuartz
has no GLX buffer-age extension).

## 9. Capability manifest by API

Measured in this tree on the machine of section 1. "Supported" means a
regression in this checkout exercises it; "partial" means a documented
subset works and the rest is rejected or absent; "unsupported" means no
implementation. Regression names are CTest entries.

| API | Verdict |
|---|---|
| OpenGL (desktop) | supported; native GLX presentation opt-in |
| GLES | supported (ES2/ES3); ES 3.1 unsupported |
| VA-API | supported for decode/export and X11 `vaPutSurface` |
| Vulkan | supported subset (WSI + descriptor import) |
| OpenCL | supported; out-of-order queues unsupported |
| OpenAL | supported |
| X11 presentation | supported (MIT-SHM, XPutImage fallback) |

### OpenGL (desktop)
- Supported: GL 4.1 context and FBO rendering through the Apple GL bridge,
  shader/program/texture objects, readback and X11 presentation; direct GLX
  context creation; IOSurface <-> CGL texture import for the documented
  target/format; padded row-length uploads.
- Partial: native GLX presentation into guest windows is opt-in and
  deterministic only on the main Retina display (the WindowServer/XQuartz
  path loses frames on the secondary display while the swap itself
  succeeds). IOSurface import into the backend's GLX context returns
  `kCGLBadValue` (10008). Direct NV12 plane import into GL is rejected, so
  VA-API frames reach GL through a Metal NV12 -> BGRA IOSurface conversion.
- Unsupported: verifying AppleGL output through `XGetImage` (the X11 backing
  store does not contain GLX-rendered pixels).
- Regressions: `glx_native_regression`, `gpu_interop_regression`,
  `gpu_cgl_share_regression`, `gl_rowlen_regression`,
  `x11_present_regression`.

### GLES (EGL + GLES2/GLES3)
- Supported: EGL 1.5 configs (single-sampled, 2x and 4x MSAA), GLES2 and
  GLES3 entry points translated to desktop GL 4.1, ES3 shaders, depth
  attachment, drawable resize tracking, multisampled FBO resolve on present.
- Partial: ES 3.0 only (a 3.1 request is clamped and no compute/SSBO/image
  load-store entry points are exported); `eglCreatePixmapSurface` returns
  `EGL_NO_SURFACE`. The opt-in native GLX branch (`EOM_PRESENT=glx`) renders
  into the GLX back buffer after the per-context object fix, but visible
  presentation could not be verified in this environment (8.18); the CGL FBO
  bridge remains the default.
- Unsupported: ES 3.1 and later.
- Regressions: `gles_depth_regression`, `gles_resize_regression`,
  `gles3_regression`, `gles_msaa_present_regression`,
  `egl_pbuffer_regression`.

### VA-API
- Supported: VA-API 1.24 decode (H.264/HEVC/VP9/AV1/JPEG) through
  VideoToolbox; NV12 and P010 surface allocation, derivation and put/get;
  DRM PRIME 2/3 surface export; image buffer handles; EGL DMA-BUF import of
  the exported descriptor.
- Partial: P010 storage exists but decoding is 8-bit NV12 only (writing NV12
  into P010 is refused); `vaPutSurface` targets X11 drawables only, converts
  NV12 on the CPU (nearest-neighbour scaling, no deinterlacing) and refuses
  P010 - a DRM drawable returns `VA_STATUS_ERROR_UNIMPLEMENTED` because the
  virtual DRM device has no framebuffer/scanout presentation path; the
  exported fd is an ElfOnMac descriptor, not a generic Linux DMA-BUF.
- Regressions: `va_prime_export_regression`,
  `va_buffer_handle_regression`, `va_surface_formats_regression`,
  `va_put_surface_regression`, `egl_dmabuf_import_regression`,
  `va_nv12_metal_regression`.

### Vulkan
- Supported: device/queue/command-buffer synchronization subset, Xlib/XCB
  WSI and swapchain presentation through MoltenVK (or KosmicKrisp), BGRA
  IOSurface import via `VK_EXT_metal_objects`, decoded-plane aliasing via
  `VK_EXT_external_memory_host`, virtual multi-planar NV12 images (bind,
  plane views, barriers, clears, buffer<->image, plane-aware image copies,
  per-plane layout), descriptor-backed memory re-export, resize handling,
  native Cocoa/Metal surface presentation with verified visible output
  (8.17, extension internal to ElfOnMac).
- Partial: the device API is clamped to 1.2 (the implemented entry-point
  subset); only the filtered WSI + descriptor-import extensions are
  advertised; the NV12 plane image is a snapshot taken at bind time.
- Unsupported (rejected, with reason): combined COLOR views of multi-planar
  NV12 (the only legal use needs a sampler Y'CBCR conversion the shim does
  not expose), blits on multi-planar formats (forbidden by the spec),
  shared-presentable images (the presentation engine never shares the guest
  image), present wait/id (the X11 presenter has no presentation-timing
  feedback), external fence/semaphore and buffer handles, generic DMA-BUF,
  non-linear modifiers.
- Regressions: `vulkan_dispatch_regression`, `vulkan_import_regression`,
  `vulkan_present_regression`, `vulkan_resize_regression`,
  `vulkan_native_present_regression`, `vulkan_prime_guest_regression`,
  `vulkan_shim_regression`, `gpu_vulkan_interop_regression`.

### OpenCL
- Supported: platform/device query, contexts, in-order command queues,
  buffers, sub-buffers, images with enqueue read/write, programs, kernels,
  and events: event output from every enqueue, wait lists,
  `clWaitForEvents`, `clGetEventInfo` (queue/context translated to guest
  tokens), retain/release with guest-visible reference counts, user events,
  profiling on `CL_QUEUE_PROFILING_ENABLE` queues.
- Partial: context/build callbacks are dropped (guest callbacks cannot run
  on the host framework's thread); `clGetExtensionFunctionAddress` returns
  NULL (host pointers are not guest addresses); one Apple platform/GPU
  device.
- Unsupported: out-of-order queues - the device advertises only
  `CL_QUEUE_PROFILING_ENABLE` (0x2) and the host returns NULL with err=-30
  for `CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE`; the bridge does not fake the
  property.
- Regressions: `opencl_handles_regression`, `opencl_memory_regression`,
  `opencl_dispatch_regression`, `opencl_vector_add_regression`,
  `opencl_clinfo_regression`.

### OpenAL
- Supported: AL/ALC 1.1 core through Apple's OpenAL: context/device
  creation, listener, sources, buffers, playback state, offsets and gain.
- Partial: `openal-info`'s odd values ("0 Hz", `0xFEFEFEFE` source counts)
  are its own fallbacks; Apple's `alcGetIntegerv` returns
  `ALC_ATTRIBUTES_SIZE=0` and leaves the frequency/source-count buffers
  untouched.
- Regressions: `openal_smoke_regression`, `openal_bridge_regression`.

### X11 presentation
- Supported: window/event handling through XQuartz, MIT-SHM presentation
  over XCB shared-memory fds and SysV, `XPutImage` fallback, bounded ring with
  completion-driven or `XSync`-paced reuse, optional per-window metrics.
- Partial: ShmCompletion is not always delivered (the presenter then falls
  back to `XSync` pacing); pixel verification is opt-in.
- Regressions: `x11_present_regression`, `glx_native_regression`,
  `gles_msaa_present_regression`.
