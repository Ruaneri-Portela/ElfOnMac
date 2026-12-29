# Runtime architecture

**English** · [Português (BR)](ARCHITECTURE.pt-BR.md) · [Documentation](README.md)

EOM and MOM are user-space compatibility runtimes with native execution, FEX translation and Unicorn emulation depending on the guest ISA. The diagram below covers the existing native EOM path, not the experimental static, FEX or HVF paths. See [Engines](ENGINES.md) for the complete engine pipelines and implemented scope. No engine is a sandbox.

```mermaid
flowchart TD
    A[Launcher / main.c] --> B[ELF validation and segment mapping]
    B --> C[Native interpreter or minimal linker / libc bridge]
    C --> D[Guest stack and TLS]
    D --> E[Native ELF execution]
    E --> F{JIT syscall boundary}
    F --> G[ARM64 trampoline and virtual TP]
    F --> H[Intel generated frame and FS helpers]
    G --> I[Shared Linux ABI hooks]
    H --> I
    I --> J[Guest VFS and bind resolver]
    I --> K[Processes / futex / credentials / VM]
    I --> L[Network and graphics adapters]
    J --> M[Darwin libc and XNU]
    K --> M
    L --> M
    M --> E
```

## Components and ownership

| Layer | Source | Role |
| --- | --- | --- |
| Entry and ELF mapping | `src/lib/eom/core/loader.c`, `src/lib/eom/core/loader/` | ELF metadata checks, load bias, interpreter selection, stack setup, crash diagnostics; image mapping, relocations, permissions, environment and bootstrap are per-concern units |
| ABI boundary | `src/lib/eom/syscall/linux_dispatch.c`, `src/lib/eom/syscall/host_dispatch.c` | Linux numbers, errors, structs and flags translated to host APIs |
| Guest execution | `src/lib/eom/proc/exec.c`, `src/lib/eom/core/stack.c` | Bounded shebang and argv/envp preparation; Intel ELF64 initial stack |
| Process and credentials | `src/lib/eom/proc/process.c`, `src/lib/eom/proc/credentials.c`, `src/lib/eom/proc/credentials_wire.c`, `src/lib/eom/sys/resource_limits.c` | Signal/status translation, virtual IDs, exec record and session limits |
| Memory | `src/lib/eom/sys/virtual_memory.c`, `src/lib/eom/sys/mach_demand.c` | Ownership registry, mapping budget, guest mapping protections, demand paging and shared flags |
| JIT Intel | `src/lib/eom/engine/native/amd64/syscall_hook.c`, `src/lib/eom/engine/native/amd64/emitter.c` | Capstone, direct syscall branches (tail/prefix/backward-window relocation), local frames and supported FS loads; INT3 only for TLS fixups |
| JIT ARM64 | `src/lib/eom/engine/native/arm64/syscall_hook.c`, `src/lib/eom/engine/native/arm64/trampoline.s` | Per-site branch slots, saved registers and shadow guest TP |
| Thread synchronization | `src/lib/eom/proc/threading.c`, `src/lib/eom/proc/shared_futex.c` | Local wait queues and restricted shared futex adapter |
| Filesystem | `src/lib/eom/fs/path_resolver.c`, `src/lib/eom/fs/virtual_fs.c` | Root/bind path translation and synthetic Linux filesystem |
| Dynamic linking | `src/lib/eom/core/elf/` and `src/lib/eom/bind/libc/` | Trusted x86-64 shims, symbol resolution, RELR/GNU hash and limited libc fallback |
| Graphics/network | `src/lib/eom/bind/graphics/`, `src/lib/eom/net/`, `src/lib/eom/bind/` | X11/GL adapters, software renderer and netlink synthesis |
| Supervision | `scripts/supervise.py` | Optional sampled limits and process-group cleanup |

Shared interfaces live in `include/`; implementation files are grouped by subsystem under `src/`.

## Architecture-specific boundaries

**ARM64:** `svc #0` branches into a per-site JIT slot. The assembly trampoline stages a register frame, uses a guarded per-host-thread JIT stack slice. TPIDR_EL0 remains the host TP; patched guest MRS/MSR access a per-thread shadow. Exhausted cursors terminate instead of reusing live frames. Auto x18 mode prefers rewriting; explicit native modes require both syscall and scheduling preservation. Clone resumes at svc+4 with x0=0. Recovery from invalid guest TP or biased absolute pointers is heuristic and can fail.

