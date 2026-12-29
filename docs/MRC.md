# MacRuntimeCore (MRC)

**English** · [Português (BR)](MRC.pt-BR.md) · [Documentation](README.md)

The `MRC_ENGINE_UNICORN` enum identifies the new MOM engine; the experimental static EOM integration still uses a separate path. See [Engines](ENGINES.md) for the engine matrix and scope.

MacRuntimeCore is the shared binary-compatibility infrastructure consumed by
the Linux personality (ElfOnMac, EOM) and the Darwin personality (MachOnMac,
MOM). It is built as the shared library `libmrc.dylib`, incubated in this
repository under `src/lib/mrc/` with the public C API in `include/mrc/`; the
plan is to split it into its own repository once the API is stable.

## Rules

- No personality-specific policy: MRC does not know about ELF or Mach-O.
- Public API in C (the personas may be implemented in C/C++ internally).
- Darwin and Linux host differences stay behind `mrc/platform.h`.
- A component moves out of EOM only when EOM tests still pass.

## Current components

| Component | Files | State |
| --- | --- | --- |
| Version and status codes | `mrc/version.h`, `mrc/status.h`, `src/lib/mrc/version.c`, `status.c` | Implemented and tested |
| Diagnostics/logging | `mrc/log.h`, `src/lib/mrc/log.c` | Implemented: levels, categories, sink, env config, thread safe |
| Host platform | `mrc/platform.h`, `src/lib/mrc/platform.c` | Implemented: OS/ISA/page size, monotonic clock, saturating deadlines |
| Hardware discovery | `mrc/hardware.h`, `src/lib/mrc/hardware.c` | Implemented: ARM64/x86 feature bits on Darwin, generic fallback on Linux |
| Guest address space | `mrc/guest_memory.h`, `src/lib/mrc/guest_memory.c` | v0: 4 KiB guest mappings on 16 KiB hosts, exclusive host-page ownership, per-host-page protection tracking; unsafe partial protect/unmap rejected |
| Execution engine ABI | `mrc/engine.h` | Interface only (native/FEX/Unicorn/HVF backends implement it) |
| Guest personality ABI | `mrc/personality.h` | Interface only (Linux and Darwin personalities implement it) |

## Guest page granularity

Apple Silicon uses 16 KiB host pages while the Linux and Darwin guest ABIs use
4 KiB. The first address-space implementation is deliberately conservative:

- every mapping owns whole host pages exclusively;
- a guest mapping may be smaller than its host span, but no other mapping may
  share those host pages;
- protection is tracked per host page, so a range that covers every guest byte
  of a mapping on a page can be changed independently;
- changing protection or unmapping a range that only covers part of a host
  page fails with `MRC_ERR_UNSUPPORTED` when it would affect neighbours;
- fixed addresses must be host-page aligned on 16 KiB hosts.

Software checks in the JIT (per guest page protection) are the next layer; the
current behaviour never silently changes the protection of neighbouring pages.

## Consumers

- **EOM**: `src/lib/eom/sys/host_compat.c` keeps its historical `eom_deadline_*`
  names and errno contract, delegating the arithmetic to `mrc_*` functions.
- **MOM**: `momcore` links `mrc` and uses its status codes, logging and
  platform queries.

## Build and test

```sh
cmake -S . -B build && cmake --build build -j4
ctest --test-dir build -R 'mrc_' --output-on-failure
```

## Next milestones

1. Per-guest-page protection tracking with JIT invalidation hooks.
2. Thread manager, signal engine and resource manager extraction from EOM.
3. Thunk engine and hardware backend interfaces.
4. Move to a standalone `MacRuntimeCore` repository with a versioned ABI.

## Shared initial stack and memory

`mrc/initial_stack.h` centralizes argc, argv, envp and Linux/Darwin trailing vectors in 32/64-bit LE/BE, checking alignment and bounds before writing. The EOM static Unicorn/FEX i386 and MOM Unicorn paths use it. MRC unmap supports trimming and splitting mappings on full host-page boundaries, preserving protection metadata; unsafe subpage cuts are still rejected. Full personality memory/VFS integration remains open.

`mrc/range_map.h` also provides a bounded sorted guest-page interval map with transactional split/protect/remove, coalescing, full-range permission checks and first-fit allocation. It has no host pointers and is used by the EOM static Unicorn VM.
