# Execution engines and architecture support

**English** · [Português (BR)](ENGINES.pt-BR.md) · [Documentation](README.md)

This is the canonical **engine-selection matrix** for ElfOnMac (EOM) and MachOnMac (MOM). See [Compatibility](COMPATIBILITY.md) for broader ABI coverage. A backend that can execute CPU instructions does not automatically support an application's operating-system ABI, dynamic libraries, graphics or threading.

## Host and guest matrix

| Runtime | Guest | ARM64 macOS host | x86-64 macOS host | Evidence |
| --- | --- | --- | --- | --- |
| EOM | Linux AArch64 ELF64 | Native; experimental HVF | — | Existing, partial |
| EOM | Linux x86-64 ELF64 | FEX; optional Rosetta route | Native | Existing, partial |
| EOM | Linux i386 ELF32 | Unicorn or FEX | Unicorn | New static ELF path; execution verification pending |
| EOM | Linux PPC32 ELF32 BE | Unicorn | Unicorn | New static ELF path; verification pending |
| EOM | Linux PPC64 ELF64 BE | Unicorn | Unicorn | New bounded static ELF path; verification pending |
| MOM | ARM64 Mach-O | Native | — | Existing, partial |
| MOM | x86-64 Mach-O | FEX or Rosetta | Native | Existing, partial |
| MOM | i386 Mach-O | FEX or Unicorn | Unicorn | FEX and Rosetta/Unicorn historically demonstrated; native-host Unicorn tests added |
| MOM | PPC32 Mach-O BE | Unicorn | Unicorn | New static path; verification pending |
| MOM | PPC64 Mach-O BE | Unicorn | Unicorn | New bounded static path; verification pending |

FEXCore-Darwin is ARM64-only. Unicorn is compiled against a matching SDK on each host architecture. The Rosetta route is optional; Unicorn does not require Rosetta. In MOM, the default auto route preserves the existing FEX i386 path on ARM64 and selects Unicorn for PPC or i386 on x86-64. EOM's new static path is selected explicitly with `--backend unicorn` or `--backend fex` for i386.

## Build

Install the regular dependencies in [Usage](USAGE.md) and Unicorn 2 (use a build containing X86 and PPC targets). Run the following on each matching macOS host:

```sh
brew install cmake capstone libx11 xorgproto unicorn
arch=$(uname -m)
uc=$(brew --prefix unicorn)
cmake -S . -B "build-$arch" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES="$arch" \
  -DMOM_UNICORN_ROOT="$uc" -DEOM_UNICORN_ROOT="$uc"
cmake --build "build-$arch" --parallel 4
```

For cross-compilation, use an SDK and dependencies for the target architecture, not the architecture of the shell. Build arm64 and x86_64 separately; the top-level CMake project does not build a universal slice in one invocation. Optional FEX adapters on ARM64 require the Darwin fork checkout and build:

```sh
cmake -S . -B build-arm64 \
  -DMOM_FEXCORE_ROOT=/path/to/FEX-darwin \
  -DMOM_FEXCORE_BUILD=/path/to/FEX-build
cmake --build build-arm64 --parallel 4
```

The FEX configuration builds both EOM and MOM adapters when their targets are present. The EOM adapter ABI changed to version 4: rebuild old adapters rather than mixing them with a new launcher.

## Execute

```sh
build-arm64/eom --backend fex ./linux-x86_64.elf
build-arm64/eom --backend fex ./linux-i386-static.elf
build-arm64/eom --backend unicorn ./linux-i386-static.elf
build-arm64/eom --backend unicorn ./linux-ppc-static.elf
build-arm64/eom --backend unicorn ./linux-ppc64-static.elf
build-arm64/mom run --engine fex --cpu x86_64 ./intel64
build-arm64/mom run --engine fex --cpu i386 ./legacy32
build-arm64/mom run --engine unicorn --cpu i386 ./legacy32
build-arm64/mom run --engine unicorn --cpu ppc ./powerpc-static
build-arm64/mom run --engine unicorn --cpu ppc64 ./powerpc64-static
```

Use `build-x86_64` for the native Intel build, omitting FEX commands. Inspect a PPC Mach-O with `mom inspect --cpu ppc` or `--cpu ppc64`; these selectors accept thin and universal images. The automatic Mach-O slice order is x86-64, host ISA, i386, PPC64, PPC32, then first available slice.

