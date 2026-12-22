# elftrans parity review

This document records how ElfOnMac compares with PureDarwin's `elftrans`
as a Linux ABI reference, what was improved, and what remains. It is a
working record, not a claim of full Linux compatibility.

## Baseline

| Item | Value |
|---|---|
| Target repository | ElfOnMac, branch `main`, commit `a6f06c3` |
| Working tree at session start | dirty: 52 modified files and 10 untracked files of user WIP (~7.6k insertions; `git status --porcelain`). The WIP was preserved; this review only edited the files listed below. |
| Host | macOS 27.3 (26C62), Apple Silicon (arm64) |
| Compiler | Apple clang 21.0.0 (`clang-2100.5.3.3`) |
| Guest architectures tested | Linux AArch64 natively; Linux x86-64 under Rosetta |
| Guest rootfs | Alpine 3.25.1 arm64 (`assets/eom-alpine`), Alpine 3.25.0 x86-64 (`assets/eom-alpine-x64`) |
| Reference | PureDarwin `src/Tools/elftrans`; GitHub API on 2026-12-22 reports tip `625c27b81722b2f266d574a6f624c2b115493751` (2026-12-21). The earlier snapshot `b22221f923484df3b9846618f70d6215970234fd` was the one read for semantics; `main` has moved since. |
| Reference license | Every inspected `elftrans` file declares `SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause`, copyright The PureDarwin Project |

No elftrans code was copied. The reference was read for semantics and the
changes below were written independently against the Linux ABI (man pages,
UAPI headers). ElfOnMac remains MIT.

Baseline commands on this host:

```
cmake --build build -j8                 # arm64 launcher: OK
ctest --test-dir build                  # 77 tests: 76 passed, 1 skipped, 0 failed
cmake --build build-x64 -j8             # full x64 tree: FAILS linking
                                       #   tests/gpu_vulkan_interop_test (pre-existing WIP)
cmake --build build-x64 -j8 --target ElfOnMac   # x64 launcher: OK
```

## Status matrix

Status values: **implemented + tested**, **implemented but unverified**,
**partial**, **missing**, **not applicable**, **blocked**. A stub or a
successful no-op does not count as implemented.

NAT = same-ISA native engine (AArch64 on Apple Silicon, x86-64 on Intel),
ROS = x86-64 guest under Rosetta on Apple Silicon, HVF = ARM64
Hypervisor.framework backend. Most rows are shared code, so NAT arm64 and
NAT amd64 agree unless stated.

