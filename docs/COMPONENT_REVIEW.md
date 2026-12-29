# Runtime component review and consolidation priorities

**English** · [Português (BR)](COMPONENT_REVIEW.pt-BR.md) · [Engines](ENGINES.md)

Baseline: `5efbabad13cb6456eb4dd5ce0549832fa5d6e105`.

This is a subsystem-level inventory using source layout, representative implementations, regression definitions and historical compatibility reports. It is not an exhaustive line-by-line audit or new end-to-end application validation. Maturity below is relative to this repository, not a claim of complete ABI coverage.

| Subsystem | Relative maturity / evidence | Recommended consolidation or next acceptance criterion |
| --- | --- | --- |
| MRC platform, status, logging, hardware | Established shared interfaces; portable tests | Keep one implementation and preserve stable status ABI |
| MRC memory | Existing checked mappings and host-page protection | Reuse ownership metadata; this change supports host-aligned trim/split/unmap, not 4 KiB software protection on 16 KiB hosts |
| Process startup / ELF loader | Mature ELF64 path and regression fixtures; new static paths were duplicated | This change extracts a width/endian-correct stack builder into MRC and adopts it in translated static EOM and MOM Unicorn |
| EOM native ARM64/x64 and x18/JIT | Existing native acceptance evidence; substantial architecture-specific machinery | Preserve architecture-specific fast paths; stress thread/TLS/signal and instruction relocation tests before broad refactoring |
| FEX | Existing ARM64-host Intel translation; x64 EOM and MOM historical evidence | Preserve FEX x64; validate i386 Linux adapter and translated syscall/VM contracts; no Intel-host FEX |
| Unicorn | i386 MOM has historical Rosetta evidence; PPC32/PPC64 static routes are new | Share stack layout and ABI validation; validate on both host architectures, then expand dynamic linking and OS services |
| HVF | Experimental ARM64 Linux runner, historical static/dynamic smoke | Keep vCPU path isolated; verify fork/thread/network/VM parity |
| EOM syscall, VFS, root/binds, credentials | Broad partial implementation and historical fixtures | Extract address-safe ABI operations for translated guests rather than forwarding foreign structures to host; integrate rootfs and FD policy next |
| EOM memory, threads, futex, signals | Extensive regressions but incomplete integration | Preserve guest page accounting; validate mixed-page and cross-process wait semantics |
| EOM networking | Loopback and abstract UNIX historical evidence; partial netlink | Reuse socket translation and policy once translated guest structures are supported |
| EOM graphics / presentation / audio / devices | Partial OpenGL/EGL, X11/Wayland, Vulkan, OpenCL, VAAPI, OpenAL, USB/HID/serial | Keep host-native adapters; add guest-width/endianness-aware thunk boundary, verify physical hardware and frame/audio results |
| EOM dynamic loader / libc bridges | Partial relocations, GNU hash, RELR, TLS and IFUNC | Reuse checked relocation/parser patterns; implement ELF32 and PPC relocations before broad application claims |
| MOM Mach-O and dyld | Existing slice selection, loader, x86 import/binding and app handling | Extend checked endian-aware Mach-O parsing and PPC relocations, dyld and library startup |
| MOM BSD/Mach personality | Shared descriptor and virtual port mechanisms; partial Mach IPC | Reuse safe byte-buffer/scalar dispatch, add guest struct codecs and validate Mach semantics for PPC |
| MOM framework bridges | Historical i386 Portal/Halo/HL2 evidence; partial Cocoa, Carbon, SDL/OpenGL and audio | Retain working thunks; generalize ABI marshalling for PPC only after linker and callback tests |
| CI and documentation | Regression definitions and historical evidence, but new native results unavailable | Gate progress with portable regressions, both macOS host architectures, conditional FEX fixtures and documented acceptance evidence |

## Improvements in this change

- MRC shared stack builder validates layout and serializes 32/64-bit little-/big-endian startup vectors; caller supplies checked writes.
- EOM static Unicorn and FEX i386 share this initialization. Basic Linux auxv includes page size, entry, IDs, random bytes and program headers when mapped.
- EOM static syscall path now marshals readv/writev iovecs, virtual uname, selected clocks/time and IDs. These are not a general filesystem or dynamic libc implementation.
- MOM Unicorn i386/PPC32/PPC64 use the shared stack builder. FEX/Unicorn no longer advertise code invalidation while it is a stub.
- MRC mapping metadata now supports host-page partial unmaps, including trimming and splitting; sub-host-page cuts remain rejected.
- Regression coverage: portable stack width/endian, host memory split/protection, translated writev fixtures, FEX i386 adapter test environment.

## Validation and order of work

Standalone copies of the new stack-builder test and the unmap algorithm were executed locally on Linux with ASan/UBSan. Four stack width/endian combinations and ten contiguous unmap cases passed. These results do not validate a full repository build or macOS-specific engines. Run the new CTest definitions and native host matrix before claiming support.

1. Verify the shared ABI and both macOS hosts.
2. Integrate translated EOM guest memory, FD/VFS and safe ABI codecs with existing personality components.
3. Implement dynamic linker/relocation/TLS for ELF32/PPC and Mach-O PPC.
4. Connect existing network, threading and graphical/framework bridges using validated guest ABI thunks.
5. Run real applications and performance tests, then update the evidence tables.

Preserve native fast paths and documented historical application behavior. Do not claim a sandbox, full CPU/OS parity, or measured performance without evidence.

## Follow-up executor hardening

- Static EOM Unicorn: shared range map, anonymous VM, brk, guest-page protection, checked removal/remap, descriptor ownership and extra scalar syscalls. FEX static path shares descriptor handling but not dynamic VM.
- MOM: raw i386 BSD stack decoding in Unicorn and FEX (private/classed bridge conventions preserved); guest PPC page permissions separate from host-page unions.
- Portable isolated tests for range map and i386 stack decoding passed under ASan/UBSan on Linux. VM and Mach-O fixtures were generated; i386 native Linux execution in the development container was blocked with `Exec format error`. New macOS/FEX/Unicorn CTest integration results are still pending. No performance or full ABI claims.

## Translated dynamic bootstrap follow-up

Added shared ELF parsing/PIE placement, rootfs PT_INTERP selection and auxv, read-only path resolution and guest-stat serialization, private file mapping, i386 GDT TLS, and PPC Mach identity traps. FEX i386 retains static-only execution; full dynamic libc, VM mutation/invalidation, threads and Mach IPC remain pending. Three exact portable C tests passed under ASan/UBSan in Linux (ELF parser, stat wire formats, TLS descriptor encoding). The synthetic fixtures for all three guest ISAs were generated and their ELF headers/program headers and extracted instruction bytes checked against Clang objects; execution on macOS remains unverified. The container has no Unicorn SDK or macOS toolchain.
