# Runtime ecosystem: MacRuntimeCore, EOM and MOM

**English** · [Português (BR)](ECOSYSTEM.pt-BR.md) · [Documentation](README.md)

The goal is one binary-compatibility runtime with multiple operating-system
personalities:

```text
MacRuntimeCore (mrc)      shared: address space, threads, signals, thunks, engines
        |
        +-- ElfOnMac (EOM)   Linux personality  -> ELF64 ARM64 / x86-64
        +-- MachOnMac (MOM)  Darwin personality -> Mach-O ARM64 / x86-64 / i386
        |
        +-- engines: native ARM64, native AMD64, FEX, Hypervisor.framework
        +-- hardware: OpenGL/Metal/OpenCL/IOSurface/VideoToolbox/CoreAudio
```

## Target execution matrix

| Runtime/build | Guest application | Intended engine | Current status |
| --- | --- | --- | --- |
| EOM on ARM64 macOS | Linux AArch64 ELF64 | Native ARM64 | Existing native path; broad application compatibility is still partial |
| EOM x86-64 build on Apple Silicon | Linux x86-64 ELF64 | macOS Rosetta for the EOM process, native x86-64 guest | Existing route; it is not cross-ISA execution inside the ARM64 EOM process |
| EOM ARM64 build | Linux x86-64 ELF64 | FEX | Partial; dynamically linked Alpine BusyBox echo/uname and rootfs file-read smoke pass; directory listing and broad application compatibility remain unsupported |
| EOM ARM64 build | Linux i386 ELF32 | FEX | Not supported; EOM has no ELF32 loader or 32-bit Linux syscall ABI |
| EOM on Intel macOS | Linux x86-64 ELF64 | Native AMD64 | Existing native build path |
| MOM ARM64 build | macOS ARM64 Mach-O | Native ARM64 | Partial |
| MOM ARM64 build | macOS x86-64/i386 Mach-O | FEXCore-Darwin | Freestanding fixtures and selected x86-64 shim cases pass; this is not yet general app compatibility |
| MOM x86-64 build on Apple Silicon | macOS x86-64 Mach-O | Rosetta translates the MOM process; x86-64 guest runs natively | Freestanding guest fixture; i386 and full app compatibility are not supported |

Rosetta for Linux runs Linux x86-64 binaries inside an ARM Linux VM; it is
not the in-process, no-VM path for EOM. The ARM64 EOM goal therefore needs a
Linux-aware FEX engine, while the separate x86-64 EOM build remains the
Rosetta-based alternative. MOM uses FEXCore-Darwin for Intel Mach-O guests on
ARM64; an x86-64 MOM build can also run x86-64 guests natively under Rosetta,
but that route does not provide i386 execution.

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
| 0. EOM audit and baseline | PARTIAL | Full build and `ctest`: 151 passed, 1 environment-dependent GLX test skipped on ARM64; module ownership is documented in `ARCHITECTURE.md`; startup benchmark script added |
| 1. MacRuntimeCore | PARTIAL | C API: status, log, platform, hardware, guest memory v0, engine/personality interfaces; EOM consumes MRC for deadline arithmetic; MRC regressions pass |
| 2. FEX-Darwin | PARTIAL | FEXCore-Darwin from the `momo5502/FEX` fork builds as `libFEXCore.dylib`; `libmomfex.dylib` adapts it to the `mom_fex_*` ABI and executes a freestanding x86-64 Mach-O |
| 3. Memory | PARTIAL | `mrc_guest_as`: 4 KiB guest pages over 16 KiB hosts with per-host-page protection tracking and explicit rejection of unsafe partial protect/unmap; JIT invalidation and fault-based software checks are next |
| 4. FEX in EOM | PARTIAL | EOM has a selectable FEXCore-Darwin adapter and Linux x86-64 syscall bridge; dynamically linked Alpine BusyBox echo/uname and rootfs file-read smoke pass, but directory enumeration is unsupported. Steam, ELF32/i386 and broad application compatibility remain unvalidated |
| 5. MOM AMD64 | PARTIAL | ARM64-hosted FEX execution for x86-64 freestanding Mach-O, explicit `mom run --cpu x86_64` slice selection, and selected real command-line binaries with a minimal libSystem shim; general dyld/libSystem and frameworks remain incomplete |
| 6. MOM i386 | PARTIAL | 32-bit Mach-O parsing, `LC_UNIXTHREAD` i386 entry decode and freestanding i386 execution through the 4 GiB guest rebase window; full i386 dyld/libSystem ABI is still incomplete |
| 7. Dynamic linking | PARTIAL | Minimal dyld links explicitly supplied shim dylibs, binds indirect symbol pointers and walks DYLD_CHAINED_PTR_64/64_OFFSET fixups; general dependency discovery, real libSystem and lazy binding are missing |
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
