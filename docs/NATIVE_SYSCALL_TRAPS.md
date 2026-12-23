# Native syscall interception

## AMD64: direct trampolines only

Every discovered Linux `syscall` site must be rewritten to an `E9 rel32`
branch to a generated trampoline. The JIT first attempts a validated
post-syscall instruction window, replaying complete position-independent
instructions, and then a validated pre-syscall prefix. A known branch
into the overwritten window, overlapping fixup, missing executable bytes,
or unreachable trampoline rejects that candidate. If neither window works,
loading terminates with the image offset and a diagnostic. Arbitrary
indirect entries into displaced instructions cannot be proven safe by
static scanning alone.

The former INT3/SIGTRAP and UD2/SIGILL syscall dispatch backends and their
environment switches have been removed. The AOT discovery schema has been
bumped so stale prefix metadata cannot be reused.

Legacy FS/GS instruction rewriting still has its own breakpoint registry;
it never receives syscall sites. Hardware watchpoints, ordinary guest
signals, and unsupported instruction diagnostics are not syscall backends.

## Other engines

- Native ARM64: unchanged direct-branch syscall trampolines and x18/TLS
  rewriting. Instruction-specific TLS recovery is separate.
- HVF: unchanged; guest exits are handled by the vCPU owner.

The current AMD64 policy deliberately rejects binaries with unsupported
rewrite layouts instead of executing a Linux syscall on Darwin or
falling back to an exception. Real macOS Intel and Rosetta execution
must be validated; direct-only interception does not imply full binary
compatibility.