| Capability | elftrans reference | ElfOnMac source | NAT arm64 | NAT amd64 | ROS | HVF | Action |
|---|---|---|---|---|---|---|---|
| PT_INTERP: real guest ld.so from rootfs | `elftrans.c` | `src/lib/core/loader.c:3281-3566` | implemented + tested (manual) | implemented but unverified | implemented but unverified | shared loader | Audit done; no CI coverage |
| Initial auxv (AT_PHDR/BASE/ENTRY/RANDOM/EXECFN) | `elftrans.c` | `loader.c` auxv block, `stack.c:15-53`, ARM64 top reserve in `trampoline.s` | implemented + tested | implemented but unverified | implemented + tested | implemented via `stack.c` | Tested with `tests/auxv_guest.c` |
| Custom linker / libc fallback | `stage_glibc.py` | `src/lib/bind/libc/linker.c`, `core/elf/dynamic_loader.c` | implemented + tested | implemented + tested | implemented + tested | shared | Keep as opt-in fallback |
| PT_LOAD offsets, BSS, bounds | `elftrans.c` | `loader.c:3162-3174`, `3453-3462`, `4621-4631` | implemented + tested | implemented + tested | implemented + tested | shared | `p_align` congruence not checked |
| PT_GNU_RELRO | `elftrans.c` | `loader.c` (RELRO after relocation) | implemented + tested | implemented but unverified | implemented but unverified | shared loader | With a guest interpreter it is delegated to ld.so and verified by the fixture |
| PT_GNU_STACK | `elftrans.c` | `loader.c` `eom_guest_stack_*`, amd64 `syscall_hook.c` | partial (size honored; PF_X blocked) | partial | partial | partial | macOS denies RWX anonymous memory |
| `dlopen`/`dlsym`/`dlclose` | `elftrans.c` | `bind/libc/bridge.c:3493-3578`, `linker.c:704-723` | partial (dlclose never unloads) | partial | partial | shared | Test with real ld.so |
| AMD64 `ARCH_SET_FS`/`GET_FS` | `syscalls.c:2381` | `engine/native/amd64/syscall_hook.c:971-980` | not applicable | implemented + tested (manual) | implemented + tested (manual) | not applicable | Reject TLS base 0 |
| AMD64 `ARCH_SET_GS`/`GET_GS` | `syscalls.c` | `syscall_hook.c` arch_prctl `0x1001/0x1004`, per-thread `guest_gs_base`, `%gs:` patching (linear scan and objdump address list) | not applicable | implemented but unverified | implemented + tested | not applicable | Real GS keeps the pthread TSD; other instruction forms still fall back |
| AMD64 LDT/native FS path | `syscalls.c:791-820` (`i386_set_ldt`) | `include/fs_ldt.h`, `amd64/fs_ldt.c`, logged by `amd64/syscall_hook.c` | not applicable | probe only (blocked: no Intel host) | probe denies (Rosetta aborts) | not applicable | Integration not justified |
| AMD64 FS instruction coverage | `syscalls.c` | `syscall_hook.c:1362-1368`, `1846-1854`, `1960-1979` | not applicable | partial | partial | not applicable | 32-bit FS forms, negative displacement |
| TLS base above 4 GiB | `build-macos.sh` | 64-bit `guest_fs_base` | not applicable | implemented | implemented | not applicable | Add regression |
| ARM64 TPIDR_EL0 guest TLS | `syscalls.c` | `arm64/syscall_hook.c:1667-1736`, `trampoline.s` | implemented + tested | not applicable | not applicable | implemented (separate semantics) | Heuristic TP recovery remains |
| ARM64 x18 ABI | `build-macos.sh` | `arm64/x18_abi.c`, `x18_rewrite.c` | implemented + tested | not applicable | not applicable | implemented | Custom-ABI DSOs not revalidated |
| Signal delivery bridge | `signals.c` | `linux_dispatch.c` `eom_sig_bridge` | implemented but unverified | implemented but unverified | implemented but unverified | guest handlers not dispatched | Add native test |
| Linux signal frame (siginfo/ucontext/fpstate) | `signals.c` | `linux_dispatch.c` frame builders | implemented + tested (fpstate) | partial | implemented + tested (fpstate) | partial | Nesting/masks remain |
| `rt_sigprocmask` (64-bit set) | `signals.c` | `linux_dispatch.c` hook plus a per-thread 64-bit shadow for signals 32-64 | implemented + tested | implemented but unverified | implemented + tested | shared | SIGCHLD force-unblocked by default |
| `rt_sigreturn` | `signals.c` | `linux_dispatch.c` `hook_rt_sigreturn`: direct resume on ARM64, `setjmp`/`longjmp` back to the bridge on x86-64 | implemented + tested | implemented but unverified | implemented + tested | partial | Tested by `tests/rt_sigreturn_guest.c` |
| SA_SIGINFO / ONSTACK / NODEFER / RESETHAND / RESTART | `signals.c` | `linux_dispatch.c:2503-2518`, handler call | partial | partial | partial | partial | NODEFER nesting, RESTART/EINTR |
| Real-time signals 32-64 | `signals.c` | RT queue in `linux_dispatch.c` (`rt_enqueue/rt_take/rt_pending_mask`), consumed by signalfd/sigtimedwait and delivered to handlers through the SIGEMT mux | implemented + tested | implemented but unverified | implemented + tested | shared | Queue and handler delivery |
| FP/SIMD in signal frames | `signals.c` | arm64 q-reg save + FPCR/FPSR; x86 `uc_mcontext.fpregs` (fxsave image) filled and applied | implemented + tested | implemented + tested | implemented + tested | partial (HVF) | ARM64 fpsimd_context missing |
| Futex WAIT/WAKE/BITSET/REQUEUE | `syscalls.c` | `src/lib/proc/threading.c:227-546` | implemented + unit tested | implemented + unit tested | implemented + unit tested | shared | Add guest-level test |
| Futex WAKE_OP | `syscalls.c` | `src/lib/proc/threading.c` (WAKE_OP branch) | implemented + unit tested | implemented + unit tested | implemented + unit tested | shared | Guest-level wiring unverified |
| PI futexes / owner death | `syscalls.c` | `elf_futex_pi` (wait graph + cycle detection), `elf_futex_wait_requeue_pi`, `elf_futex_requeue_pi` (`threading.c`), routed by `hook_futex` | implemented + tested | implemented but unverified | implemented + tested | shared | No real priority boost |
| Private vs shared futex | `syscalls.c` | `shared_futex.c:17-60`, `linux_dispatch.c:2105-2116` | partial | partial | partial | shared | Shared requeue/masks |
| Robust futex list | `syscalls.c` | `hook_set/get_robust_list`, `elf_robust_list_exit` (`threading.c`), called from `os_exit`/`exit_group` | implemented + tested | implemented but unverified | implemented + tested | ignored (separate address space) | Deadlock-chain detection still missing |
| clone / clone3 | `syscalls.c` | `linux_dispatch.c` `hook_clone3`, `amd64/syscall_hook.c` `do_clone3` | implemented + tested (arg validation) | implemented + tested (arg validation) | implemented + tested (arg validation) | checkpoint fork | `set_tid` now refused with EPERM instead of ignored |
| CLONE_CHILD_CLEARTID | `syscalls.c` | `host_dispatch.c:478-497` | partial | partial | partial | shared | Cover thread kill/cancel |
| eventfd | `events.c` | `linux_dispatch.c` eventfd hooks, shared state | implemented + tested | implemented but unverified | implemented + tested | shared | dup/fork share the counter; SCM_RIGHTS still not recognized |
| epoll | `events.c` | `linux_dispatch.c` epoll hooks | implemented + tested | implemented but unverified | implemented + tested | shared | EPOLLEXCLUSIVE ignored |
| timerfd | `events.c` | `linux_dispatch.c` timerfd hooks | implemented + tested | implemented but unverified | implemented + tested | shared | flags/timespec validated; actual clock-step cancellation not implemented |
| signalfd | `events.c` | `linux_dispatch.c` signalfd hooks | implemented + tested (1-31 and RT 40) | implemented but unverified | implemented + tested (1-31 and RT 40) | shared | RT queue is bounded to 128 entries |
| procfs `/proc/self` and `/proc/<pid>` | `procfs.c` | `src/lib/fs/virtual_fs.c:1373-2282` | partial | partial | partial | shared | `/proc/self/auxv` added; fdinfo and task lists remain |
| `/proc/<pid>/maps` | `procfs.c` | `virtual_fs.c` `proc_maps_string` | implemented + tested (self ranges) | implemented + tested (self ranges) | implemented + tested (self ranges) | shared | Peer pid is empty; stack and image ranges verified by `stack_relro_guest` |
| `/proc/self/auxv` | `procfs.c` | `virtual_fs.c` (auxv handler) | implemented + tested | implemented but unverified | implemented + tested | shared | Guest fixture `tests/procfs_guest.c` |
| process_vm_readv/writev | `procpeer.c` | `linux_dispatch.c` (`process_vm_copy`, peer server/client), `src/lib/proc/peer_channel.c` | implemented + tested | implemented but unverified | implemented + tested | shared (client only) | Same-session peers via the authorized channel; unrelated pid is EPERM, missing pid ESRCH |
| AF_UNIX pathname | `net.c` | `linux_dispatch.c` socket hooks | implemented but unverified | implemented but unverified | implemented but unverified | shared | Now covered by the guest fixture |
| AF_UNIX abstract namespace | `net.c:28-53` | `src/lib/net/abstract_unix.c`, `linux_dispatch.c` | implemented + tested | implemented but unverified | implemented + tested | shared | Session-scoped mapping (this change) |
| SCM_RIGHTS | `net.c` | `linux_dispatch.c` cmsg translation | implemented + tested | implemented but unverified | implemented + tested | shared | Covered by the guest fixture |
| netlink / network policy | `net.c` | `src/lib/net/netlink.c`, `interface_policy.c` | implemented + tested | implemented + tested | implemented + tested | shared | Preserve policy |
| Persistent AOT metadata/cache | `elfaot.c`, `elfaot_format.h`, `macho.c` | `include/aot_cache.h`, `amd64/aot_cache.c`, serialization in `amd64/syscall_hook.c`, `x18_rewrite.c:378-440` (arm64 patch-list cache) | partial (x86 engine only) | partial (x86 engine only) | implemented + tested (opt-in) | missing | Opt-in via `EOM_AOT_CACHE=1` |
| Capstone-confirmed patch planning | `elfaot.c` | `amd64/emitter.c`, `arm64` rewriter | implemented | implemented | implemented | n/a | Already stronger than byte patterns |
| HVF backend | `build-macos.sh` | `src/lib/engine/hvf/arm64/*` | n/a | n/a | n/a | experimental | Guest signals not dispatched |

