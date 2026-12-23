# X11 presentation: MIT-SHM fd transport, caching and measurements

[Português (BR)](X11_PRESENTATION.pt-BR.md) · [Display servers](DISPLAY_SERVERS.md)

This document describes the presentation path implemented in
`src/lib/eom/bind/graphics/x11_present.c` (interface in
`include/eom/x11_present.h`) and the limits that were actually measured. It does
not claim features that are not implemented.

## Scope

- The XQuartz server is used unmodified. ElfOnMac only uses the public Xlib,
  XCB and MIT-SHM APIs.
- OpenGL, Vulkan and the software renderer reach X11 through the shared
  presenter. Native GLX presentation is a separate OpenGL backend
  (`src/lib/eom/bind/graphics/glx_backend.c`).
- Both ARM64 and AMD64 builds compile the same C code; the shared-memory
  calls are the macOS ones, never guest-emulated IDs.

## Presenter

Each drawable owns a small cached entry:

- GC, visual, depth and size are created once and reused.
- Preferred transport: MIT-SHM 1.2 over file descriptors. The XCB library
  runs on its **own connection**: libX11 does not track XCB request sequence
  numbers, so mixing both on one connection corrupts Xlib's internal state.
  Each slot uses `xcb_shm_create_segment` (the server allocates and returns
  an fd) or `xcb_shm_attach_fd` (ElfOnMac supplies an fd) and `mmap`.
- Fallback: SysV MIT-SHM through `XShmCreateImage`/`XShmAttach` with a
  bounded ring of `XImage`s.
- Last fallback: one reusable `XImage` with `XPutImage`.

Slot lifecycle:

```text
FREE -> X11_IN_FLIGHT -> FREE
```

With the XCB transport the server sends `ShmCompletion` on that connection;
the presenter polls it (`xcb_poll_for_event`) and reuses a slot only after the
completion. With the Xlib transport the event is consumed by
`eom_x11_present_event` and filtered out of the guest stream in
`elf_x11_call` operation 4. When the ring is full the presenter synchronizes
with the server (`xcb_get_input_focus` reply / `XSync`), drains completions
and retries; it never overwrites an in-flight buffer. If the server never
sends completions, the Xlib path reuses the slots after `XSync` and records
`completion=0` in the capability record.

SysV segments are marked `IPC_RMID` right after a successful attach: the
memory lives while the presenter and the X server are attached and is
released by the kernel afterwards, including when the guest exits through
`_exit` or is killed. fd-backed segments are owned by the fd mapping and are
`munmap`ed + closed on teardown.

A frame is clipped to the current drawable size before conversion. A window
manager may not have applied a requested resize yet, so the transport buffer
can be smaller than the requested frame.

## Geometry cache

`eom_x11_window_bounds()` caches the drawable geometry to avoid one
`XGetGeometry` round trip per frame. The cache is invalidated by
`ConfigureNotify`/`DestroyNotify` when those events pass through the X11
bridge, and is revalidated after four uses regardless. Guests linked against
the real libX11 consume events in their own loop, so an unbounded cache would
keep presenting into the stale (smaller) extent after a resize; this was
observed as video confined to the window corner.

## Backend selection and diagnostics

| Variable | Meaning |
|---|---|
| `EOM_PRESENT=auto` | MIT-SHM when it attaches, otherwise `XPutImage` (default) |
| `EOM_PRESENT=shm` | Prefer MIT-SHM; still falls back safely |
| `EOM_PRESENT=xputimage` | Force the compatibility transport |
| `EOM_PRESENT_BUFFERS=N` | Ring size, 1-3 (default 2) |
| `EOM_SHMFD=0` | Disable the fd transport, keep SysV MIT-SHM |
| `EOM_PRESENT_METRICS=1` | Aggregate counters on stderr |
| `EOM_PRESENT_METRICS_EVERY=N` | Frames between metric lines (default 300) |
| `EOM_PRESENT_VERIFY=1` | Opt-in `XGetImage` pixel comparison after present |
| `EOM_PBO=0` | Disable the OpenGL PBO/fence present ring |
| `EOM_PBO_WAIT_MS=N` | Bound (ms) a swap waits for an older readback (default 5) |

One line per drawable reports the selected backend (`xshm-fd`, `xshm` or
`xputimage`), ring size, dimensions and depth (with `ELFONMAC_DEBUG` or
metrics enabled). Metric lines contain: frames, fd-SHM/SysV-SHM/PutImage
frames, ring-full waits, errors, average conversion time and average X11
enqueue time.

`EOM_PRESENT_VERIFY` is the only path that reads pixels back; production
presentation does not call `XGetImage` or `XSync` per frame.

## Shared memory limits (measured on this host)

macOS defaults:

```text
kern.sysv.shmmax = 4194304   (4 MiB per segment)
kern.sysv.shmall = 1024      (4 MiB total, in pages)
kern.sysv.shmmni = 32
```

