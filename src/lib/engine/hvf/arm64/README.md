# Experimental ARM64 HVF engine

Run on an Apple Silicon Mac with hardware virtualization enabled:

```sh
cmake -S . -B build -DEOM_ENABLE_HVF=ON
cmake --build build
./build/ElfOnMac --backend=hvf /path/to/static-arm64.elf
python3 tests/hvf_smoke.py build/ElfOnMac
```

The default engine is unchanged. The HVF runner accepts static little-endian ET_EXEC and self-relocating ET_DYN (static PIE) images within a bounded 64 MiB identity-mapped address space, with non-overlapping RX/RW ELF pages. It builds a Linux-style initial stack with arguments (no inherited environment), runs EL0 on a single vCPU, and forwards SVC through an EL1 vector and HVC. It handles isolated descriptor read/write/readv/writev/close/dup/dup3/pipe2 and selected fcntl commands, clock_gettime/clock_getres (IDs 0–4), sched_yield, getrandom, getpid/gettid and exit/exit_group; and bounded anonymous data-only mmap, munmap, mprotect and brk; other syscall numbers return Linux ENOSYS. It does not patch guest code. Unsupported exceptions terminate the runner.

This is an experimental proof of the trap mechanism, not a compatible replacement for the native engine and not a security sandbox. Dynamic linking, full VFS, descriptor inheritance across exec and pointer-taking fcntl commands, general shared syscall dispatch, full memory syscall semantics, TLS system-instruction traps, threads, signals and process lifecycle are not integrated. The common stack builder is reused, with its pointer values rebased into guest memory. The stage-1 tables restrict EL0 permissions; the stage-2 RAM mapping is broad. Hardware runtime testing is required before claiming support. Do not use untrusted guests.

API reference: https://developer.apple.com/documentation/hypervisor
Design reference (independent implementation): https://github.com/sysprog21/elfuse/blob/main/docs/internals.md

The portable `hvf_memory_regression` test checks address bounds, permissions, allocation, zeroing, heap growth and unmapping. Mapping changes return through an EL1 TLB invalidation sequence. Executable private mappings and MAP_FIXED/MAP_FIXED_NOREPLACE are limited to the dynamic arena. Writable+executable mappings are rejected. Initial ELF pages permit only permission reductions (RELRO). Private file mappings use bounded snapshots, zero-fill the final partial page and reject whole pages past EOF; they do not implement coherent shared mappings or SIGBUS. Hardware testing is still required.

A 256-entry descriptor table owns duplicates of the inherited standard streams and its own pipes. Host descriptors always use close-on-exec. It reuses the common host pipe helper, Linux errno translator and simple clock/scheduler handlers; native handlers that depend on guest TLS or virtual process state are not called directly. The portable descriptor regression checks nonblocking pipes, duplication, EOF and cleanup.

The portable image loader lives in `image.c`, validates program headers and entry ranges before committing page permissions, and rebases ET_DYN at an aligned guest address. AT_ENTRY and AT_PHDR are guest addresses. PT_INTERP is now parsed and an ET_DYN interpreter can be loaded from EOM_HVF_ROOT. The initial PC points to the interpreter, while AT_ENTRY/AT_PHDR describe the main executable and AT_BASE describes the interpreter bias. Nested interpreters are rejected. No host-side dynamic symbol resolution or relocation is performed. Static PIE startup is responsible for self-relocation. The `hvf_image_regression` test covers ET_EXEC, ET_DYN and interpreter placement and rejection of nested interpreters.

The runtime uses the common VFS for openat, fstat, newfstatat, getcwd, readlinkat, access and getdents64 on real host descriptors. Configure the root with --root. Synthetic descriptors without native backing, unsupported loader options, and syscalls without a reviewed marshalling path are rejected. Descriptor slots map to host fds consistently, including file mmap. All pointer-bearing calls use checked guest ranges or bounded copies; iovec metadata is never modified in guest RAM. ppoll is limited to ordinary virtual descriptors and no guest signal mask. File mappings remain private data snapshots; full dynamic linking, threads, signals, fork and exec remain incomplete. Hardware tests are required; this is not a sandbox.

With --root (or EOM_HVF_ROOT), the main ELF and interpreter are opened through the common VFS, and the initial guest CWD is the configured root. Without a root, the main ELF is opened as a host path. The caller's working directory is restored on normal runner cleanup.

Executable mappings use host cache maintenance and an alternate EL1 TLB/I-cache invalidation return path. Fixed mappings cannot replace the initial images, heap, stack or shim; file snapshots are loaded before replacement. Full Linux mmap semantics, coherent shared mappings, and hardware verification remain pending.

The common poll event translator is reused by both engines. HVF also marshals nanosleep/clock_nanosleep, ftruncate, fallocate, flock, fsync/fdatasync and the restricted memfd_create fallback. Unsupported clock IDs and mapping flag combinations are rejected. Coarse clocks and boottime are approximated, and absolute realtime sleep does not track wall-clock adjustments. Native hardware tests remain necessary.

The HVF runner now marshals Linux time structures via aligned host locals, supports nanosleep, gettimeofday, one-vCPU sched_getaffinity, and query-only getrlimit/prlimit64 for stack, descriptor count and address space. Unsupported resource types and mutations are rejected. UID/GID auxiliary entries use the same shared credential reads as syscalls. The guest integration fixture exercises these calls; native HVF validation is still required.

## Measured hardware run (2026-12-19, Apple M4 Pro, macOS 27.3)

Built separately with `-DEOM_ENABLE_HVF=ON`; the ad-hoc signature carrying the hypervisor entitlement was accepted by Hypervisor.framework. The canonical `build/` cache on this machine has HVF disabled, so `build-hvf/` was used.

Passing on hardware:

- `hvf_memory_regression`, `hvf_descriptors_regression` and `hvf_image_regression`.
- `tests/hvf_smoke.py build-hvf/ElfOnMac build-hvf/fixtures/hvf_guest.elf`: SVC getpid/exit, malformed ELF rejection, X18/TPIDR_EL0 preservation across syscalls, anonymous mmap, pipe round trip, EFAULT handling and exit.
- Static BusyBox as a real Linux guest: `echo`, `--list`, `uname -a` and `ls /` complete. With `--root`, the guest sees only that tree, host `/etc/hosts` is hidden, and guest writes appear in the root's `/tmp`.

Measured limits:

- `fork` returns ENOSYS: shell pipelines fail with `can't fork`.
- `socket` returns ENOSYS: the guest has no networking.
- `/dev` is not available inside the guest: `ls /dev` fails.
- The dynamic BusyBox from the Alpine root is rejected as unsupported or malformed.
- `/proc` is the same materialized tree as the native engine: `/proc/self/status`, `/proc/mounts` and `ps` work, and the session filter hides unrelated host processes. `getpid`/`gettid` return the launcher host PID, so `/proc/self` describes the guest's own process.
- A session started with `--root` joins the shared root process registry. `tests/root_process_visibility_integration.py --launcher-arg=--backend=hvf` passed on ARM64: an HVF lookup in the same root saw the HVF leader's `/proc/<pid>/comm`, a different root hid it, and the exited PID was hidden. The view is bidirectional with respect to the guest's own PID.
