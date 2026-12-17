# Compatibility and roadmap

**English** · [Português (BR)](COMPATIBILITY.pt-BR.md) · [Documentation](README.md)

**No full Linux compatibility claim.** Status describes implementation scope; host-unit testing does not establish that an actual Linux application runs on Darwin. Latest historical native CI failed; recent changes have not been revalidated by native CI.

| Area | Current implementation | Outstanding validation or work |
| --- | --- | --- |
| ELF64 static | Both ISAs; validated metadata and bounded mapping | Native smoke on current HEAD; non-PIE relocation heuristics |
| Dynamic ARM64 | Linux interpreter path, eager binding and rootfs | glibc/musl breadth, GCC/Clang, apt and TLS reliability |
| Dynamic Intel | Minimal x86-64 shims and libc fallback | General PT_INTERP, dependency graph and symbol versions |
| RELR / GNU hash | Checked RELR in minimal linkers; sectionless GNU hash in shim loader | Native integration and wider real binaries |
| IFUNC / dynamic TLS | Rejected by minimal linker | ABI-correct resolver execution, TLS relocations and module lifecycle |
| Intel JIT / FS | Invocation-local spill frames and supported absolute 64-bit FS loads; isolated emitter tested on Linux | Complete FS instructions, AVX upper halves, nested signals and Darwin joins |
| ARM64 JIT / TP | Per-thread stack slices and TP switching | Eliminate heuristic TLS/pointer repairs; stress safe native guests |
| Threads | ARM64 pthreads; Intel requires EOM_EXPERIMENTAL_INTEL_THREADS | Native clone/join, main-thread exit, robust lists and clone3 |
| Futex | Local WAIT/WAKE, bitsets, requeue; MAP_SHARED basic adapter | Native XNU verification, selective masks, exact counts, shared requeue, signal interruption |
| Process execution | Bounded exec/shebang, argv/envp, root/binds and credential record | Native process pipeline, exec errors and broader job control |
| Credentials | Real/effective/saved/fs IDs; up to 256 supplementary groups | Permission semantics and set-ID transitions not equivalent to Linux |
| Signals | Standard number mapping and wait status | Real-time signals, full siginfo/ucontext/sigreturn and nesting |
| VFS | Synthetic /proc, /sys, selected /dev and root/binds | Full Linux filesystems and consistent /proc device/process views |
| Memory | Registered mappings, allocation ceilings and checked destructive hooks | 4 KiB vs 16 KiB layout, mremap growth/move and hard isolation |
| Networking | Selected sockets and synthetic NETLINK_ROUTE | Broad socket ABI, device and network behaviour |
| Graphics | Minimal x86 X11/GL shims, XQuartz, host OpenGL and software rasterizer | Modern GL completeness, ARM64 guest shims, Wayland |
| Resource supervision | Per-process budgets and sampled group supervisor | Native group cleanup, hard aggregate enforcement; no sandbox |

## Known issues (2026-12-17, ARM64)

- **fish**: external foreground commands, pipelines, redirections, loops and
  `$status` work after the JIT-slice frame fix (`e46f4b6`), and the interactive
  shell works with a custom prompt. Command substitution (`set x (uname)`)
  still hangs, so the default prompt never appears. The stuck futex word
  holds `INT_MIN` at `TP-0x4b8`; the guest TP was verified to be
  `builtin_tls+0x130` inside ld-musl's BSS, so this word is a musl BSS static near the TLS
  module descriptor, not a TLS semaphore counter. The writer is still not
  identified (lldb cannot install breakpoints in loader-mapped memory;
  hardware watchpoints work but only caught init-time writers). Guest TP accesses are
  virtualized (`TPIDR_EL0` stays on the host TP) and the old TP-switching
  heuristics no longer run.
- Signal delivery through the bridge still relies on heuristic TP/pointer
  recovery. A bridged handler that runs guest code can corrupt the Darwin
  signal frame on the interrupted stack; `__sigreturn` then fails.
- `getdents64` used to drop entries when the guest buffer filled mid-entry;
  fixed (it silently hid files from directory listings).

## Historical evidence (not a current release guarantee)

- ARM64 BusyBox 1.36.1: prior applet sweeps reported roughly 300/305 help invocations; echo and uname passed in native CI, but the shell pipeline timed out in a later run.
- Intel BusyBox: earlier 401/401 `--help` sweep was reported; this is not functional validation of every applet. Older X11 window/widget and glxgears demos were observed under XQuartz.
- Earlier AArch64 Python experiments reported about 19/20 simple executions and much less reliable threaded executions. GCC cc1, Zig compilation and apt were not completed reliably. Do not use the old ARM64 hello.elf fixture as a passing smoke test.
- Portable module tests from recent development covered credentials, argv/envp stack, file locks, shared futex on Linux, x86 machine-code emission, supervisor and relocation parsing. These are not equivalent to native macOS execution.

Raw historical sweep outputs remain in `assets/`. Record new observations with commit SHA, host/guest architecture, macOS version, guest binary/version, command, exit status and timeout.

## Priorities and completion criteria

1. **P0 — correctness:** compile both native targets; fix startup/signal/TLS and relocation regressions; pass malformed ELF, libc stub, bind and BusyBox shell/pipeline tests.
2. **P1 — dynamic userland:** validate real musl and glibc fixtures, implement missing relocations, IFUNC/TLS and dependency semantics; reproducibly complete GCC cc1 and representative package manager workloads.
3. **P1 — concurrency:** complete Intel TLS and register preservation, native thread joins, shared futex semantics and process/signal lifecycle.
4. **P2 — integration:** improve device/VFS/network coverage, X11/GL and Wayland; validate resource supervision without claiming containment.

Keep the matrix current with evidence. A feature is not complete merely because a hook exists or a portable test passes. Do not silently re-enable a disabled workflow.
