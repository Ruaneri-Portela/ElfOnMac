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

The portable `hvf_memory_regression` test checks address bounds, permissions, allocation, zeroing, heap growth and unmapping. Mapping changes return through an EL1 TLB invalidation sequence. Executable mappings and MAP_FIXED are not supported. Private data-only file mappings use bounded snapshots, zero-fill the final partial page and reject whole pages past EOF; they do not implement coherent shared mappings or SIGBUS. Hardware testing is still required.

A 256-entry descriptor table owns duplicates of the inherited standard streams and its own pipes. Host descriptors always use close-on-exec. It reuses the common host pipe helper, Linux errno translator and simple clock/scheduler handlers; native handlers that depend on guest TLS or virtual process state are not called directly. The portable descriptor regression checks nonblocking pipes, duplication, EOF and cleanup.

The portable image loader lives in `image.c`, validates program headers and entry ranges before committing page permissions, and rebases ET_DYN at an aligned guest address. AT_ENTRY and AT_PHDR are guest addresses. PT_INTERP is now parsed and an ET_DYN interpreter can be loaded from EOM_HVF_ROOT. The initial PC points to the interpreter, while AT_ENTRY/AT_PHDR describe the main executable and AT_BASE describes the interpreter bias. Nested interpreters are rejected. No host-side dynamic symbol resolution or relocation is performed. Static PIE startup is responsible for self-relocation. The `hvf_image_regression` test covers ET_EXEC, ET_DYN and interpreter placement and rejection of nested interpreters.

Set `EOM_HVF_ROOT=/path/to/rootfs` to enable the initial read-only filesystem adapter. It supports rooted `openat` (absolute or AT_FDCWD), `pread64`, `lseek` and `fstat` for virtual descriptors. The root is opt-in; paths never fall back to the host CWD. Symlinks, `..`, nonregular files, write opens and arbitrary directory-relative opens are rejected. This is not the existing full EOM VFS, nor a security sandbox; use trusted root trees and guests only. The portable `hvf_filesystem_regression` checks reads and rejection of traversal and symlinks.

This is interpreter bootstrap support, not verified glibc/musl compatibility. The restricted filesystem rejects symlinks, and shared-library mmap, full RELRO and process initialization remain incomplete. Heap placement after both images is an experimental simplification.

Guest FD_CLOEXEC is tracked independently from host close-on-exec, including rooted openat. F_DUPFD and F_DUPFD_CLOEXEC allocate guest slots; F_GETFL/F_SETFL reuse common translation. Vectored I/O validates guest ranges. lseek supports SEEK_SET/CUR/END only. Hardware validation remains pending.

Private file mmap accepts a virtual descriptor and page-aligned offset, and never writes back to the file. Regression coverage checks contents, zero-fill, isolation of changes, and rejection of unsupported ranges/protections.

The limited HVF ppoll implementation uses virtual descriptors and monotonic deadlines. It handles negative fd entries, POLLNVAL for invalid descriptors, and common readiness bits; guest signal masks and POLLRDHUP are not implemented. Root directory opens now use independent open descriptions and respect nonblocking flags.