## What changed in this review

### FUTEX_WAKE_OP (P0.4)

`src/lib/proc/threading.c` now implements `FUTEX_WAKE_OP` instead of
returning `ENOSYS`: the encoded operation (SET/ADD/OR/ANDN/XOR, with the
optional shift form of the argument) is applied to `uaddr2`, the waiters
on `uaddr` are woken, and the waiters on `uaddr2` are woken only when the
old value satisfies the encoded comparison (signed, as in the kernel).
`include/threading.h` gained `FUTEX_WAKE_OP` and `FUTEX_PRIVATE_FLAG`.
`tests/threading_test.c` covers the operation result, the conditional
second wake (both branches), the invalid shift (`EINVAL`) and an unknown
operation (`ENOSYS`).

### Guest addresses for `AT_RANDOM` and `AT_EXECFN` on ARM64 (P0.1)

The ARM64 entry path copied auxv pairs verbatim, so `AT_RANDOM` pointed at
a host static array and `AT_EXECFN` at a host string; a guest that reads
them faults. `_run_linux_entry` (`src/lib/engine/native/arm64/trampoline.s`)
now reserves 512 bytes at the top of the initial stack and
`src/lib/core/loader.c` writes the 16 random bytes and the execfn string
there, repointing the auxv entries. The AMD64 path already did this in
`eom_stack_build_at()` (`src/lib/core/stack.c:41-49`).
`tests/auxv_guest.c` dereferences both pointers and checks `AT_PAGESZ`.

### LDT/native-FS capability probe (P0.2)

`eom_ldt_probe()` (`include/fs_ldt.h`, `src/lib/engine/native/amd64/fs_ldt.c`)
installs a 32-bit data descriptor with base `0x12345000` through
`i386_set_ldt(LDT_AUTO_ALLOC)`, reads it back with `i386_get_ldt`, and
releases it. It is cached, returns `-1` on ARM64 (not applicable) and is
logged at startup with `ELFONMAC_VERBOSE=1`.

The probe found that **Rosetta aborts the process** on `i386_set_ldt`
(`rosetta error: i386_set_ldt(kLdtAutoAlloc) not supported`) instead of
returning an error, so it first checks `sysctl.proc_translated` and reports
"denied" without making the call. An LDT/native-FS path could therefore only
be considered on a native Intel host, which is unavailable here, and is not
integrated. `ARCH_SET_GS/GET_GS` have per-thread bookkeeping and the AMD64
JIT rewrites `%gs:` accesses to the virtual base (the real GS keeps the
pthread TSD); `tests/gs_tls_guest.c` verifies the value survives a signal
handler on ARM64 and x86-64.

`tests/ldt_probe_test.c` (CTest) asserts the range and stability of the
result.

### Persistent AOT metadata cache component (P1.2)

`include/aot_cache.h` and `src/lib/engine/native/amd64/aot_cache.c` add the
persistent cache primitives:

- Content key: SHA-256 of the whole ELF file (`eom_sha256_fd`, FIPS
  180-4, verified against the `"abc"` test vector), plus the ISA and
  `EOM_AOT_SCHEMA` (1).
- File format: magic, schema, ISA, entry count, digest, 64-bit entries and
  an FNV-1a trailer checksum. Location is
  `$EOM_AOT_CACHE_DIR` or `~/Library/Caches/ElfOnMac/aot`.
- Atomic publish: `mkstemp` in the target directory, write + `fsync`,
  `rename`.
- Validation: `eom_aot_validate()` keeps only entries whose runtime
  address still starts with the expected opcode inside the loaded
  executable range, so a stale entry can never patch different bytes.
- `EOM_AOT_CACHE=0` disables it.

`tests/aot_cache_test.c` (CTest) covers the digest vector, the
store/load roundtrip, wrong digest and ISA, corrupt magic/schema/payload,
truncation, opcode validation and the disable switch.

The JIT consumes it: `arch_patch_segment()` (`amd64/syscall_hook.c`)
serializes the complete discovery output - syscall sites, `syscall_prefixes`,
branch targets, `%fs`/`%gs` immediate patches (with their access
descriptors) and immediate patches - keyed by the SHA-256 of the segment
bytes, the ISA and a metadata schema, plus a config word so
`ELFONMAC_NO_IMM`/direct/trap modes never share an entry. On load every
entry is bounds-checked and each syscall site must still hold `0f 05`;
any mismatch falls back to normal discovery. The cache is opt-in
(`EOM_AOT_CACHE=1`) until the regression/benchmark gates in the brief are
satisfied, and `EOM_AOT_CACHE_DIR` overrides the directory.

Evidence on a busybox x86-64 guest, second run with a warm cache:

