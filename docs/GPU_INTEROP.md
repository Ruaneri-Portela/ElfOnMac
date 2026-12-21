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
  rejected at swapchain creation: without `vkGetSwapchainStatusKHR` and a
  shared presentation engine the semantics cannot be honored.
  `VK_KHR_present_wait` / `VK_KHR_present_id` are likewise not advertised.

`vulkan_present_regression` (host CTest, real guest shim + bridge +
MoltenVK, exits 77 without an ICD/Metal) covers acquire, present with a wait
semaphore, a shared wait semaphore across two swapchains, multiple wait
semaphores, `pResults`, pNext validation, OUT_OF_DATE on resize,
old-swapchain retirement and swapchain/device destruction without
`vkDeviceWaitIdle`. MoltenVK keeps spare drawables beyond the enumerated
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
| `EOM_GLX_SWAP_TRACE=1` | per-swap trace: overlay geometry/map state, swap timing, GL readback checksum |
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
| Vulkan/IOSurface/VA-API guest-facing fast paths | VA-API DRM PRIME export + EGL/GL import enabled (8.5, 8.6); Vulkan descriptor import with per-plane R8/RG8 views works through IOSurface (MoltenVK) and host-pointer aliasing (KosmicKrisp); mpv `--hwdec=vaapi` with Vulkan output verified on both ICDs without a CPU pixel copy (8.9); multi-planar NV12 images are served virtually over the two plane images (bind, plane views, barriers, clears, image->buffer copies), while combined COLOR views and image-to-image copies stay unsupported (8.7). |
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

`clCreateImage` is forwarded, but the shim does not export
`clEnqueueReadImage`/`clEnqueueWriteImage`, so an image roundtrip is neither
claimed nor tested; the image capability above is what the host reports.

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
IOSurface is not a DMA-BUF and no standard extension is advertised.

Verified:

- `drm_device_regression` (host): node identification, `VERSION`, PRIME
  capability, mode resources, fd-to-handle/handle-to-fd round-trip, `dup`,
  `GEM_CLOSE`, and rejection of an ordinary fd.
- `va_prime_export_regression` (guest Python probe through
  `/dev/dri/renderD128`): `vaInitialize` 1.24, NV12 64x64 surface,
  `vaExportSurfaceHandle` with separate R8/GR88 layers, descriptor header and
  plane layout, payload size and `dup` semantics.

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

- Guest shim (`src/lib/bind/vulkan_shim.c`): `vkGetMemoryFdPropertiesKHR` and
  `VkImportMemoryFdInfoKHR` (`VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT`) in
  the `vkAllocateMemory` pNext chain. Before forwarding, the shim reads the
  descriptor and rejects wrong magic/ABI, non-surface kinds, foreign pids,
  bad object/plane indices, zero pitch and zero/oversized extents. Rejections
  return `VK_ERROR_INVALID_EXTERNAL_HANDLE`; they never dereference a native
  pointer.
- Host bridge (`src/lib/bind/graphics/vulkan.c`): re-validates the descriptor,
  resolves `objects[0]` through the video token registry
  (`eom_video_token_retain_iosurface`), retains the `CVPixelBuffer` until the
  guest destroys the memory object, and consumes the import node instead of
  forwarding it to MoltenVK. Dedicated allocation info is dropped for imports
  because the `VkImage` is replaced at bind time.
- NV12 is exposed as per-plane views and as a virtual multi-planar image,
  never as NV12 or BGRA host memory: `VK_FORMAT_R8_UNORM` (Y) and
  `VK_FORMAT_R8G8_UNORM` (interleaved UV) are GPU-copied by a Metal kernel into
  their own single-plane IOSurfaces (`L008`/`RG88`, bytes per element 1/2) and
  imported through `VK_EXT_metal_objects` (`VkImportMetalIOSurfaceInfoEXT` in
  the `VkImageCreateInfo` pNext). A guest image of
  `VK_FORMAT_G8_B8R8_2PLANE_420_UNORM` is virtual: the bridge creates the two
  host plane images and translates memory requirements, bind (the same guest
  memory at two plane offsets), plane views, layout barriers, clears and
  image->buffer copies. It accepts one mip level, one array layer and
  non-disjoint images only; a combined COLOR view of the NV12 image, blits,
  image-to-image copies and buffer-to-image copies are rejected with
  `VK_ERROR_FORMAT_NOT_SUPPORTED` and an `EOM_VULKAN_TRACE` log. A BGRA image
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

