# Native syscall traps

## Implemented behavior

- AMD64: direct JIT jumps are preferred. A decoded `mov eax, imm32; syscall`
  sequence uses an `E9 rel32` at the MOV, with the original MOV replayed in the
  trampoline prefix. An alternate entry directly at the syscall still uses
  `INT3 + NOP`. Otherwise a complete register CMP/TEST or NOP after the syscall
  may be moved into the trampoline to make room for the five-byte jump.
  Known incoming branches, overlapping fixups, range boundaries and an
  out-of-range trampoline force a trap-only fallback. Indirect entries into
  a displaced tail cannot be ruled out for arbitrary ELF code.
- Set `ELFONMAC_DIRECT_PATCH=0` or `ELFONMAC_SYSCALL_TRAP=int3` to force
  the original syscall trap path for comparison and compatibility.
- Experimental AMD64: `ELFONMAC_SYSCALL_TRAP=ud2` selects
  `SYSCALL -> UD2 (0f 0b)` and routes synchronous SIGILL events at registered
  sites. It takes precedence over the direct fast path.
  The runtime reserves SIGILL as well as SIGTRAP in this mode; unrelated
  SIGILL events are handed to the previously installed host handler.
- Native ARM64: retain the direct-branch trampoline and x18/TLS rewriting.
  Retry the correct instruction-specific trampoline instead of treating a
  TLS/x18 operation as a syscall.
- HVF: unchanged; exits are handled by the vCPU owner.

The INT3 PC is the byte after the breakpoint, while UD2 and ARM64 BRK
report the faulting address. Never use a delayed signal's reported address
to skip a syscall: its argument registers may already have changed.
The normal recognized-trap path does not call stdio or getenv.

## External Mach exception supervisor (not implemented)

A future opt-in backend may use `SVC #0 -> BRK #0xe0` (0xd4201c00)
on ARM64 and INT3 or UD2 on AMD64. The XNU exception port must be
installed before publishing any trap sites. A supervisor should validate
task identity, exception flavor, PC, mapped image generation, and trap
opcode; reject unknown traps and forward the saved exception action.
Use a versioned shared-memory site registry with an explicit lifetime,
including unmap, fork, exec and dynamic module registration. Avoid task
port acquisition by arbitrary PID; use a cooperative parent/child
bootstrap. Test Apple's Mach IPC restrictions, Rosetta, debugger
coexistence and supervisor death before enabling it.

Initially the supervisor should only resolve the trap and redirect the
guest thread to its existing local trampoline. A second phase can broker
filesystem/network operations through RPC; thread-local operations and
guest VM changes must retain correct per-task semantics. HVF exit capture
must stay on the vCPU owner and must not be routed through native traps.

Known limitations: the current registry has a fixed capacity and no
mapping-generation invalidation; guest signal delivery is incomplete;
the experimental UD2 backend requires real macOS/Rosetta tests, and
BRK execution is not enabled on ARM64. The portable regression covers PC
normalization and table lookup, not actual Mach or signal delivery.
