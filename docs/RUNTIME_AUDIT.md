# Runtime compatibility audit — 2026-12-17

**English** · [Português (BR)](RUNTIME_AUDIT.pt-BR.md) · [Documentation](README.md)

**Historical record.** The current engine matrix and new execution paths are documented in [Engines](ENGINES.md).

Baseline: `b7e00f43ce7a2b3f4ce202fd4d46b4cbfc26ffa3`. This is a source review and targeted correction, not a full native validation.

## Changes
- Route legacy Intel open/stat/lstat through shared Linux hooks (same root/path and error translation as openat/newfstatat).
- Correct AArch64 F_GETFL directory and no-follow flag numbers; regression checks native reported flags.
- Validate socket and accept4 flag masks before creating/accepting a descriptor. Apply host descriptor flags with checked errors; close partially configured sockets and preserve the original error. socketpair publishes its descriptors only on success. Existing synthetic netlink handling remains separate. The Darwin fcntl fallback is not atomic against concurrent fork/exec.
- Reuse the checked descriptor helper in pipe2 fallback and add portable tests.
- Expand shell smoke checks and retain bounded timeout stdout/stderr.

- Translate supported socket message flags in send/recv paths, test nonblocking/peek over socketpair, reject short IPv4/IPv6 inputs and preserve full output sockaddr length on truncation.

## Pipeline
CLI -> ELF64 validation / PT_LOAD mapping -> interpreter or minimal linker / shims -> initial stack and TLS -> architecture-specific syscall patching -> native guest instructions -> trampoline switches to host execution context -> Linux ABI dispatcher -> filesystem/process/memory/network/graphics adapters -> Darwin public APIs (some private primitives remain) -> Linux return value and guest context restoration. Fork/exec and signals create additional lifecycle paths.

## Evidence and remaining work
Historical native CI run 49546936923 (commit c7eca8c7cefc81fdf5f3d4e92eae034f0f1cc952): Intel job passed; ARM64 built, passed 7 host tests, malformed ELF and libc/bind fixtures, then timed out in BusyBox pipeline after echo/uname. Portable run 49546936927 succeeded for that historical commit. Current changes require fresh CI; native runtime was unavailable to the reviewer.

P0: reproduce BusyBox pipeline and fish command substitution; isolate fork/pipe/dup/close/wait and signal-frame/TLS corruption; keep tests failing until fixed. Validate remaining Unix path and unsupported socket/address cases; verify SSH on loopback using a disposable rootfs, guest host keys, explicit authorized key, session and cleanup. No SSH end-to-end claim.
P1: complete shared futex semantics, native Intel threading and register preservation, dynamic ELF TLS/IFUNC/versioning, guest VM granularity, job control, virtual FD lifecycle and errno translation. Audit duplicate legacy host hooks and remove only after coverage. Test actual glibc/musl workloads.
P2: expand VFS/proc/dev, networking ancillary data and poll semantics, graphics, resource accounting and both-architecture app matrix.

No VM, CPU translation or security containment is provided. Run only trusted guests. See ARCHITECTURE.md and COMPATIBILITY.md for existing scope.

## Follow-up: wait and signal descriptor lifecycle

- Use a shared monotonic deadline helper with saturating arithmetic and rounded-up poll milliseconds; reject invalid timespecs.
- Bound signalfd polling slices to 10 ms, terminate finite pselect waits, and do not block again after collecting epoll events.
- Copy only the Linux ELF64 fd_set extent into local host sets; reject nfds above FD_SETSIZE. pselect installs translated masks atomically via the host API.
- Route legacy Intel poll through the shared path; ppoll/epoll mask replacement remains non-atomic on the current fallback and needs native stress tests.
- Close the hidden signalfd writer on the last reference; validate creation flags and set both pipe endpoints' flags with checked failures.
- Add portable tests for invalid timespecs, overflow and rounding. Native event-loop and shell regression results are still pending.

A freestanding dual-architecture ELF fixture now exercises real signalfd, pselect6, ppoll, pipe and epoll syscalls in native CI. This is a regression gate, not a passing result until the workflow executes.

## Follow-up on main

Both audit PRs were merged, preserving the concurrent HVF PT_INTERP bootstrap. The native memfd fallback now validates names/flags and honors CLOEXEC; sealing and hugetlb remain unsupported. fallocate mode 0 no longer shrinks existing files and other modes return EOPNOTSUPP; physical allocation remains unimplemented. epoll_create1 validates flags. HVF adds virtual-descriptor ppoll without signal masks, and corrects rooted directory status flags. Portable and hardware fixtures cover the new paths; native validation remains pending.

## 2026-12-18: common-dispatch boundary review

HVF now explicitly marshals supported calls, validates page permissions and strings, copies iovecs without modifying the guest, and consistently resolves descriptors before shared VFS/I/O hooks. Unknown calls return ENOSYS rather than invoking native process/TLS hooks. Native fixes include eventfd flag validation and semaphore metadata duplication, getrandom validation, and argument parser bounds/guest argument preservation. HVF unsupported loader options now fail instead of being ignored. Regression fixtures cover pointer faults and unchanged iovecs. Hardware validation remains pending.

## Follow-up: poll, clock and file descriptor ABI

Shared poll bit translation preserves guest fd/events, maps readiness in both engines, and removes probing sockets in the debug path. Shared lseek maps Linux SEEK_DATA/HOLE to host constants. Clock hooks reject invalid IDs/flags and sleep timespecs; coarse/boottime and absolute realtime sleep remain approximations. HVF adds checked sleep and basic file syscalls, plus rejects write-only file mmap and conflicting fixed flags. Tests cover common helper behavior and native/HVF guest regressions.