The fd contract is an ElfOnMac descriptor, not a generic Linux DMA-BUF:
`vkGetMemoryFdPropertiesKHR` and the import path accept `OPAQUE_FD` and
`DMA_BUF` handle types only for descriptors produced by this process. Only
the linear modifier, single-plane R8/R8G8 images and virtual multi-planar NV12
images are importable; foreign fds are rejected with the documented Vulkan
errors. See 8.9 for the measured contract and the two backing transports. No
generic DMA-BUF/PRIME interoperability is claimed.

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
- CPU-payload descriptors are rejected by both entry points;
- ordinary fds, bad magic, device-kind, foreign-pid and unknown-token
  descriptors are rejected with `VK_ERROR_INVALID_EXTERNAL_HANDLE`;
- the advertised device extension list is exactly swapchain +
  image_format_list, and the `DMA_BUF` handle type is rejected.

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

- The virtual NV12 image covers only what the translation implements. A
  combined COLOR image view (format `G8_B8R8_2PLANE_420_UNORM`) cannot be
  represented by two host images and is rejected with
  `VK_ERROR_FORMAT_NOT_SUPPORTED`; `vkCmdBlitImage`, `vkCmdCopyImage`,
  `vkCmdCopyBufferToImage` and `vkGetImageSubresourceLayout` on a virtual image
  are rejected the same way (the COLOR image->buffer copy is implemented and
  packs Y then UV, and clears are translated per plane). One mip level, one
  array layer and non-disjoint images only.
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
| OpenCL | `/usr/bin/clinfo` (`--gpu`), `opencl_vector_add_regression` | PASS: one Apple platform, "OpenCL 1.2", device "Apple M4 Pro", 16 compute units, image support. The three host OpenCL regressions and the guest kernel-execution/buffer-roundtrip probe pass (8.4); image I/O is not exported by the shim. |
| OpenGL | `glxinfo -B`, `glxgears`, `glxgears_fbconfig`, `glxgears_pixmap` (`--x11 --gpu`) | PASS: renderer "Apple M4 Pro", "4.1 Metal - 91.7". glxgears 3135.9 FPS, glxgears_fbconfig 2493.4 FPS (`GLX_SGIX_fbconfig` unsupported, it uses the first matching fbconfig), glxgears_pixmap 5053.4 FPS. `glxinfo -B` prints `Warning: GL error 0x500 at line 516` (a `GL_INVALID_ENUM` from its own core-profile query) and still exits 0. |
| GLES2 | `es2_info`, `es2gears_x11`, `mpv --opengl-es=yes` (`--x11 --gpu`); `libGLESv2.so.2` resolves to the GL shim (`ldd`: `/run/eom/gl/libGLESv2.so.2`) | PASS after the shim fix below: `EGL_VERSION: 1.5 ElfOnMac`, GL 4.1 Metal. `es2gears_x11` presented 9,600 frames in 10 s through `xshm-fd` with `waits=0 errors=0` (presenter metrics; it is a continuous benchmark, killed by `timeout`). `mpv --opengl-es=yes --vo=gpu --gpu-api=opengl --gpu-context=x11egl` logs "Trying to create GLES 2.x + context", exits 0 and writes its window screenshot; the shim underneath reports desktop `GL_VERSION='4.1 Metal - 91.7'`. `gles_depth_regression` and `gles_resize_regression` are the focused CTest probes (8.10). |
| OpenAL | `/usr/bin/openal-info` (`--gpu`), `openal_smoke_regression`, `openal_bridge_regression` | PASS: the smoke test reaches `AL_PLAYING`, `AL_SEC_OFFSET` and listener gain and is now a CTest entry; `openal_bridge_regression` covers the ABI and extension allowlist against a mock. openal-info reports ALC 1.1 with Apple's extensions plus `ALC Invalid Device` and 0 Hz / `0xFEFEFEFE` source counts; those values come from Apple's OpenAL 1.1, forwarded verbatim by `alcGetIntegerv` in `openal_shim.c`, not from ElfOnMac. |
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
| Asynchronous PBO readback | Implemented, on by default | `src/lib/bind/graphics/opengl.c:459-466` (two-slot ring), `:499-539` (probe), `:639-666` (fence + map), `:710-745` (used by `hw_present`). Measured `[GL-PBO] enabled fence=glFenceSync` from es2gears_x11; `EOM_PBO=0` falls back to the blocking path (no `[GL-PBO]` line) and still presented 5,400 frames in 8 s (~675 FPS) through `xshm-fd` with 0 errors. |
| MIT-SHM / XCB fd presenter | Implemented and tested | `src/lib/bind/graphics/x11_present.c:420-461` (`xcb_shm_create_segment` / `xcb_shm_attach_fd`), `:535-557` (completion drain, sync-paced reuse), `:806-851` (present). `x11_present_regression` verifies 1080p over the fd transport and now also the forced SysV path (`EOM_SHMFD=0` -> `backend=xshm` at 320x240). The XCB completion state is recorded from the first real completion (`:104-110`, `:535-556`); it was previously assumed at setup while the metrics showed `completion=-1`. |
| Native GLX reliability | Opt-in; deterministic on the main display, environment-dependent elsewhere | `src/lib/bind/graphics/glx_backend.c` (overlay + bounded `IsViewable` wait, per-swap trace, `XSync` after swap). The WindowServer capture, not the GL back buffer, is the measurement: a magenta frame was on screen while `glReadPixels` on the viewable window drawable returned `0x000000`. glxgears displayed in 12/12 runs with the window on the main Retina display, 6/12 at the default X root (0,0) placement on the secondary 1x display (3/8 and 1/8 in two more series there). `glx_native_regression` asserts the overlay path through a capture (>=500 magenta pixels) and exits 77 without a display/capture; it places the test window on the main display (computed from the CoreGraphics display union, `EOM_GLX_TEST_X/Y` overrides) and passed 5/5 consecutive CTest runs with `magenta=0->49152 gained=49152`. The secondary-display loss remains a WindowServer/XQuartz behavior: the overlay is viewable and the swap completes without an X error, so the overlay sizing/placement code cannot correct it. |
| Vulkan virtual WSI | Implemented and tested where the bridge can honor it | `src/lib/bind/graphics/vulkan.c` staging ring per swapchain (one fence per slot), X11 present path reads the image back and hands it to the X11 presenter. A single X11 swapchain attaches the present waits to the copy (no extra empty submission) and the BGRA readback goes to the presenter as ARGB32 without an RGBA conversion; `EOM_PRESENT_METRICS=1` reports the split. Present batches consume every wait semaphore exactly once (deduplicated), fill per-swapchain `pResults`, aggregate with Vulkan precedence, validate bounded pNext hint chains, and filter/reject shared-presentable-image modes. `vulkan_present_regression` (host CTest, real shim + bridge + MoltenVK, 77 without ICD/Metal) passes 17 checks: shared present-mode filtering and rejection, acquire, present with a wait semaphore, one wait semaphore shared by two swapchains, two wait semaphores, `pResults`, pNext hint acceptance/rejection, image indices, zero-timeout acquire, OUT_OF_DATE on resize, old-swapchain retirement and teardown without `vkDeviceWaitIdle`. Still unsupported: shared-presentable images, present wait/id, and forwarding timing hints to the host (their extensions are not advertised). MoltenVK hands out spare drawables beyond the enumerated images, so a deterministic acquire timeout is not testable. Measured with `EOM_PRESENT_METRICS=1`: strict run `frames=11 ring=11/11 fold_waits=7 consume_waits=2 copy_wait_ms=0.50 present_ms=0.02 x11_ms=0.00 total_ms=0.56 pixel_mb=0.2`; resize run `frames=12 ring=12/12 fold_waits=8 consume_waits=2 copy_wait_ms=0.35 present_ms=0.01 x11_ms=0.00 total_ms=0.38`. The staged path waits only on its own submission fence; the remaining `vkQueueWaitIdle` is the no-ring allocation fallback, and the image-to-buffer readback is required by the X11 presenter. |

