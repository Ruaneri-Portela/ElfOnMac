# Linux process startup → ElfOnMac

**English** · [Português (BR)](PROCESS_STARTUP.pt-BR.md)

Checklist of what the Linux kernel + libc do at process start, and where
ElfOnMac performs the equivalent translation. Applies to both guests;
architecture-specific rows are marked `x86-64` / `AArch64`.

## 1. ELF loading (`src/core/main.c`)

- [x] magic / class / machine (`EM_X86_64` or `EM_AARCH64`)
- [x] dispatcher: non-ELF `argv[1]` → `execv` to the macOS loader (dyld)
- [x] `PT_LOAD`: `mmap` with load bias, `pread` of `p_filesz`, BSS zeroing
- [x] entry point (`e_entry`) adjusted by the bias; `AT_PHDR` via `PT_PHDR`
- [x] `PROT_*` per `p_flags` (page-aligned `mprotect`)
- [x] relocations: `RELATIVE` / `IRELATIVE` (`PT_DYNAMIC`), `GLOB_DAT` /
      `JUMP_SLOT`; ARM64 `ET_EXEC` absolute-pointer fixups (best-effort,
      recoverable in the crash handler)
- [x] dynamic guests: `PT_INTERP` userland (`ld.so`/glibc) and emulated
      `chroot` on AArch64; `DT_NEEDED` shim libraries via
      `elf/dynload.c` (`ELFONMAC_LIB_PATH`)

## 2. Initial stack (`arch_enter` in `arch/*/syscall.c`)

Layout required by the ABI, low → high addresses:

```
argc | argv[0..argc-1] | NULL | envp[0..] | NULL | auxv[] | AT_NULL
```

- [x] `argc`/`argv` (x86-64: strings copied to the top of a fresh guest
      stack; AArch64: `run_linux_entry` hands `argc, argv` in `x0, x1`)
- [x] `envp`: real host environment is inherited where available;
      x86-64 synthesises `SHELL`, `HOME`, `USER`, `LOGNAME`, `PATH`,
      `TERM`, `PWD`, `LANG`, `PS1` so `linuxfs`/ash can read `$SHELL`
- [x] `auxv`: `AT_PHDR`, `AT_PHENT`, `AT_PHNUM`, `AT_PAGESZ` (real host
      page size / HWCAP on AArch64), `AT_BASE`, `AT_ENTRY`, `AT_NULL`
- [x] stack pointer 16-byte aligned
- [x] isolated guest stack (never the macOS stack)

## 3. Syscall ABI (`arch/amd64/syscall.c`, `arch/arm64/syscall.c` + `hooks.s`)

Linux x86-64: `RAX=nr`, args `RDI RSI RDX R10 R8 R9`, `syscall` clobbers
RCX/R11. Linux AArch64: `x8=nr`, args `x0..x5`, return in `x0`.
macOS C: args `RDI RSI RDX RCX R8 R9` (x86-64) / `x0..x7` (ARM64).

- [x] x86-64: direct patch `0F 05 → E9 rel32 → trampoline` when the
      overwritten tail contains whole instructions with no RIP-relative
      operands and no inward branches; the tail is copied into the
      trampoline and executed there before resuming at `site+5`
- [x] x86-64 fallback: `CC 90` (`int3`) + `SIGTRAP` redirect to a
      per-site JIT trampoline (tail unsafe); validates the `0xCC` byte
- [x] AArch64: `svc #0` → `B` to a per-site slot in a `MAP_JIT` region
- [x] trampolines save all guest registers + flags, switch to a host
      stack and host TLS, call the C hook, restore everything except the
      return register, and resume on the guest stack
      - x86-64: trampolines generated as bytes; per-thread host hook stack
      - AArch64: save frame staged on the guest stack, copied to the
        host thread's own 1 MiB JIT-stack slice
        (`eom_jit_stack_top()`, pthread-specific storage; cursor at
        `top-16` so nested entries descend instead of overwriting)
- [x] flag / errno / struct translation (`src/core/linux_syscalls.c`, `src/core/os.c`)
- [x] guest TLS: x86-64 `arch_prctl(ARCH_SET_FS)` → guest FS;
      AArch64 `TPIDR_EL0` per guest thread, swapped with the host TP
      (`g_host_tp`) around every hook; per-thread last-good guest TP
      (`g_thread_guest_tp_good`) as fallback when guest code observes
      host junk in TP

## 4. Heap / memory

- [x] `brk` over its own anonymous region (growth returns zeroed pages)
- [x] `mmap` / `mprotect` / `munmap` / `mremap` with Linux→macOS flag
      translation; real `mprotect` on AArch64
- [x] `AT_PAGESZ` matches the host page size
- [x] privileged `MRS` emulation on AArch64 (MIDR as generic Cortex-A53,
      CTR/DCZID/ISAR fields) so guests probing the CPU do not fault

## 5. Threads and signals

- [x] `clone` (`CLONE_VM|CLONE_THREAD`) → real host pthread re-entering
      the guest with the requested stack/TLS/registers; child resumes at
      `svc+4`/`syscall+2` with the return register zeroed; virtual tids
      (`gettid`), `CLONE_PARENT_SETTID` / `CLONE_CHILD_SETTID` /
      `CLONE_CHILD_CLEARTID`
- [x] `futex` WAIT/WAKE/REQUEUE (+ `_PRIVATE`/`_BITSET`): pthread
      mutex/cond buckets (`src/threads/threading.c`) on x86-64, real Darwin
      `__ulock_wait`/`__ulock_wake` on AArch64
- [x] `rt_sigaction`, `rt_sigprocmask`, `kill`, `nanosleep`; guest signal
      handlers run through the bridge in `src/core/linux_syscalls.c` with the
      interrupted guest TP restored afterwards
- [x] `exit` ends only the current guest thread (`pthread_exit`, after
      `CLONE_CHILD_CLEARTID` clearing + wake); `exit_group` ends the
      process
- [x] `SIGTRAP` is used only for the x86-64 JIT `int3` sites

## 6. Virtual FS (`src/fs/linuxfs.c`)

- [x] `/proc`: `cpuinfo`, `meminfo`, `stat`, `mounts`, `partitions`,
      `uptime`, `loadavg`, `version`, `osrelease`, `self/*` (incl.
      `exe → guest path inside the chroot`), `/proc/<pid>/*`,
      `/proc/<pid>/task/<tid>/*` (BusyBox `SHOW_THREADS`, `ps`, `top`)
- [x] `/sys`: `devices/system/cpu/online`, `kernel`, `devices`
- [x] `/dev`: `pts/N → ttys000`, `sdX → diskN`, `loopN → diskN`, `console`
- [x] virtual `stat`/`readlink`/`getdents64`/`chdir`/`openat`/`statfs`
- [x] `df`, `ps`, `top`, `fdisk` execute (AArch64 `ps`/`df <mount>` may
      fail gracefully — see README → Known limitations)

## 7. Next step: linked binaries (libc)

Mostly done on AArch64 (dynamic userland + chroot, see §1). Remaining:

- [ ] x86-64: `PT_INTERP` emulation of `/lib64/ld-linux-x86-64.so.2`
      (today the shim modules in `modules/` cover `libX11`/`libGL` only)
- [ ] full `JUMP_SLOT`/`GLOB_DAT` resolution for arbitrary guest libraries
- [ ] `__libc_start_main` shim (args, atexit, TLS, errno) for guests
      without their own libc startup

The ready base (syscalls, TLS, stack, virtual FS, JIT) is what makes
that libc layer possible without a VM.