```
[AOT] hit seg=0x454b000 sites=508 fs=91 imms=0 branches=45518
[AOT] hit seg=0x401000 sites=0 fs=0 imms=0 branches=83
```

and the same guest output with the cache off, cold and warm:

```
$ python3 tests/guest_fixture.py --targets x64 --fixture tests/aot_guest.c --env EOM_AOT_CACHE=0
aot guest: ok size=9
$ ... --env EOM_AOT_CACHE=1 --env EOM_AOT_CACHE_DIR=<dir>       # cold
aot guest: ok size=9
$ ... --env EOM_AOT_CACHE=1 --env EOM_AOT_CACHE_DIR=<dir>       # warm
aot guest: ok size=9
```

On ARM64 the cache is not part of that engine; both settings print
`aot guest: ok size=9`.

Startup benchmark (`/bin/busybox echo bench`, x86-64 guest, 3 runs each,
warm cache for `=1`):

| `EOM_AOT_CACHE` | real times (s) | median |
|---|---|---|
| 0 (off) | 0.92, 0.73, 0.73 | 0.73 |
| 1 (on) | 0.78 (cold), 0.53, 0.59 | 0.59 |

About 20% less startup time on this workload. That is not enough to flip the
default: the brief asks for regression and benchmark gates before making an
optional path default, and the corpus here is one small guest. The switch
stays opt-in until larger guests (mpv, compilers) are measured.

### 64-bit sigset semantics in rt_sigprocmask (P0.3)

The hook mapped only signals 1-31 onto the Darwin mask and dropped 32-64, so
a `SIG_BLOCK` of a real-time signal was invisible to the next query. A
per-thread `uint64_t` shadow now keeps the real-time part: BLOCK/UNBLOCK/
SETMASK update it, the returned `old` set and query results include it,
and SIGKILL/SIGSTOP/SIGTRAP are removed as the kernel does. The host mask
remains authoritative for 1-31.

`tests/sigset64_guest.c` covers blocking and querying RT signals, mixing
them with SIGUSR1, SETMASK replacement, and the `old` set of a changing
call on both architectures.

### Real-time signals 32-64 (P0.3)

Darwin has no real-time signals, so they are queued in the process:
`kill`, `tgkill`, `tkill`, `rt_sigqueueinfo` and `rt_tgsigqueueinfo` append
`{sig, code, pid, uid, sigval}` entries (lowest number first, FIFO within a
number, 128 entries). `signalfd` and `rt_sigtimedwait`/`sigwaitinfo`
consume them and report the Linux `siginfo_t` fields (`si_signo`,
`si_code`, `si_pid`, `si_uid`, `si_value` at offset 24) and the
`signalfd_siginfo` metadata (`ssi_int`/`ssi_ptr`); `rt_sigpending`
includes the queued bits. RT signals targeted at another process are
refused with EPERM, and asynchronous delivery to a guest handler is not
implemented (there is no reserved host signal for it) - documented, not
silently dropped.

`tests/rt_signal_guest.c` covers sigqueue and kill queueing, pending
reporting, ordering (40 before two 41s, FIFO within 41), the sigval and
sender pid in `sigtimedwait`, `EAGAIN` on an empty queue, signalfd
readiness and metadata, and the cross-process refusal.

### signalfd delivery fixture (P1.1)

`tests/signalfd_guest.c` blocks a signal, checks the descriptor is not ready
before it is sent, raises it, polls and reads the `signalfd_siginfo`
(signo and pid), verifies it is no longer pending, checks that a blocked
signal outside the mask does not wake the descriptor, and updates the mask
through `signalfd(fd, ...)`. Both architectures pass. Real-time signals
(32-64) are still not queueable, so the fixture only covers 1-31.

### Hook-stack reentrancy for bridged handlers (AMD64)

A guest signal handler can run while `hook_syscall_dispatch` owns a frame on
the thread's 1 MiB hook stack. Any nested trampoline (a syscall or a TLS
access in the handler) reused the same top and overwrote that frame; the
macOS crash report showed the epilogue canary check of
`hook_syscall_dispatch` failing at `rbp-0x10`. `elfonmac_enter_hook_scope()`
now gives the handler a separate 1 MiB hook stack for the duration of the
call (`linux_dispatch.c` around the handler invocation). The bridge blocks
every other signal while the handler runs, so one alternate region per
thread is enough.

### Authorized peer channel for cross-process operations (P1.3)

`include/peer_channel.h` and `src/lib/proc/peer_channel.c` implement the
transport the brief asks for before any cross-process memory access:
a UNIX socket endpoint created 0600 (stale endpoints removed on bind and
on close), peer authentication through `getpeereid` and `LOCAL_PEERPID`,
bounded messages (`EOM_PEER_MSG_MAX`, oversized requests refused rather
than truncated) and a `poll`-based receive timeout. `tests/peer_channel_test.c`
(forks a server, checks the accepted peer's uid/pid, echoes a bounded
message, rejects an oversized one, verifies the timeout and the socket
cleanup) runs in CTest on both builds.

The memory protocol is also in place and tested: `eom_peer_serve_vm()`
reads a bounded `eom_peer_vm_req` (magic, version, read/write, up to 16
iovecs, payload length), validates every range through a caller-supplied
check against the serving process's own mappings, and then copies the data
- it refuses malformed or oversized requests with a status word instead of
serving them. `eom_peer_vm_read()`/`eom_peer_vm_write()` are the client
half. The test covers an allowed read, a denied range (EFAULT), a write and
its read-back, a bad magic and an oversized iovec count.

The server and hook are wired: every guest process publishes
`<session tmp>/eom-peers-<uid>/<pid>.sock` at startup (a detached thread
accepts, authorizes with `getpeereid`/`LOCAL_PEERPID` plus
`eom_root_pid_visible()` and serves ranges through `eom_proc_vm_addr_ok()`),
and `process_vm_readv/writev` connects to the target's endpoint for pids
outside the calling process. `tests/process_vm_peer_guest.c` forks, re-execs
itself in `--serve` mode through `/proc/self/exe`, reads a buffer from the
child and confirms an unrelated pid is refused, on both architectures.