Consequences:

- A 1920x1080 32-bpp image is about 8.3 MiB, larger than `shmmax`: MIT-SHM
  over SysV is impossible at 1080p with stock defaults.
- The fd transport is not subject to those limits. A probe at 4K
  (3840x2160, 33 MiB) attached and mapped successfully through both
  `ShmAttachFd` and `ShmCreateSegment` while `shmmax` stayed at 4 MiB.
- Raising the sysctls requires root and changes host configuration, so it
  is not a requirement of this implementation and is never done
  automatically.

MIT-SHM removes the pixel payload from the X11 protocol stream. It does not
remove GPU readback, the RGBA-to-visual conversion, or XQuartz's internal
copies.

## OpenGL readback

`hw_present()` in `src/lib/eom/bind/graphics/opengl.c` reads the CGL FBO through
a two-slot PBO ring when the context supports it:

- `glReadPixels` packs into a `GL_PIXEL_PACK_BUFFER` and a fence is inserted
  (`glFenceSync` in core profiles, `GL_APPLE_fence` in the legacy context).
- A slot is mapped only after its fence signals. If the GPU already finished,
  the frame is presented immediately; otherwise it is presented on the next
  swap while the GPU works on the new frame. `EOM_PBO_WAIT_MS` bounds the
  wait.
- The mapped bottom-up RGBA buffer goes straight to the presenter with
  `EOM_X11_FMT_RGBA_BOTTOMUP`, so there is no intermediate top-down copy.
- Without PBO/fence support the old path (one `glFinish` + client readback)
  remains as the compatibility fallback.

This removes `glFinish` from the normal presentation path when the ring is
available. It is a readback optimization, not zero-copy: the GPU still writes
into shared PBO memory and the CPU still converts into the X11 image.

## Measurements

Host presenter benchmark (`tests/x11_present_test.c`, this host: Apple M4
Pro, XQuartz). "ms/frame" is the time inside the presenter to convert and
enqueue/flush one frame, including ring backpressure; it is not FPS and not
scanout latency.

| Size | Backend | Ring | ms/frame |
|---|---|---:|---:|
| 1280x720 | xshm-fd | 2 | 3.03 |
| 1920x1080 | xshm-fd | 2 | 11.08 |
| 1920x1080 | xshm-fd | 3 | 11.07 |
| 2560x1440 | xshm-fd | 2 | 10.98 |
| 3840x2160 | xshm-fd | 2 | 10.47 |
| 1920x1080 | XPutImage | 2 | 8.50 |

Reading these numbers:

- `XPutImage` returns after copying the payload into the Xlib output buffer;
  it does not wait for the server to consume it. The MIT-SHM path measures
  actual server consumption because the ring waits for completions. The
  numbers are therefore not a like-for-like latency comparison.
- Ring 2 and ring 3 are indistinguishable at 1080p on this host: the
  XQuartz server consumption rate, not the ring depth, is the bottleneck.
  Extra buffering adds latency without throughput, so 2 stays the default.
- At 320x240 the earlier SysV measurement was 0.01 ms/frame with MIT-SHM
  versus 0.16-0.20 ms/frame with `XPutImage` (mpv, 120 frames).

## Validation performed

- `x11_present_regression` (CTest): pixel verification with `XGetImage` for
  RGBA and bottom-up RGBA, resize, two independent windows, teardown with
  pending work, and a 1920x1080 present through `xshm-fd` (above the SysV
  limit). Skips cleanly without a display.
- Guest GL probe on ARM64 with `EOM_GLX_NATIVE=0 EOM_GL_HARDWARE=1 EOM_PBO=1`:
  `[GL-PBO] enabled fence=glFenceSync`, the triangle/lighting test matched its
  center color and presented to X11, and the presenter reported
  `backend=xshm-fd ring=2 800x600 depth=24`.
- Guest Vulkan/X11 probe: existing clear/readback and multi-swapchain tests
  pass (MoltenVK, Apple M4 Pro). The guest `xcb_connect` sub-test fails in
  this environment for a separate XCB-socket reason unrelated to this
  transport.
- Full host suite: 47 tests pass.

## Remaining roadmap phases and blockers

- Vulkan staging ring: implemented as a bounded per-swapchain cache of two
  staging slots (command pool/buffer, host-visible buffer, mapped memory,
  fence) in `present_swapchain_xlib`, with `vkQueueWaitIdle` replaced by a
  wait on the slot fence. The host Vulkan regression suites pass. Guest X11
  present validation is blocked in this environment: the guest probe's
  `xcb_connect` fails before the Vulkan X11 present tests run, and that
  failure exists without this change.
- Optional Cocoa/CAMetalLayer Vulkan window: not implemented beyond the
  existing native-window infrastructure.
- VA-API/VideoToolbox interop and IOSurface sharing across OpenGL/Vulkan are
  covered by the separate GPU interop work and its tests, not by this
  document.
