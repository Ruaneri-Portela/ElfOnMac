# ELF process startup and ABI

**English** · [Português (BR)](PROCESS_STARTUP.pt-BR.md) · [Documentation](README.md)

This page documents the existing native ELF64 loader. For the experimental static i386/PPC32/PPC64 path, see [Engines](ENGINES.md): ELF class, endianness, stack and syscall ABI are guest-specific. The new path does not implement all services described below.

This is an implementation map, not a claim of Linux ABI conformance. The loader's acceptance checks and regression expectations are described below.

## 1. Load and link

1. Parse public root/bind and libc fallback options.
2. Resolve the entry path; validate ELF64 little-endian header, matching machine, program headers, file ranges and bounded load span.
3. Map PT_LOAD, initialize BSS, apply bias and select the guest runtime. ARM64 can enter a matching Linux PT_INTERP; Intel uses limited shims/fallback rather than a general Linux interpreter.
4. Apply supported relocations, patch executable instruction sites and set memory protections. Legacy non-PIE pointer fixups are best-effort; IFUNC/TLS in the minimal linker are not supported.
5. Construct initial stack/TLS and enter native guest code.

## 2. Stack and auxiliary vector

Linux ELF64 entry stack (low to high):

```text
argc | argv pointers | NULL | envp pointers | NULL | auxv key/value pairs | AT_NULL
```

Stack alignment is 16 bytes. Intel's `src/lib/eom/core/stack.c` constructs the initial vectors with checked sizes, an 8 MiB guest stack and a guard page; it copies the actual argv/envp and provides AT_RANDOM, AT_EXECFN, page size, program headers, entry and virtual IDs. ARM64 has an assembly entry path with a guest stack and auxv prepared by main. Both obtain AT_RANDOM from arc4random_buf. Guest-reported page size is not the same as Darwin mapping granularity. CPU capabilities and all auxv entries are not yet fully validated.

## 3. Syscall conventions

| | Linux x86-64 | Linux AArch64 |
| --- | --- | --- |
| Number | RAX | x8 |
| Arguments | RDI, RSI, RDX, R10, R8, R9 | x0–x5 |
| Result | RAX | x0 |
| Resume | syscall+2 or displaced tail | svc+4 |

Linux x86 syscall normally clobbers RCX/R11; the translator currently aims to preserve guest state except the return register, not emulate every hardware side effect. Host C ABI uses RCX for its fourth x86 argument and x0–x7 on ARM64. The emitted frames, TLS switch and ABI adapter mediate the difference.

## 4. Lifecycle

- `clone`: ARM64 thread creation uses real pthreads and virtual TIDs; x86 threads remain experimental. Parent/child TID writes and clear-on-exit use 32-bit words.
- `execve`: bounded argv/envp, ELF machine check, shebang resolution, root/bind and credential transport. The internal loader re-entry is not a public ABI.
- `exit` / `exit_group`: thread and process paths are distinct; full main-thread exit semantics still require native coverage.
- Signals: Linux numbering and wait statuses translated; real-time signals, nested handlers, full Linux sigreturn/context and alt-stack behaviour remain incomplete.
- Memory: registry-based mapping checks and bounded allocator; moving/growing mremap and differing page-granularity cases are incomplete.

## 5. Validation gates

Use [Testing](TESTING.md) for portable regressions, malformed ELF rejection, real libc fallback fixtures, root/bind and smoke tests. Require both native architecture jobs and relevant application regressions before labeling a feature fully validated. See [Compatibility](COMPATIBILITY.md).