### 8.9 Vulkan VA-API hwdec on both ICDs, import-fd lifetime and WSI resize

Measured 2026-12-21 on the machine of section 1, mpv 0.42 / libplacebo 7.387,
with the KissXsis 960x720 H.264 opening.

#### Import contract

- The external-memory names of 8.7 are advertised only when the host has a
  transport for the import. Two transports are implemented: IOSurface through
  `VK_EXT_metal_objects` (MoltenVK), and the decoded plane aliased as host
  memory through `VK_EXT_external_memory_host` (KosmicKrisp).
- `vkGetMemoryFdPropertiesKHR` and `vkAllocateMemory` accept the `OPAQUE_FD`
  and `DMA_BUF` handle types only for `eom_drm_descriptor` fds produced by this
  process. Ordinary/foreign fds, bad magic, device-kind and foreign-pid
  descriptors are still rejected with `VK_ERROR_INVALID_EXTERNAL_HANDLE`.
- Only `DRM_FORMAT_MOD_LINEAR`, single-plane R8/R8G8 images and NV12
  descriptors are importable. Multi-planar NV12 guest images are virtual (two
  host plane images) and support bind, plane views, barriers, clears and
  image->buffer copies; a combined COLOR view and image-to-image/blit copies
  return `VK_ERROR_FORMAT_NOT_SUPPORTED`. Other modifiers, handle types and
  formats also return `VK_ERROR_FORMAT_NOT_SUPPORTED` from the format queries
  or image creation.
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

The full suite is 65/65 with `ctest --test-dir build --output-on-failure`.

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

Not covered: real EGL/GLX configs and multisampling (the shim exposes one
artificial config), and ES3+ entry points.
