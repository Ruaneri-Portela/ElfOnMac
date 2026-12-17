# Experimental ARM64 HVF engine

Run on an Apple Silicon Mac with hardware virtualization enabled:

```sh
cmake -S . -B build -DEOM_ENABLE_HVF=ON
cmake --build build
./build/ElfOnMac --backend=hvf /path/to/static-arm64.elf
python3 tests/hvf_smoke.py build/ElfOnMac
```

The default engine is unchanged. The HVF runner accepts static little-endian ET_EXEC images within a bounded 64 MiB identity-mapped address space, with non-overlapping RX/RW ELF pages. It builds a Linux-style initial stack with arguments (no inherited environment), runs EL0 on a single vCPU, and forwards SVC through an EL1 vector and HVC. It handles isolated descriptor read/write/readv/writev/lseek/close/dup/dup3/pipe2 and selected fcntl commands, clock_gettime/clock_getres (IDs 0–4), sched_yield, getrandom, getpid/gettid and exit/exit_group; and bounded anonymous data-only mmap, munmap, mprotect and brk; other syscall numbers return Linux ENOSYS. It does not patch guest code. Unsupported exceptions terminate the runner.

This is an experimental proof of the trap mechanism, not a compatible replacement for the native engine and not a security sandbox. Dynamic linking, VFS/openat and descriptor inheritance across exec and pointer-taking fcntl commands, general shared syscall dispatch, full memory syscall semantics, TLS system-instruction traps, threads, signals and process lifecycle are not integrated. The common stack builder is reused, with its pointer values rebased into guest memory. The stage-1 tables restrict EL0 permissions; the stage-2 RAM mapping is broad. Hardware runtime testing is required before claiming support. Do not use untrusted guests.

API reference: https://developer.apple.com/documentation/hypervisor
Design reference (independent implementation): https://github.com/sysprog21/elfuse/blob/main/docs/internals.md

The portable `hvf_memory_regression` test checks address bounds, permissions, allocation, zeroing, heap growth and unmapping. Mapping changes return through an EL1 TLB invalidation sequence. Executable mappings, file-backed mmap and MAP_FIXED are not supported. Hardware testing is still required.

A 256-entry descriptor table owns duplicates of the inherited standard streams and its own pipes. Host descriptors always use close-on-exec. It reuses the common host pipe helper, Linux errno translator and simple clock/scheduler handlers; native handlers that depend on guest TLS or virtual process state are not called directly. The portable descriptor regression checks nonblocking pipes, duplication, EOF and cleanup.

Guest FD_CLOEXEC is tracked independently from host close-on-exec; F_DUPFD and F_DUPFD_CLOEXEC allocate guest table slots, while F_GETFL/F_SETFL reuse the common translation. Vectored I/O checks all guest address ranges before calling the host. lseek supports SEEK_SET/CUR/END only. The hardware integration fixture exercises these operations; native hardware execution is not yet verified by this change.
