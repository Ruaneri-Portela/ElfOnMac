# ELF loading (static & dynamic)

[Português (BR)](README.pt-BR.md)

This folder holds the code for **opening ELF binaries**, whether statically
or dynamically linked. The main loader itself lives in `../loader.c`; this
folder contains the dynamic-loading pieces.

## `dynamic_loader.c` / `dynload.h`

A minimal dynamic loader used to load ElfOnMac's own **shim modules** into
a guest:

- reads `PT_DYNAMIC` and `DT_NEEDED` from the guest;
- loads each `.so` from the directory pointed to by `ELFONMAC_LIB_PATH`
  (default: `modules/gpu` beside the launcher);
- maps `PT_LOAD` of `ET_DYN`, applies `R_X86_64_RELATIVE`, `GLOB_DAT`,
  `JUMP_SLOT` and `R_X86_64_64` relocations;
- `elf_dyn_resolve()` is the **linkage connector**: when the guest asks
  for a symbol (e.g. `glClear` or `XOpenDisplay`), it is resolved to the
  implementation in the corresponding module;
- calls `arch_patch_module()` to turn the modules' `syscall` sites into
  JIT trampolines (the shims themselves use Linux syscalls).

### Modules (`../../bind/`)

| File | Library | Role |
|---|---|---|
| `src/lib/eom/bind/x11_shim.c` | `libX11.so.6` | minimal Xlib over the raw X11 protocol |
| `src/lib/eom/bind/gl_shim.c` | `libGL.so.1` | GL/GLX → host OpenGL module (`src/lib/eom/bind/graphics/opengl.c`) |

The host OpenGL lives in `../../bind/graphics/opengl.c` and uses the macOS
OpenGL.framework (CGL context) presented via `XPutImage` on XQuartz; see
also the software rasterizer in `../../bind/graphics/software_renderer.c`.

## Flow

```
src/lib/eom/core/loader.c  → reads the ELF, maps PT_LOAD, applies the bias
        → src/lib/eom/core/elf/dynamic_loader.c loads libGL.so.1 and libX11.so.6 (DT_NEEDED)
        → connector resolves GL/X symbols to the shims
        → syscall 0x1000 forwards GL to the host OpenGL module
        → arch_enter() jumps to the guest entry point
```

Build the modules with: `cmake --build build --target modules`
(output: `build/modules/{gpu,va,libc}`).

## Static guests

Statically linked guests (the common case today — e.g. the musl BusyBox
binaries) skip `dynamic_loader.c` entirely: `src/lib/eom/core/loader.c` maps their `PT_LOAD`
segments, applies relocations, patches the syscall sites via
`arch_patch_segment()`, and enters the guest. See
[`docs/PROCESS_STARTUP.md`](../../../../../docs/PROCESS_STARTUP.md) for the full checklist.

The shim loader now validates ELF headers, segment ranges, symbol strings and
relocation tables, resolves both regular and PLT RELA entries, rejects unsupported
relocations, and restores segment page permissions after patching. It supports
x86-64 shims only; an ARM64 guest's own dynamic interpreter handles its dependencies.
Sectionless GNU-hash-only shims are not supported by this minimal loader.

The built-in libc fallback lives in `libc_stub.c`, `libc_stub_link.c` and
`libc_stub_start.S`. It is separate from the X11/GL shim loader and is
selected for missing Linux runtime files; see the main README for limitations.
