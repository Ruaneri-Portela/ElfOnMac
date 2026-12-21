# X11 presentation: MIT-SHM, caching and measurements

[Português (BR)](X11_PRESENTATION.pt-BR.md)

This document describes the presentation path implemented in
`src/lib/bind/graphics/x11_present.c` (interface in
`include/x11_present.h`) and the limits that were actually measured. It does
not claim features that are not implemented.

## Scope

- The XQuartz server is used unmodified. ElfOnMac only uses the public Xlib
  and MIT-SHM APIs.
- OpenGL, Vulkan and the software renderer all reach X11 through
  `eom_x11_present_rgba()` in `src/lib/bind/graphics/opengl.c`, which now
  delegates to the shared presenter.
- Both ARM64 and AMD64 builds compile the same C code; the SysV shared
  memory calls are the macOS ones, never guest-emulated IDs.

## Presenter

Each drawable owns a small cached entry:

- GC, visual, depth and size are created once and reused.
- A bounded ring of 2 (default) or 3 MIT-SHM slots. Each slot is an
  `XShmCreateImage` image over a macOS SysV segment.
- A single reusable `XImage` when MIT-SHM is unavailable.

Slot lifecycle:

```text
FREE -> X11_IN_FLIGHT -> FREE
```

`XShmPutImage(..., True)` asks the server to send a `ShmCompletion` event.
The event is consumed by the presenter (`eom_x11_present_event`) and filtered
out of the guest event stream in `elf_x11_call` operation 4, so the guest
never sees transport-internal events. When the ring is full, the presenter
performs one `XSync`, drains completions and retries; it never overwrites an
in-flight buffer.

Segments are marked `IPC_RMID` immediately after a successful
`XShmAttach`. The memory stays valid while both the presenter and the X
server are attached and is released by the kernel afterwards, including when
the guest exits through `_exit` or is killed. This avoids a slow leak of the
system-wide shared memory pool.

Failure handling: extension missing, `XShmCreateImage`, `shmget`, `shmat`
or `XShmAttach` failure falls back to the reusable `XPutImage` image. If only
part of the ring can be attached, the attached slots are kept ("ring
reduced") instead of discarding all of them.

## Geometry cache

`eom_x11_window_bounds()` caches the drawable geometry to avoid one
`XGetGeometry` round trip per frame. The cache is invalidated by
`ConfigureNotify`/`DestroyNotify` when those events pass through the X11
bridge, and is revalidated after four uses regardless. Guests linked against
the real libX11 consume events in their own event loop, so an unbounded
cache would keep presenting into a stale (smaller) extent after a resize;
this was observed as video confined to the window corner.

## Backend selection and diagnostics

| Variable | Meaning |
|---|---|
| `EOM_PRESENT=auto` | MIT-SHM when it attaches, otherwise `XPutImage` (default) |
| `EOM_PRESENT=shm` | Prefer MIT-SHM; still falls back safely |
| `EOM_PRESENT=xputimage` | Force the compatibility transport |
| `EOM_PRESENT_BUFFERS=N` | Ring size, 1-3 (default 2) |
| `EOM_PRESENT_METRICS=1` | Aggregate counters on stderr |
| `EOM_PRESENT_METRICS_EVERY=N` | Frames between metric lines (default 300) |
| `EOM_PRESENT_VERIFY=1` | Opt-in `XGetImage` pixel comparison after present |

One line per drawable reports the selected backend, ring size, dimensions and
depth (when `ELFONMAC_DEBUG` or metrics are enabled). Metric lines contain:
frames, SHM/PutImage frames, ring-full waits, errors, average conversion time
and average X11 enqueue time.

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

- A 1920x1080 32-bpp image is about 8.3 MiB, larger than `shmmax`: SysV
  MIT-SHM cannot be used at 1080p with stock defaults. The presenter falls
  back to `XPutImage`.
- At 800x600 (about 1.9 MiB per slot) a two-slot ring fits in `shmall`
  only when no other segment is in use; a second drawable falls back.
- Raising the sysctls requires root and changes host configuration, so it is
  not a requirement of this implementation.
- XCB MIT-SHM descriptor passing (`ShmAttachFd`/`ShmCreateSegment`) could
  bypass the SysV limit, but only if the XQuartz server supports it. That is
  not implemented or verified here.

MIT-SHM removes the pixel payload from the X11 protocol stream. It does not
remove GPU readback, the RGBA-to-visual conversion, or XQuartz's internal
copies.

## Measurements

Workload: mpv decoding the same 1080p H.264 clip, `--no-audio`,
`--vo=gpu --gpu-context=x11vk`, fixed `--geometry`, 120 presented frames.
"enqueue" is the time inside `XShmPutImage`/`XPutImage` plus flush, averaged
per frame by the presenter itself.

| Size | Backend | Frames | enqueue ms/frame | ring waits |
|---|---|---:|---:|---:|
| 320x240 | MIT-SHM (ring 2) | 120 | 0.01 | 0 |
| 320x240 | XPutImage | 120 | 0.16-0.20 | 0 |
| 800x600 | XPutImage (SysV `shmall`) | 120 | ~5 | 0 |
| 1512x851 / 1080p | XPutImage (exceeds `shmmax`) | 120 | ~5 | 0 |

At 320x240 the shared-memory transport reduced the measured X11 enqueue cost
by roughly one order of magnitude (0.01 ms versus 0.16-0.20 ms per frame).
Whole-run CPU times were dominated by video decoding and, at this small
window, showed no significant difference; end-to-end FPS is limited by the
video timing in this workload. The 800x600 and 1080p rows are not an SHM
improvement: the segment does not fit in the default host limits.

## Validation performed

- Guest Python: `setsockopt` keepalive options (separate fix).
- Guest mpv at 320x240, 800x600 and 1512x851 windows; pixel window capture
  (`xwd`) parsed to confirm that the video covers the full drawable
  (bounding box 1512x851 after the geometry-cache fix).
- `ctest` host suite.
- BusyBox ARM64 smoke tests (`echo`, `uname`).

## Remaining roadmap phases and blockers

- Async PBO readback (OpenGL): not implemented. The host CGL present path
  still does `glFinish` before the pack readback; a PBO/fence ring is the
  next feasible step.
- Native GLX/AppleGL presentation: not implemented. The bridge calls
  `OpenGL.framework` entry points directly throughout `opengl.c`; using a
  XQuartz GLX context requires routing every call through the GLX dispatch
  table, not just creating a context. This is a larger refactor and was not
  attempted here.
- Vulkan staging ring: not implemented. The existing Vulkan Xlib bridge
  already copies images to host-visible buffers; asynchronous per-slot
  fences must be added without breaking the guest acquire/present semaphore
  rules.
- Optional Cocoa Vulkan window: out of scope for this change.
