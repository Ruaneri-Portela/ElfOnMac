# Native syscall patches

The AMD64 backend rewrites every syscall site with a direct jump: there is
no INT3/UD2 trap fallback and no signal round trip per syscall.  INT3 is
kept only for TLS fixups that have no safe direct window.

## AMD64

Every `0F 05` site is redirected with a five-byte `E9 rel32` into a JIT
trampoline. The trampoline saves all GPRs, RFLAGS and the FP state, switches
to a per-thread hook stack, calls the C dispatcher, and restores the guest
state (RAX carries the result).

Three placements are tried, in order:

1. **Tail relocation** - a jump at the syscall, moving the following bytes
   into the trampoline. Simple instructions are replayed; a `ret` ends the
   replay; an unconditional direct jump is not replayed and the trampoline
   resumes at its target.
2. **MOV prefix** - a complete `mov eax, imm32` before the syscall is
   replayed in the trampoline and the jump is placed on the MOV. The
   two syscall bytes become NOPs.
3. **Backward steal** - whole instructions before the site are replayed in
   the JIT and the jump is placed on the first stolen instruction. The
   window is made of decoded instruction boundaries, never contains an
   unconditional jump, and never crosses an already patched region or a
   real branch target. RIP-relative operands and conditional jumps are
   retargeted to the JIT copy.

The same window mechanism handles `%fs`/`%gs` TLS accesses, including the
SSE spill/restore path.  A TLS access with no safe window (and no safe tail
after the instruction) still uses a registered INT3 site; it is never used
for a syscall.

A branch target that is not a decoded instruction boundary is treated as a
raw-byte-scan false positive when the linear scan is available; without it
(e.g. an AOT metadata hit) the conservative raw target list is used.

If no placement is possible for a syscall the loader aborts with a
diagnostic instead of installing a trap.

The former INT3/SIGTRAP and UD2/SIGILL syscall dispatch backends and their
environment switches have been removed. The AOT discovery schema has been
bumped so stale prefix metadata cannot be reused.

Legacy FS/GS instruction rewriting still has its own breakpoint registry;
it never receives syscall sites. Hardware watchpoints, ordinary guest
signals, and unsupported instruction diagnostics are not syscall backends.

## ARM64

Native ARM64 keeps the direct-branch trampoline and the x18/TLS rewriting:
an instruction that is really a TLS/x18 operation is retried with the
correct instruction-specific trampoline instead of being treated as a
syscall.

## HVF

HVF is unchanged; guest exits are handled by the vCPU owner.

The current AMD64 policy deliberately rejects binaries with unsupported
rewrite layouts instead of executing a Linux syscall on Darwin or
falling back to an exception. Real macOS Intel and Rosetta execution
must be validated; direct-only interception does not imply full binary
compatibility.