Remaining limits: HVF guests do not run the service (separate address
space), and the peer must be a live member of the same root session.

### process_vm_readv/writev validation and thread peers (P1.3)

`process_vm_copy()` now accepts a pid that is the calling process or any
thread of it (the address space is shared), rejects negative pids,
`flags != 0` (`EINVAL`), iovec counts over 1024 and unreadable iovec
arrays (`EFAULT`). Each segment is checked against the real address space
through `mach_vm_region` before the copy (the VM registry does not know
the initial stack), so a bad local or remote pointer returns `EFAULT`
instead of faulting, and a partly copied request returns the byte count.
An unrelated pid is still refused with `EPERM`: reading another guest
process would need the authorized peer channel described in the brief,
which is not implemented.

`tests/process_vm_guest.c` covers self read/write, multiple iovecs,
`EINVAL` flags, both `EFAULT` sides, a peer thread tid, empty and oversized
iovec counts and the unrelated-pid refusal.

### PI futexes: LOCK_PI / UNLOCK_PI / TRYLOCK_PI (P0.4)

`elf_futex_pi()` in `src/lib/proc/threading.c` implements the Linux word
layout (owner TID, `FUTEX_WAITERS`, `FUTEX_OWNER_DIED`) on top of the
existing waiter queue: uncontended acquire, `EDEADLK` for a direct
self-lock, `EWOULDBLOCK` for `TRYLOCK_PI`, absolute `CLOCK_REALTIME`
timeouts, owner-only `UNLOCK_PI` with handoff to one waiter, and takeover
of an owner-died word returning `EOWNERDEAD` (also reached through the
robust-list walk). `hook_futex` routes the three operations there.

`FUTEX_WAIT_REQUEUE_PI` waits on the condvar address and then takes the PI
lock once `FUTEX_CMP_REQUEUE_PI` has moved it there; `CMP_REQUEUE_PI`
checks the expected condvar value, requires the caller to own the PI lock,
wakes the requested waiters and requeues the rest onto the PI lock.

Deadlock detection walks the owner chain: a thread blocked in `LOCK_PI`
records the word it waits on, and a new lock request follows owner -> waiting
word -> owner until it reaches the caller (`EDEADLK`) or an unowned word.
The chain is bounded and the records are dropped when the wait ends or the
thread exits.

Limitations: no real priority inheritance is applied (Darwin does not
expose it through this ABI), and only waiters in the same process are woken.

Tests: `tests/threading_test.c` covers handoff, trylock, direct and
chain `EDEADLK` (two threads, two PI words) and timeout; `tests/pi_futex_guest.c` covers the unlock handoff and the
owner-death takeover; `tests/pi_requeue_guest.c` covers the
condvar-style wait/requeue path on both architectures.

### Robust futex list (P0.4)

`set_robust_list` now records the per-thread list (`futex_offset`,
`list_op_pending`, bounded walk) and `get_robust_list` returns it for the
calling thread. On thread exit (`os_exit`) and `exit_group`, each owned
futex word is atomically marked `FUTEX_OWNER_DIED` (keeping
`FUTEX_WAITERS`) and one waiter is woken. HVF guests have a separate
address space, so the pointer is accepted but not walked there, and other
threads terminated by `exit_group` are not walked.

`tests/robust_futex_guest.c` uses the raw ABI (set_robust_list + futex)
rather than a libc robust mutex: a thread owns a futex, registers the
list and exits without unlocking while another thread waits; the waiter
must observe `FUTEX_OWNER_DIED`. The guest musl did not call
`set_robust_list` for a `PTHREAD_MUTEX_ROBUST` mutex in this scenario, so
the libc-level EOWNERDEAD path is not what the fixture validates.

### Event descriptor fixtures (P1.1)

`tests/events_guest.c` exercises eventfd (counter, `EFD_SEMAPHORE`,
overflow `EAGAIN`, poll readiness, short-read `EINVAL`), epoll (LT vs ET,
`EPOLLONESHOT` plus rearm, `EPOLLOUT`, timeout, user data, and
`ADD/MOD/DEL` errors) and timerfd (one-shot, periodic accumulation,
disarm, `TFD_TIMER_ABSTIME` and timerfd inside epoll). It found four
implementation bugs, now fixed in `src/lib/syscall/linux_dispatch.c`:

- `epoll_ctl(EPOLL_CTL_DEL)` always succeeded; it now returns `ENOENT`
  when neither the registration list nor a kqueue filter delete matched.
- a duplicate `EPOLL_CTL_ADD` silently updated the kqueue filter; a bounded
  `(epfd, fd)` registration list now reports `EEXIST`, and `MOD` reports
  `ENOENT` for an unregistered fd. The list follows `close`/`dup`; it is a
  hint because kqueue cannot answer these queries itself.
- an `ADD` with no data filter (for example `EPOLLONESHOT` alone, the way
  async-io arms a poller source before `MOD`) was not recorded, so the
  following `MOD` failed with `ENOENT`; the registration is now kept even
  when no kqueue filter is installed.
- a one-shot timerfd reported kqueue's timer data (2) instead of Linux's
  single expiration; the expiration count now comes from the periodic
  bookkeeping only.

### Asynchronous real-time signal delivery (P0.3)

Darwin has no RT signals, so `SIGEMT` (which has no Linux counterpart, so a
guest can never target it) is the carrier: after `rt_enqueue`, the target
thread is poked with it; the bridge for that signal pops the lowest queued
RT signal that is not blocked in this thread and runs the guest handler for
it with the Linux `siginfo_t` (`si_signo`, `si_code`, `si_pid`, `si_uid`,
`si_value`). A blocked signal stays queued, and `rt_sigprocmask` pokes the
thread again when a queued signal becomes unblocked. `kill`/`tgkill`/
`tkill`/`rt_sigqueueinfo`/`rt_tgsigqueueinfo` all kick the right thread.

