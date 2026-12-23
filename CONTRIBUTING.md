# Contributing

**English** · [Português (BR)](CONTRIBUTING.pt-BR.md) · [README](README.md) · [Usage](docs/USAGE.md)

Thanks for helping. ElfOnMac is an experimental Linux-on-macOS compatibility
layer; correctness and honest documentation matter more than broad claims.

## Before you start

- Read [AGENTS.md](AGENTS.md) for the architecture map, invariants and build
  conventions (it is bilingual: EN then PT-BR).
- Check `git status` first. The tree often carries work-in-progress; never
  discard, stash or reset someone else's changes.
- Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and
  [docs/COMPATIBILITY.md](docs/COMPATIBILITY.md) before touching runtime code.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Host regressions are the minimum gate. Native guest tests (BusyBox smoke,
root/bind, HVF, X11/GL, OpenCL...) give the real evidence; see
[docs/TESTING.md](docs/TESTING.md). Always bound guest runs with `timeout` or
`scripts/supervise.py`. If you could not run the native tests, say so in the
commit message or PR.

## Code

- New runtime files use descriptive English `snake_case` names.
- Group runtime code under `src/lib/eom/core`, `src/lib/eom/engine`, `src/lib/eom/bind`,
  `src/lib/eom/syscall`, `src/lib/eom/fs`, `src/lib/eom/net`, `src/lib/eom/sys` and
  `src/lib/eom/proc`; shared interfaces live in `include/`.
- Preserve exported guest ABI names and library SONAMEs.
- Use the root `.clang-format` and `.editorconfig`. Format the code you touch,
  not unrelated files or imported headers.
- Keep the trampoline invariants: preserve all guest registers/flags except the
  return register, restore guest TP/FS, and route early returns through the TLS
  cleanup attribute.
- Comments should be short and factual. Existing comments mix PT and EN;
  prefer English for new code and docs.

## Documentation

Documentation is bilingual by pair and English is canonical:

- `README.md` ↔ `README.pt-BR.md`
- `CONTRIBUTING.md` ↔ `CONTRIBUTING.pt-BR.md`
- `docs/<NAME>.md` ↔ `docs/<NAME>.pt-BR.md`

Update the PT-BR mirror in the same change. Do not add content to legacy
redirects (`README-ElfOnMac.md`, `docs/ARQUITETURA.md`, root
`PROCESS_STARTUP*.md`).

## Commits and pull requests

- Subsystem prefixes in the subject: `arm64:`, `amd64:`, `loader:`, `vfs:`,
  `tests:`, `docs:`.
- Messages are historically PT-BR for ARM64 work; either language is accepted.
  Describe the change, the tests run and anything not validated.
- Do not commit build outputs (`build/`, `build2/`, `dist/`), generated guest
  binaries or `/tmp/elfonmac_*` caches; check `git status` before committing.
- Keep the CMake `@loader_path` rpath scheme (`scripts/fixlibs.sh`) intact.

## Reporting bugs

Include the commit SHA, host and guest architecture, macOS version, guest
binary/version, the exact command, expected vs actual behaviour, and logs with
`ELFONMAC_VERBOSE=1` (and `ELFONMAC_DEBUG=1` when useful), always with a
timeout. Reduce the case to a small ELF or BusyBox applet when possible.

## License

Contributions are accepted under the [MIT](LICENSE) license.