## Execution pipeline

**EOM, existing ELF64 route:** parse CLI/root/binds → load executable and optional interpreter → initialize process state and Linux stack/auxv/TLS → choose native rewriting or FEX → Linux syscall dispatch → Darwin services. HVF uses its separate vCPU runner.

**EOM, experimental static route:** select ELF32/ELF64 class and endianness → validate headers and PT_LOAD segments → reserve rebased window → copy segment data and zero BSS → build width/endian-correct stack → Unicorn i386/PPC or FEX i386 → marshal register-based Linux syscalls → return or exit. This route currently exposes only a bounded scalar, clock, uname and stdio/vector-I/O subset and does not implement normal EOM rootfs, dynamic linking, threading or graphics.

**MOM:** select Mach-O slice → parse load commands and entry → map guest address space → set up Darwin personality and (where implemented) imports → select native, FEX or Unicorn → mediate syscalls and framework calls → exit. PPC uses big-endian parsing, LC_UNIXTHREAD, a separate width-aware Unicorn loop and Darwin PPC syscall return-PC semantics. Existing i386 framework bridges remain distinct from PPC.

## Known limits and validation

- New PPC paths are static/freestanding only; general dyld, relocations, Mach IPC, libSystem, Cocoa/Carbon, signals and TLS for PPC are not implemented.
- PPC64 uses a bounded 32 GiB guest window with a reserved stack, not arbitrary 64-bit virtual addresses. EOM currently accepts big-endian PPC64 only; ELFv1 descriptor handling is preliminary and ELFv2 static entry is the smoke target.
- New EOM i386/PPC paths do not yet support dynamic ELF, rootfs/binds, general file I/O, Linux structure conversion or Steam.
- Unicorn's public PPC64 mode remains marked unsupported in its header despite the implementation in Unicorn 2.1.4. Actual execution must pass before claiming PPC64 validation.
- Historical i386 MOM game results do not prove native ARM64 Unicorn framework compatibility.
- FEX is not an available engine on x86-64 hosts. No route is a security sandbox.

```sh
ctest --test-dir "build-$(uname -m)" -R 'mom_ppc|mom_unicorn|eom_unicorn|eom_fex_i386|mom_engine|mom_fex_backend' --output-on-failure
```

The fixtures generate Mach-O and ELF without legacy SDKs, check output and exit status, cover Darwin PPC success/error branches, and exercise PPC64 addresses above 4 GiB. The macOS workflow configures Unicorn for both host architectures. FEX tests are conditional on building the adapter. New tests are not equivalent to test results; no fresh native macOS results are recorded here. See [Testing](TESTING.md).

### Shared core

Static EOM and MOM Unicorn use `mrc_initial_stack_build` for guest-width/endian vectors. EOM supplies basic auxv (AT_PHDR when available, AT_PAGESZ, AT_ENTRY, IDs and AT_RANDOM), stdio `readv/writev` with iovec conversion, virtual uname, clocks and IDs. These are experimental subsets, not a complete libc ABI.

### VM and legacy ABI evolution

Static EOM Unicorn implements bounded `brk`, private anonymous `mmap/mmap2`, `mprotect`, `munmap` within the mmap area and `MAP_FIXED_NOREPLACE`. Heap/mmap aggregate limit: 256 MiB and up to 256 coalesced intervals. Remapped memory is zeroed; Unicorn enforces 4 KiB guest permissions independently of host pages. Mapping changes occur after the active emulator loop returns. FEX i386 still rejects VM changes (brk returns current break); FEX invalidation and memory integration remain pending.

Both static EOM executors own a table of up to 64 descriptors derived exclusively from inherited stdio, supporting close/dup/dup2/lseek, scalar/vector I/O and bounded getrandom. General open/rootfs is not implemented in this route.

MOM i386 supports a subset of legacy BSD stack-argument traps and indirect syscall, retaining the existing register ABI for class-prefixed and private bridge traps; lseek marshals a 64-bit off_t. PPC guest-page permissions are derived from Mach-O segments instead of the host-page union. PPC dynamic linking, Mach IPC, sysenter and complex i386 ABI structures remain incomplete.