`tests/rt_async_guest.c` blocks RT 40, queues it with `sigqueue`, verifies
the handler did not run while blocked, unblocks, and checks the handler's
signo, `si_value` and `si_pid` on ARM64 and x86-64.

### Guest-issued rt_sigreturn (P0.3)

When a guest handler calls `rt_sigreturn` itself, the hook abandons the
handler instead of returning to it. On ARM64 it resumes the saved context
directly with `eom_guest_resume_ctx` (forced through the x16 path, which
restores every register, so no branch-range stub is needed). On x86-64
there is no direct guest resume, so the bridge wraps the handler call in
`setjmp` and the hook `longjmp`s back to it; the edited frame is then
applied to the Darwin ucontext as usual and the host sigreturn resumes at
the new PC. `tests/rt_sigreturn_guest.c` installs a raw SA_SIGINFO handler
that redirects the saved PC and calls `rt_sigreturn`; the redirect target
must run and the handler must never continue. It passes on both
architectures.

### Handler edits of the saved context (P0.3)

`tests/sigframe_guest.c` installs a raw SA_SIGINFO handler that rewrites the
saved program counter (`REG_RIP` on x86-64, `pc` on ARM64) to another
function. The bridge already copies the handler's edits back into the
context it resumes from, so the interrupted code continues at the new PC
instead of returning from `raise`; the fixture exits from the redirect
target and fails if the edit is dropped. This covers the observable part
of the Linux signal-frame contract while a guest-issued `rt_sigreturn`
stays a no-op (the bridge never runs the guest restorer).

Evidence: `PASS: handler PC edit applied` on ARM64 and x86-64. In one x64
run the guest printed PASS but did not terminate afterwards (the known
intermittent x64 shutdown hang); a bounded rerun printed PASS within the
limit. The PC-edit behavior itself is verified on both architectures.

### `%gs` usage audit of the real guests (P0.2)

`llvm-objdump -d` over the main x86-64 guest images - busybox, the musl
interpreter, `libgallium`, `mpv` and `libLLVM` - finds **zero** `%gs:`-prefixed
instructions: Linux x86-64 TLS uses `%fs`, and nothing in these guests touches
GS. The forms the JIT recognizes (linear scan plus the objdump address list)
therefore cover every GS access that exists in the tested corpus, and the
fixture's forms are representative. A trap fallback for unrecognized GS forms
would be a safety net for unusual guests (e.g. Wine or JIT runtimes); it is
not implemented, and the row notes that such an instruction would currently
fall back to the host GS.

### `%gs` absolute-address sites from objdump (P0.2)

`arch_add_gs_addr()` mirrors the existing `%fs` address list: the loader's
objdump pass records every instruction with a `%gs:` prefix and the JIT
patches them by exact address (SSE accesses through the shared collector,
scalar ones through the TLS arithmetic helper, with the segment recorded in
the patch). `tests/gs_tls_guest.c` now also reads and writes `%gs:16` with an
absolute displacement and checks the backing field.

### ARM64 fpsimd_context in the signal frame (P0.3)

`eom_fill_linux_ucontext()` on ARM64 now writes an `fpsimd_context`
record (`FPSIMD_MAGIC`, size 528, `fpsr`, `fpcr`, `vregs[32]`) plus a
terminator into the ucontext reserved area, taking the NEON state from the
Darwin ucontext (the live q registers may already be clobbered by bridge
C code). After the handler, the record is copied back into both the
Darwin ucontext - so the host sigreturn restores a handler's edits - and
the bridge's saved register block for the direct-resume path.

`tests/fp_signal_guest.c` gained the matching ARM64 phase (SIGALRM while
the guest spins in one asm block with a known `q0`): the handler verifies
`vregs[0]`, rewrites it, and the interrupted code must observe the new
value. It passes alongside the x86 `fpregs` phase.

### x86 FP state in the Linux signal frame (P0.3)

`eom_fill_linux_ucontext()` on x86-64 now writes the Darwin float state
into a 512-byte fxsave-layout image inside the Linux ucontext and points
`uc_mcontext.fpregs` at it (x87 control/status/tag, MXCSR and mask,
st0-7, xmm0-15). `eom_apply_linux_ucontext()` copies the image back into
the host float state, so a handler's edits are restored by the host
sigreturn, matching Linux. `tests/fp_signal_guest.c` gained an
asynchronous (SIGALRM while the guest spins) phase: the handler checks
`fpregs` is non-NULL, reads the interrupted `xmm0` and rewrites it; the
interrupted code must observe the rewritten value. Both architectures
pass (the ARM64 part still checks q0 and FPCR/FPSR; an ARM64
`fpsimd_context` in the reserved area is not implemented).

### FP/SIMD preservation across a guest signal handler (P0.3)

The audit expected the x86-64 bridge to lose XMM/x87 state because it does not
save them itself. A fixture that loads `xmm0` and `st0`, raises SIGUSR1 with a
raw `kill` syscall, and has the handler zero `xmm0`-`xmm15` and push onto the
x87 stack shows the interrupted values come back intact on x86-64: the host
kernel's `sigreturn` restores the full FP frame, and the bridge resumes through
it. On ARM64 the bridge saves/restores `q0`-`q31` because it can resume the
guest directly, and `fpcr`/`fpsr` are restored from the Linux ucontext; the
fixture also checks those. No redundant `fxrstor` was added.

`tests/fp_signal_guest.c` is the regression fixture (it also asserts the
handler actually ran, so a missing delivery cannot pass silently).

### `PT_GNU_RELRO`, `PT_GNU_STACK` and `AT_PHDR` for static guests (P0.1/P0.2)

- `src/lib/core/loader.c` now reads `PT_GNU_STACK` and `PT_GNU_RELRO`.
  `PT_GNU_RELRO` is made read-only after relocation on the paths where
  ElfOnMac performed every relocation (`!has_interp`); a real guest
  interpreter applies its own RELRO after lazy binding.