**Intel:** every syscall site gets a five-byte direct branch into a generated trampoline. It is placed at the syscall when the displaced tail can be relocated, on a preceding `mov eax,imm32`, or on a stolen instruction window before the site (RIP-relative operands and conditional jumps are retargeted). If no safe window or reachable target exists, loading fails explicitly; there is no signal-based trap fallback for syscalls (TLS fixups may still use one). The emitter keeps spill frames below the guest red zone, uses a thread-local hook stack and preserves GPRs, RFLAGS and x87/MMX/SSE (FXSAVE64), plus AVX YMM state with XSAVE64 when enabled by CPUID/XCR0. Exhausted hook scopes and patch tables terminate rather than reusing live frames or continuing with unmediated instructions. Supported absolute 64-bit FS loads use a thread-local guest FS base. FS/GS instruction coverage and extended-state handling across signals remain incomplete. Guest threads use the shared pthread path; `EOM_NO_THREADS=1` forces thread creation to fail with `EAGAIN`.

Both paths share the Linux ABI adapters rather than blindly forwarding Linux numeric constants to Darwin. Unsupported operations should fail with a translated error, not fake success.

## Process and memory lifecycle

Guest fork uses a session launch budget; thread IDs are assigned before child entry. Fork resets the local futex queue and TID registry. Exec re-enters the loader with the root, binds and requested arguments/environment; virtual credentials have an internal versioned transport. Guest identities never change actual Darwin permissions.

The VM registry tracks guest mappings and restricts destructive hooks. Local futexes use an in-process pthread queue; registered MAP_SHARED futexes use a broker implementing wait/wake, bitsets, requeue and WAKE_OP; native Linux-conformance validation remains outstanding. Ordinary mmap hints are non-destructive; fault-context registry queries fail on contention or reentry. The supervisor is optional and independent of the loader; it samples a process group, not a hard sandbox.

### Native runtime integrity

- On compatible Intel hosts the hook-stack lookup is assembly-only, before SIMD/FP spills and host C calls; `EOM_X86_LEGACY_STACK=1` retains the older getter for diagnostics. The guest GPR frame still needs valid guest stack space below the red zone.
- Native worker mappings are reclaimed after a host pthread join. Nested signal scopes preserve their prior JIT cursor even when a write fault is recovered early.
- The Linux errno translation is shared by both syscall dispatch paths. Crash-log files are opened before signal installation; recursive diagnostic faults terminate instead of re-entering stdio. The diagnostic body is not fully async-signal-safe.
- `MADV_DONTNEED` never remaps a partial host page: writable ordinary subranges are zeroed in place; unsupported read-only or JIT subranges return ENOTSUP. This preserves neighbouring bytes but does not decommit partial host pages. `mincore` emits one residency byte per advertised guest page; residency cannot be measured independently below host page granularity. Partial-host-page `munmap` returns ENOTSUP instead of unmapping adjacent bytes. Exact byte-range access checks no longer require host-page alignment. Full Linux subpage mmap/munmap and hardware permission parity remain incomplete.

The native local futex backend registers all entries of `futex_waitv` atomically in one queue, selects one index per logical wait, and removes all entries at completion. Futex2 wait/wake honor 32-bit masks, absolute timeouts and Linux clock IDs; requeue decodes two Linux wait-vector descriptors. Local WAKE_OP uses an atomic RMW and queue-locked wake selection. Direct address ulock mode is removed; ARM64 still uses per-waiter ulock wake words. The v3 broker atomically registers all-shared vectors and selects one index per logical wait. Mixed local/shared vectors still return ENOSYS. Processes sharing futexes must use the same broker version. Native signal interruption, PI, robust futexes and mixed shared/local vectors need further conformance testing.
- The minimal dynamic loader validates GNU hash, dependency and constructor metadata and the complete two-word TLSDESC target. Deferred relocations retain their addends and TLS definition state. PT_TLS registration no longer depends on a nonempty relocation table. The stub implements Variant I (ARM64) and Variant II (x86-64) TLS, including DTPMOD, DTPREL/DTPOFF, TPREL/TPOFF and TLSDESC relocations. Static layout freezes when the first pthread is created; new TLS modules after that point are rejected. Trusted-shim IFUNC/IRELATIVE have experimental explicit finalization (`EOM_SHIM_IFUNC=1`, x86-64); ARM64 resolver ABI, main executable IFUNC and general dynamic TLS remain incomplete.

See [Process startup](PROCESS_STARTUP.md) for ABI details and [Compatibility](COMPATIBILITY.md) for validation status.
