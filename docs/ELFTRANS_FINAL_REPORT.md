# elftrans parity - final report

**Historical comparison.** For current backend support and scope, use [Engines](ENGINES.md) and [Compatibility](COMPATIBILITY.md). The evidence below belongs to the recorded baseline.

Detailed per-capability status and evidence live in `docs/ELFTRANS_PARITY.md`;
this file summarizes the work, the measurements and what remains.

## Scope and reference

- Target: ElfOnMac `main`, started at `a6f06c3` plus user WIP.
- Reference: PureDarwin `src/Tools/elftrans` (inspected snapshot `b22221f`;
  upstream tip on 2026-12-22 was `625c27b`). No elftrans code was copied:
  everything was written against the Linux ABI, so ElfOnMac stays MIT.
- Host: Apple M4 Pro, macOS 27.3.x, Apple clang 21. Rootfs: Alpine 3.25
  (musl), AArch64 native and x86-64 under Rosetta.

## Implemented and verified

- Loader/procfs: RELRO in the libc-stub path, stack policy, static-guest
  auxv, `/proc/self/auxv`, `fdinfo`, task list.
- Signals: 64-bit `rt_sigprocmask`, RT queue and SIGEMT delivery, RT
  `signalfd`, `SA_NODEFER` nesting, `SA_RESTART` restart for
  read/recvfrom/futex, Linux handler-mask reconstruction, FP/SIMD frames,
  `rt_sigreturn` edits.
- Futex: process-shared broker with requeue, bitsets and `WAKE_OP`; PI lock
  state emulation; robust-list owner death.
- Events/IPC: eventfd as a shared FIFO-backed description (dup/fork/
  `SCM_RIGHTS`), EPOLLEXCLUSIVE ownership, timerfd `CANCEL_ON_SET`.
- Peer services: `process_vm_*`, peer `maps/smaps/status/stat/statm/task`,
  per-task stat/status, fdinfo; abstract AF_UNIX sockets.
- libc stub: SysV and AAPCS64 `va_list`, AMD64 frame with XMM0-7, `printf`/
  `snprintf`/`sscanf`/`_chk` paths.
- AMD64: `%fs`/`%gs` TLS forms, LDT probe (Intel blocked), AOT cache.
- HVF: RT signals, `sigaltstack`, `rt_sigqueueinfo` sigval, `setitimer`,
  thread join, sequential create/join, fork.

## Supported matrix

- `ctest --test-dir build`: 81 tests, 100% passed, one skipped
  (`glx_native_regression`, no GLX context here).
- Guest sweep on AArch64 and x86-64: 54/54 passed.
- HVF signal fixture: default/restart/alarm pass; `eintr` is flaky
  (2 passes / 3 hangs in a 5-run sample).
- Benchmarks: `python3 tests/bench.py` (startup AOT off/cold/warm, syscalls,
  TLS, futex, dlopen, exec), recorded in the parity document.

## Remaining limitations

1. PI futex priority is host-blocked: Darwin accepts
   `PTHREAD_PRIO_INHERIT` but does not boost the owner (BACKGROUND 9 with a
   USER_INTERACTIVE waiter), and `__ulock` has no PI op. Visible lock state
   is emulated and tested.
2. HVF `eintr`/`SA_RESTART` is racy (residual thread-list/ctid wake race).
3. HVF is static-guest only (`--bind` rejected); `rt_sigtimedwait` and
   sigframe edits lack HVF fixtures.
4. Cross-process EPOLLEXCLUSIVE ownership is shared, but a blocked
   non-owner is not woken when ownership moves; it takes over on its next
   call.

## Reproduction

```
cmake --build build -j8
ctest --test-dir build --output-on-failure
python3 tests/bench.py
zig cc -target aarch64-linux-musl -static -O1 -o /tmp/hvf_signal_guest \
    tests/hvf_signal_guest.c
./build/eom --backend hvf /tmp/hvf_signal_guest
```
