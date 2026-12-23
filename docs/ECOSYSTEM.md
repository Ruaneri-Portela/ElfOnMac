# Runtime ecosystem: MacRuntimeCore, EOM and MOM

**English** · [Português (BR)](ECOSYSTEM.pt-BR.md) · [Documentation](README.md)

The goal is one binary-compatibility runtime with multiple operating-system
personalities:

```text
MacRuntimeCore (mrc)      shared: address space, threads, signals, thunks, engines
        |
        +-- ElfOnMac (EOM)   Linux personality  -> ELF i386 / x86-64 / ARM64
        +-- MachOnMac (MOM)  Darwin personality -> Mach-O i386 / x86-64 / universal
        |
        +-- engines: native ARM64, native AMD64, FEX, Hypervisor.framework
        +-- hardware: OpenGL/Metal/OpenCL/IOSurface/VideoToolbox/CoreAudio
```

## Where the projects live today

| Project | Location | Artifacts | State |
| --- | --- | --- | --- |
| ElfOnMac (EOM) | `src/lib/eom/`, `src/bin/eom/`, `include/eom/` | `libeom.dylib` + `eom` launcher | Mature Linux compatibility layer; unchanged behaviour is the first priority |
| MacRuntimeCore (MRC) | `src/lib/mrc/`, `include/mrc/`, `cmake/RuntimeCore.cmake` | `libmrc.dylib` | Incubated runtime with a public C API |
| MachOnMac (MOM) | `src/lib/mom/`, `src/bin/mom/`, `include/mom/`, `cmake/MachOnMac.cmake` | `libmom.dylib` + `mom` launcher | Incubated Mach-O loader and Darwin personality |

The three are a monorepo incubation, not the final repository split. Each
project builds its own shared library and the launchers stay separate from the
libraries. MRC does not depend on either personality; EOM and MOM consume MRC.

## Phase tracker

Status is evidence-based. `PARTIAL` means a real, tested slice exists; it does
not mean the phase is complete.

| Phase | Status | Evidence |
| --- | --- | --- |
| 0. EOM audit and baseline | PARTIAL | Full build and `ctest`: 138 passed, 1 environment-dependent test skipped on ARM64 (2026-12-23); module ownership is documented in `ARCHITECTURE.md`; startup benchmark script added |
| 1. MacRuntimeCore | PARTIAL | C API: status, log, platform, hardware, guest memory v0, engine/personality interfaces; EOM consumes MRC for deadline arithmetic; MRC regressions pass |
| 2. FEX-Darwin | PARTIAL | FEXCore-Darwin from the `momo5502/FEX` fork builds as `libFEXCore.dylib`; `libmomfex.dylib` adapts it to the `mom_fex_*` ABI and executes a freestanding x86-64 Mach-O |
| 3. Memory | PARTIAL | `mrc_guest_as`: 4 KiB guest pages over 16 KiB hosts with per-host-page protection tracking and explicit rejection of unsafe partial protect/unmap; JIT invalidation and fault-based software checks are next |
| 4. FEX in EOM | NOT STARTED | Depends on phase 2 |
| 5. MOM AMD64 | PARTIAL | Mach-O 32/64 parser, universal slices, loader with per-host-page protection, Darwin initial stack, native ARM64 execution, x86-64 freestanding execution through FEXCore-Darwin, plus the real import-free `/usr/bin/true` and `/bin/echo` with the libSystem shim; Darwin personality (guest fd table, BSD dispatch, virtual Mach ports/messages, named trap table, BRK/SIGTRAP syscall bridge, native/FEX engine ABI); real libSystem and commpage are not implemented |
| 6. MOM i386 | PARTIAL | 32-bit Mach-O parsing, `LC_UNIXTHREAD` i386 entry decode and freestanding i386 execution through the 4 GiB guest rebase window; full i386 dyld/libSystem ABI is still incomplete |
| 7. Dynamic linking | PARTIAL | Minimal dyld: one guest dylib loaded, indirect symbol pointers bound, chained fixups walked for DYLD_CHAINED_PTR_64/64_OFFSET; real libSystem, multiple dylibs and lazy binding are missing |
| 8. Frameworks | NOT STARTED | Personality ABIs exist; no Objective-C/CoreFoundation bridge |
| 9. Hardware | NOT STARTED | Shared backends still live only in EOM's graphics/audio code |
| 10. Legacy | NOT STARTED | No Carbon/QuickTime profiles |
| 11. Stabilization | PARTIAL | Host regression suite green; fuzzing, concurrency and comparative benchmarks remain |

## Module classification (phase 0)

| Kind | EOM modules | Destination |
| --- | --- | --- |
| Generic runtime | deadline math (`host_compat.c`), diagnostics, page-size/platform probes | MRC |
| Darwin host adapters | libproc/Mach diagnostics, CoreFoundation/AppKit/IOKit bridges, CHAOS | remain in EOM or MRC platform layer |
| Linux personality | syscall dispatch, guest VFS/rootfs, `/proc` `/sys`, Linux cred/process/exec | EOM |
| ISA engines | ARM64 trampolines, AMD64 JIT emitter | MRC engine implementations |
| Guest-facing shims | libc bridge, X11/GL/Vulkan/OpenAL/VA shims | EOM (MOM needs its own Darwin shims) |
| Mach-O / Darwin | Mach-O parser and image loader | MOM |

## Validation baseline

```sh
cmake -S . -B build && cmake --build build -j4
ctest --test-dir build --output-on-failure          # 138 passed, 1 skipped on ARM64
sh scripts/runtime_baseline.sh                       # runtime seeds + smoke + timings
```

Measured startup on this Apple Silicon host (best of 7, illustrative only):

| Command | Time |
| --- | --- |
| `mom version` | ~2.4 ms |
| `mom run <freestanding Mach-O>` | ~2.9 ms |
| `eom busybox.elf true` | ~34.5 ms |

## Priorities

1. Preserve EOM: every extraction must keep the full regression suite green.
2. Advance MRC guest-memory protection and JIT invalidation without changing
   the established EOM behavior.
3. Extend MOM dyld beyond one dylib and implement the missing libSystem and
   commpage pieces; keep i386 support explicitly experimental.
4. Stabilize the MRC engine/personality interfaces before moving EOM graphics
   and audio backends into shared infrastructure.
5. Expand native, fuzz, concurrency and comparative performance tests for
   every new backend.
