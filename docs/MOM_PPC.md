# MOM CPU backend matrix and PPC32 seed

| Host | Native | FEX | Unicorn |
| --- | --- | --- | --- |
| arm64 | arm64 | i386, x86_64 | i386, PPC32 / PPC64 big-endian |
| x86_64 | x86_64 | unavailable | i386, PPC32 / PPC64 big-endian |

Configure each build with a matching Unicorn 2 SDK:
`cmake -S . -B build-arm64 -DCMAKE_OSX_ARCHITECTURES=arm64 -DMOM_UNICORN_ROOT=/opt/homebrew/opt/unicorn`
or
`cmake -S . -B build-x86_64 -DCMAKE_OSX_ARCHITECTURES=x86_64 -DMOM_UNICORN_ROOT=/path/to/x86_64/unicorn`.
Build `mom_cli`, then use `mom run --engine unicorn --cpu i386 <image>`
or `mom run --engine unicorn --cpu ppc <image>` / `--cpu ppc64`. Rosetta i386 remains an
optional legacy route. FEX adapters are only built for ARM64.

PPC seed (PPC32 and low-address PPC64): thin and universal PPC32 inspection, big-endian Mach-O metadata,
LC_UNIXTHREAD entry, rebased 32-bit window, big-endian argv stack, Unicorn
CPU execution and selected BSD syscalls. Darwin PPC success resumes at
sc+8 and failure at sc+4; see XNU xnu-1228.15.4 bsd/dev/ppc/systemcalls.c.
Unsupported syscalls return ENOSYS. Mach services are unsupported.
PPC64 currently shares the low 4 GiB guest window and is limited to images below the reserved stack; general 64-bit address layouts and real apps remain unimplemented. Unicorn 2.1.4 contains a PPC64 implementation despite its header marking the mode unsupported: the runtime test is the gate. No PPC dylib linking, PPC relocations/import trampolines, commpage,
threading, TLS, framework or GUI compatibility yet. Dynamic images fail
explicitly. The per-instruction hook is a correctness-first implementation,
not a performance claim. This is not a sandbox.

Tests: `ctest --test-dir build-arm64 -R 'mom_ppc|mom_engine|mom_macho' --output-on-failure`.
The generated PPC fixture checks inspection, output, syscall success/error
branch behavior, and process exit. Run on both host architectures before
claiming execution support.
