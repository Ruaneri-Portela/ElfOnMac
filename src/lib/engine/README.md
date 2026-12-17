# Execution engines

- `native/arm64/`: ARM64 instruction rewriting, TLS and syscall trampolines.
- `native/amd64/`: x86-64 instruction rewriting and JIT trampolines.
- `hvf/arm64/`: experimental hardware-assisted execution and exception interception.

ELF loading and shared Linux ABI code remain separate from the engine-specific code.