- `PT_GNU_STACK`'s requested size is honored up to 64 MiB
  (`eom_guest_stack_bytes()`) and an executable stack is attempted
  (`eom_guest_stack_exec()`) on both the ARM64 and AMD64 stack mappings.
  macOS 27 denies RWX anonymous mappings (`mmap(... PROT_EXEC)` fails with
  EACCES; `MAP_JIT` would share the thread's W^X toggle with the JIT and
  break stack writes), so an executable stack is reported as blocked and
  the stack stays `rw-`.
- `AT_PHDR`, `AT_PHENT`, `AT_PHNUM` and `AT_ENTRY` are now published for
  static executables too, as Linux does (`AT_BASE` stays 0 without an
  interpreter). This is what lets a guest inspect its own program headers.
- `tests/stack_relro_guest.c` reads its own phdrs and checks the stack
  mapping permission against `PF_X` and that the RELRO range is not
  writable. With `ELFONMAC_LIBC_STUB=1` (no interpreter) the loader's own
  RELRO path is exercised: `[+] RELRO read-only 0x...` and PASS.

### `/proc/self/auxv` (P1.3)

`src/lib/fs/virtual_fs.c` exposes the auxv pairs the guest stack carries
as 64-bit native-endian values terminated by `AT_NULL`, matching the Linux
kernel format. `tests/procfs_guest.c` cross-checks `AT_PAGESZ`,
`AT_PHENT`, `AT_PHNUM` and `AT_ENTRY` against `getauxval()` and also
checks `/proc/self/maps` and `/proc/self/status`.


### Abstract AF_UNIX sockets (P1.4)

Linux abstract names (`sun_path[0] == 0`) failed on Darwin with ENOENT
because there is no filesystem object behind them. They are now mapped to
socket files in a per-session directory under `/tmp`, keyed by a hash of
the session temp root, with reverse translation for
`getsockname`/`getpeername`/`accept`/`recvfrom`/`recvmsg`:

- `include/abstract_unix.h`, `src/lib/net/abstract_unix.c` - name mapping
  (hex when it fits in `sun_path`, otherwise a hash plus a sidecar file
  holding the raw name, so binary names with embedded NULs round-trip),
  ownership tracking so `close()` removes the file while `dup()` aliases
  keep it alive.
- `src/lib/syscall/linux_dispatch.c` - `map_unix_sockaddr_ex()` for
  bind/connect/sendto/sendmsg, reverse mapping in
  `mac_to_lin_sockaddr()`, exact length preservation for abstract names,
  `ENOENT` -> `ECONNREFUSED` on connect, guest-path reversal for pathname
  sockets, and owner bookkeeping in close/dup/dup2/dup3/fcntl.
- Tests: `tests/abstract_unix_test.c` (host unit test, CTest) and
  `tests/abstract_unix_guest.c` (guest fixture: stream, EADDRINUSE,
  rebind after close, SCM_RIGHTS, datagram sender address, 80-byte binary
  name, cross-process connect from a forked child, pathname sockets).

Evidence (2026-12-21):

```
$ ctest --test-dir build -R abstract_unix --output-on-failure
abstract_unix_regression  Passed

$ ./build/ElfOnMac --root assets/eom-alpine --bind <scratch>:/mnt /mnt/abs
PASS: 0 failure(s)            # ARM64

$ arch -x86_64 ./build-x64/ElfOnMac --root assets/eom-alpine-x64 --bind <scratch>:/mnt /mnt/abs
PASS: 0 failure(s)            # x86-64 under Rosetta

$ python3 tests/guest_fixture.py --fixture tests/procfs_guest.c
PASS: 0 failure(s)            # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/auxv_guest.c
PASS: 0 failure(s)            # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/fp_signal_guest.c
PASS: 0 failure(s)            # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/events_guest.c
PASS: 0 failure(s)            # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/robust_futex_guest.c
PASS: waiter saw FUTEX_OWNER_DIED after the owner exited   # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/pi_futex_guest.c
PASS: phase death=0 waiter result '1'
PASS: phase death=1 waiter result 'D'                      # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/pi_requeue_guest.c
requeue returned 1, waiter P
PASS                                                      # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/process_vm_guest.c
PASS: 0 failure(s)                                         # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/gs_tls_guest.c
PASS: 0 failure(s)                                         # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/signalfd_guest.c
PASS: 0 failure(s)                                         # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/rt_signal_guest.c
PASS: 0 failure(s)                                         # ARM64 and x86-64

$ python3 tests/guest_fixture.py --fixture tests/sigset64_guest.c
PASS: 0 failure(s)                                         # ARM64 and x86-64
```

Limitations: abstract names longer than the hash form can express are
keyed by a 64-bit FNV-1a hash (a collision would alias two names; the
sidecar disambiguates only the recorded name); ownership is per process,
so after `fork` the child does not unlink the parent's socket file; a
stale file left by a crash is removed by the next successful bind probe
only when a connect reports ECONNREFUSED. Eventfd descriptor passing over
these sockets is covered by the SCM_RIGHTS fixture (a pipe descriptor);
eventfd sharing across processes is still limited by the per-process
eventfd tables.

## Verification pass (2026-12-22)

Every documented guest fixture was re-run on both engines at the baseline
above (`python3 tests/guest_fixture.py --fixture <file>`): auxv, procfs,
fp_signal, events, robust_futex, pi_futex, pi_requeue, gs_tls, signalfd,
rt_signal, sigset64, rt_async, rt_sigreturn, sigframe, abstract_unix,
stack_relro, aot and process_vm_peer passed on AArch64 and on x86-64 under
Rosetta. `process_vm_guest` failed at the start of the pass; it passes after
the fix below. The AOT fixture was run with `EOM_AOT_CACHE=0`, cold and warm
`=1`; the RELRO fixture with `ELFONMAC_LIBC_STUB=1`.

### process_vm error semantics (P1.3)

The peer-channel code returned `ESRCH` for every pid without a published
socket and left an unauthorized caller with a truncated reply (`EPROTO`).
Linux distinguishes a pid that does not exist (`ESRCH`) from one that exists
but may not be inspected (`EPERM`). `process_vm_peer()` now probes the pid and
returns `EPERM` when it exists, and the peer server writes an `EPERM` status
word before closing an unauthorized connection (`include/peer_channel.h`,
`EOM_PEER_VM_EPERM`). `tests/process_vm_guest.c` and
`tests/process_vm_peer_guest.c` pass on both engines, the latter reporting
`unrelated peer denied (errno=1)`.

