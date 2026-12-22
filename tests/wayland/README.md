# Wayland probe fixtures

Small ARM64 Linux clients used to check the `--wayland` forwarding against a
running Cocoa-Way compositor:

- `wl_shm_probe.c` connects, enumerates globals, creates an
  `xdg_toplevel` and commits one `wl_shm` buffer.
- `gles2_probe.c` additionally creates a `wl_egl_window`, an EGL/GLES2
  context and swaps five frames (Mesa without `--gpu`, the Apple CGL/Metal
  shim with `--gpu`).
- `xdg-shell-protocol.c` and `xdg-shell-client-protocol.h` are generated
  from wayland-protocols:
  `wayland-scanner client-header xdg-shell.xml xdg-shell-client-protocol.h`
  and `wayland-scanner private-code xdg-shell.xml xdg-shell-protocol.c`.

Build (needs Zig and `assets/eom-alpine`) and run (needs Cocoa-Way):

```sh
sh build.sh
sh run.sh          # Mesa / lavapipe path
GPU=1 sh run.sh    # --gpu: Apple GL for GLES2, guest loader for Vulkan
```
