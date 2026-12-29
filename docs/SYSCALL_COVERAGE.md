# Syscall coverage

**Scope:** the table below describes the existing Linux personality, not the experimental static ELF i386/PPC/PPC64 runner. That runner exposes exit, stdio read/write/readv/writev, virtual uname, selected clocks and IDs; other calls return ENOSYS. See [Engines](ENGINES.md).

**English** · [Português (BR)](SYSCALL_COVERAGE.pt-BR.md) · [Compatibility](COMPATIBILITY.md)

This is the map of the Linux syscall surface emulated by ElfOnMac. "Subset" means
the syscall works for the common ABI shape but some kernel features are not
emulated, always because the Darwin host does not expose an equivalent.

## Engines

| Engine | Status |
| --- | --- |
| `native` arm64 (default) | Full loader; syscalls through rewritten `svc` sites |
| `hvf` arm64 (experimental) | Hypervisor.framework; reviewed ELF, filesystem, process, thread, signal, time and socket syscall subsets. Selected with `--backend=hvf`; see the [HVF status and limits](../src/lib/eom/engine/hvf/arm64/README.md) |
| `native` amd64 | Built on x86-64 hosts; requires x86-64 Capstone and X11 |

## Implemented syscall families

| Family | Notes |
| --- | --- |
| Process | `clone`/`clone3`, `vfork`, `execve`/`execveat`, `wait4`/`waitid`, `fork`, credentials, rlimits, `prctl` subset |
| Filesystem | `openat`/`openat2`, `*at` family, xattr (path/fd/symlink), statx, chroot/bind path translation |
| Sockets | BSD sockets, `accept4`, `recvmmsg`, `sendmsg`/`recvmsg`, `SO_DOMAIN`/`SO_PROTOCOL`/`SO_RCVTIMEO` |
| Netlink | Emulated `NETLINK_ROUTE`: links, addresses, routes, neighbours, rules (`ip`, `ipcs` work) |
| IPC | POSIX mq (`mq_open` ... `mq_notify`), SysV shm/msg/sem (with `SEM_UNDO`) |
| Events | `eventfd`, `epoll`, `poll`/`ppoll`, `pselect6`, pipes |
| Signals | `signalfd4`, `rt_sigtimedwait`, `rt_sigqueueinfo`, the guest signal bridge |
| Timers | `timerfd_create/settime/gettime`, POSIX timers via the guest |
| inotify | `inotify_init1`, add/rm watch over kqueue `EVFILT_VNODE` |
| AIO | `io_setup`/`io_submit`/`io_getevents`/`io_cancel`/`io_pgetevents` (synchronous worker) |
| io_uring | See the subset below |
| bpf | See the subset below |
| perf | `perf_event_open` for software counters (task/CPU clock, page faults, context switches) |
| ptrace | See the subset below |
| rseq | Registration with a real `cpu_id`; `rseq_cs` abort on signal delivery |
| Keyrings | `add_key`, `request_key`, `keyctl` over in-memory session/process/thread keyrings |
| Futex | Classic futex, `futex_waitv`, `futex_wait`/`wake`/`requeue` (new ABI) |

The HVF backend also routes `FUTEX_LOCK_PI`, `FUTEX_UNLOCK_PI`,
`FUTEX_TRYLOCK_PI`, `FUTEX_WAIT_REQUEUE_PI`, and `FUTEX_CMP_REQUEUE_PI`
through the shared futex implementation. This models lock ownership and
handoff, not host scheduler priority boosting; robust owner-death semantics
remain incomplete.

## Documented subsets

- **io_uring**: SQ/CQ rings, async worker, `NOP READV WRITEV READ WRITE FSYNC
  SYNC_FILE_RANGE SENDMSG RECVMSG ACCEPT CONNECT FALLOCATE OPENAT CLOSE STATX
  FADVISE MADVISE SEND RECV SHUTDOWN SPLICE TEE RENAMEAT UNLINKAT MKDIRAT
  SYMLINKAT LINKAT FSETXATTR SETXATTR FGETXATTR GETXATTR SOCKET MSG_RING
  POLL_ADD (multishot) TIMEOUT SEND_ZC`; provided buffers and buffer-select
  reads; registered buffers/files/eventfd; poll and timeout update/removal.
  Missing: linked timeouts, SQPOLL, IO poll, ring-to-ring fd passing.
- **bpf**: map types hash, array, prog array, perf-event array, cgroup array,
  per-CPU hash/array, LRU hash, LPM trie, queue, stack; object ids and
  `OBJ_GET_INFO_BY_FD`; BTF load (opaque); an eBPF interpreter (ALU32/64,
  jumps, memory, atomics, `LD ABS/IND`, tail calls) and helpers for maps,
  time, random, CPU/pid/uid/comm, packet loads, checksums, signals and
  `probe_read*`. No JIT, no verifier beyond a structural pass, no BTF parsing.
- **ptrace**: self-tracing only (`TRACEME`, `PEEK`/`POKE`, `GETREGS`/`SETREGS`,
  `GETREGSET`/`SETREGSET` for `NT_PRSTATUS`, `NT_PRFPREG`, `NT_ARM_TLS`,
  `NT_ARM_SYSTEM_CALL`, `GETSIGMASK`/`SETSIGMASK`, `GETSIGINFO`,
  `PEEKSIGINFO`, `GET_SYSCALL_INFO`, no-op control requests). Attaching to
  another process needs a task port and returns `EPERM`.
- **rseq**: registration is real (area validated, `cpu_id` from
  `pthread_cpu_number_np`); a `rseq_cs` critical section is aborted when a
  signal is delivered. Preemption without a signal cannot be observed from
  user space on Darwin.

## amd64

The amd64 half builds and its host-side tests can run under Rosetta on Apple
Silicon, but executing amd64 guests requires an x86-64 host with x86-64
Capstone and X11. This machine only has arm64 dylibs, so the amd64 guest suite
has not been executed here.

### Static translated EOM subset (follow-up)

Both engines: inherited-stdio descriptor ownership, close/dup/dup2/lseek, bounded getrandom, scalar/vector I/O, virtual uname/time/IDs. Unicorn only: bounded anonymous mmap/mmap2, brk, mprotect and mmap-area munmap. General rootfs, fd-backed mmap and destructive MAP_FIXED are unsupported. See [Engines](ENGINES.md).

Update: translated routes add read-only rootfs open/openat, stat/stat64/statx, pread64, readlink/access, selected fcntl, private file mmap and bounded MAP_FIXED (Unicorn), and set/get_thread_area (Unicorn i386). No mutable VFS, MAP_SHARED, full threading or libc validation. See [Engines](ENGINES.md).