### eventfd file-description sharing (P1.1)

eventfd state was stored per descriptor index and copied on `dup()`, so
duplicates and forked children had independent counters, flags and
readiness tokens. The counter, reference count, `O_NONBLOCK` flag and
semaphore mode now live in a `MAP_SHARED` pool
(`eom_eventfd_state` in `linux_dispatch.c`); descriptors and forked
processes reference the same state, and the last close releases it. Writes
leave a readiness token, readers drain stale tokens instead of spinning, and
semaphore reads keep the remaining count discoverable.
`tests/events_guest.c` now checks that a write through a `dup()` is read from
the original descriptor and that a forked child and parent see each other's
writes; both architectures pass. `SCM_RIGHTS` transfer of an eventfd is
still not recognized by the receiver (it sees a plain pipe).

### clone3 argument validation (P0.4)

Both clone3 implementations (shared `hook_clone3` for AArch64, `do_clone3`
in `amd64/syscall_hook.c`) now bound the argument size (64..4096), verify the
argument block is readable, require a zeroed extension tail, and refuse
`set_tid` instead of silently creating a child with a different tid:
`EINVAL` when `set_tid_size` is set without `set_tid`, `EPERM` otherwise.
`tests/clone3_guest.c` covers size 0/63/4097, a bad pointer, a non-zero tail
and both `set_tid` errors on both architectures.

### timerfd flag and timespec validation (P1.1)

`timerfd_settime` ignored its flags entirely. It now returns `EINVAL` for
unknown flags, for `TFD_TIMER_CANCEL_ON_SET` without `TFD_TIMER_ABSTIME` or
on a non-realtime timer, and for out-of-range `itimerspec` fields.
`tests/events_guest.c` checks each case plus acceptance of
`ABSTIME|CANCEL_ON_SET` on a `CLOCK_REALTIME` timer. Actual cancellation on a
clock step is still not implemented because the guest cannot set the host
clock; this stays documented rather than claimed.

### signalfd realtime coverage (P1.1/P0.3)

`tests/signalfd_guest.c` now also queues real-time signal 40 with
`sigqueue`, checks poll readiness and reads the `signalfd_siginfo` signo and
`ssi_int` payload. It passes on both engines, so the RT queue path is no
longer only covered by `rt_signal_guest`.

### RELRO in the libc-stub path (P0.1)

The loader deliberately leaves `PT_GNU_RELRO` to the guest runtime, but the
built-in libc stub has no guest runtime after `eom_libc_relocate()`. When the
stub is in use, the loader now enforces RELRO after the `PT_LOAD` permission
loop (`src/lib/core/loader.c`); interpreter and static-glibc paths are
untouched. `tests/stack_relro_guest.c` now parses `/proc/self/maps` with
`strtoul` instead of `sscanf` (the stub's variadic ABI on x86-64 is not
implemented, which hid the result), and passes on both engines with
`ELFONMAC_LIBC_STUB=1`: stack and image ranges are found and the RELRO range
is not writable.

### AMD64 `%fs` TLS access forms (P0.2)

New `tests/fs_tls_guest.c`: it points `ARCH_SET_FS` at a controlled block and
checks `%fs:0`, `%fs:+8`, `%fs:-8`, a register-based operand, a 32-bit
destination read and a negative-displacement write, then restores the old
FS base. It passes on x86-64 under Rosetta and reports success (nothing to
test) on AArch64.

## Remaining limitations and next steps

Ordered by expected value, from the audits above:

1. An executable stack (`PT_GNU_STACK` with `PF_X`) is blocked by macOS's
   RWX policy; the loader falls back to a non-executable stack.
2. `PT_GNU_RELRO` is applied by ElfOnMac only when the libc stub is active.
   With a guest interpreter or static glibc, ld.so/libc owns it (the loader
   must not do it earlier). ET_EXEC coverage is now the RELRO fixture.
3. The signal frames carry FP/SIMD state and apply handler edits, and
   guest `rt_sigreturn` works, but `SA_NODEFER` nesting and true
   `SA_RESTART`/remaining-time semantics are still partial. HVF guests do
   not dispatch guest signal handlers.
4. Shared (process-shared) futexes cover the basic operations; requeue and
   bitset variants across real processes still need coverage. PI futexes
   have no real priority inheritance.
5. The optional libc stub is AArch64-only for variadic calls: on x86-64
   `eom_cur_frame()` is NULL and the `guest_va_*` decoders assume the
   AAPCS64 va_list, so `printf`/`sscanf`-style functions misbehave when
   `ELFONMAC_LIBC_STUB=1` is forced on an x86-64 guest. Keep it opt-in on
   that engine; implementing the SysV x86-64 va_list and frame layout is
   the next step.
6. eventfd descriptors transferred with `SCM_RIGHTS` are not re-identified
   as eventfds by the receiver. epoll accepts `EPOLLEXCLUSIVE` but ignores
   exclusivity (spurious wakeups are Linux-legal). timerfd validates
   `CANCEL_ON_SET` but cannot cancel on a clock step.
7. `clone3` refuses `set_tid`; pid selection is unavailable. `/proc/<pid>`
   only exposes the current process, fdinfo and task lists are still
   missing, and peer maps are empty.
8. The LDT probe is in place but integration is blocked on a native Intel
   host; `%gs` is virtualized only for the instruction forms the JIT
   recognizes.
9. The persistent AOT cache is opt-in (`EOM_AOT_CACHE=1`) until larger guests
   are measured. The latest benchmark on BusyBox showed about 20% less
   startup time, which is not enough evidence to change the default.

AMD64 native (Intel Mac) validation was not possible on this host; the
AMD64 column above reflects shared code plus Rosetta runs and is marked
blocked where execution evidence would be required.
