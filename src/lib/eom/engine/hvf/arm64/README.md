# Experimental ARM64 HVF engine

Run on an Apple Silicon Mac with hardware virtualization enabled:

```sh
cmake -S . -B build -DEOM_ENABLE_HVF=ON
cmake --build build
./build/eom --backend=hvf /path/to/static-arm64.elf
python3 tests/hvf_smoke.py build/eom
```

The default engine is unchanged. The experimental HVF runner accepts bounded ARM64 ET_EXEC and ET_DYN images, including a dynamic interpreter and its `DT_NEEDED` libraries from the configured root. It builds a Linux-style initial stack and runs guest code at EL0; each guest thread has its own HVF vCPU, with a limit of 64 concurrent threads. SVC enters an EL1 vector and HVC syscall dispatcher. The reviewed syscall surface includes descriptor and VFS operations, time, sockets under the shared network policy, process lifecycle, signals, and futexes; unsupported syscall numbers return Linux ENOSYS. It does not patch guest code. Unsupported exceptions terminate the runner.

This remains experimental, is not a compatible replacement for the native engine, and is not a security sandbox. Dynamic TLS/IFUNC breadth, full Linux memory semantics, and several syscall families remain incomplete. PI futex lock/unlock/trylock and PI requeue operations now use the shared EOM futex implementation; ownership and handoff are modeled, but host priority boosting and robust owner-death handling are not complete. The stage-1 tables restrict EL0 permissions; the stage-2 RAM mapping is broad. Hardware runtime testing is required before claiming support. Do not use untrusted guests.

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
- `tests/hvf_smoke.py build-hvf/eom build-hvf/fixtures/hvf_guest.elf`: SVC getpid/exit, malformed ELF rejection, X18/TPIDR_EL0 preservation across syscalls, anonymous mmap, pipe round trip, EFAULT handling and exit.
- Static BusyBox as a real Linux guest: `echo`, `--list`, `uname -a` and `ls /` complete. With `--root`, the guest sees only that tree, host `/etc/hosts` is hidden, and guest writes appear in the root's `/tmp`.

The 2026-12-23 local smoke run used `build/eom` configured with
`EOM_ENABLE_HVF=ON`. `python3 tests/hvf_smoke.py build/eom` passed the static
SVC/ELF checks and, when the local Alpine rootfs was present, a dynamically
linked BusyBox plus `/dev/null`, `/dev/zero` and `/proc/self/status` checks.

Measured limits:

- `fork` returns ENOSYS: shell pipelines fail with `can't fork`.
- `socket` returns ENOSYS: the guest has no networking.
- Only selected `/dev` nodes are exposed; this does not establish complete Linux device coverage.
- Dynamic BusyBox and the selected `/dev`/`/proc` smoke paths pass, but wider dynamic TLS/IFUNC and syscall compatibility remain incomplete.
- `/proc` is the same materialized tree as the native engine: `/proc/self/status`, `/proc/mounts` and `ps` work, and the session filter hides unrelated host processes. `getpid`/`gettid` return the launcher host PID, so `/proc/self` describes the guest's own process.
- A session started with `--root` joins the shared root process registry. `tests/root_process_visibility_integration.py --launcher-arg=--backend=hvf` passed on ARM64: an HVF lookup in the same root saw the HVF leader's `/proc/<pid>/comm`, a different root hid it, and the exited PID was hidden. The view is bidirectional with respect to the guest's own PID.
