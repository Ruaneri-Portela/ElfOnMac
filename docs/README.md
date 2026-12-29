# Documentation

**English** · [Português (BR)](README.pt-BR.md) · [Project](../README.md)

Read [Usage](USAGE.md) first to build and run a guest. The [Compatibility](COMPATIBILITY.md) matrix is the canonical source of support status; implementation is not the same as native validation.

| Topic | Reference |
| --- | --- |
| CPU matrix, engines, build and pipelines | [Engines](ENGINES.md) |
| Component maturity, consolidation priorities and review scope | [Runtime component review](COMPONENT_REVIEW.md) |
| Installation, launch options, environment and limits | [Usage](USAGE.md) |
| Display servers (stock/custom XQuartz, eomxserver, Wayland) | [Display servers](DISPLAY_SERVERS.md) |
| Display and audio forwarding (X11, PulseAudio) | [X11 and PulseAudio](X11_PULSEAUDIO.md) |
| X11 presentation (MIT-SHM, caching, measurements) | [X11 presentation](X11_PRESENTATION.md) |
| Loader, JIT, ABI adapters and subsystem boundaries | [Architecture](ARCHITECTURE.md) |
| Runtime architecture diagram | [Diagram (SVG)](arquitetura.svg) |
| ELF loading, initial stack and syscall ABI | [Process startup](PROCESS_STARTUP.md) |
| Syscall families and documented subsets | [Syscall coverage](SYSCALL_COVERAGE.md) |
| Current support, historical results and roadmap | [Compatibility](COMPATIBILITY.md) |
| elfuse feature parity and implementation gaps | [elfuse parity](ELFUSE_PARITY.md) |
| elftrans parity review and gap matrix | [elftrans parity](ELFTRANS_PARITY.md) |
| OpenCL binding status and limits | [OpenCL](OPENCL.md) |
| Runtime audit notes and follow-ups | [Runtime audit](RUNTIME_AUDIT.md) |
| Shared runtime core (MRC) | [MacRuntimeCore](MRC.md) |
| Darwin personality and Mach-O loader (MOM) | [MachOnMac](MOM.md) |
| i386 games and desktop apps: results and commands | [MOM applications](MOM_APPS.md) |
| Three-project architecture and phase tracker | [Runtime ecosystem](ECOSYSTEM.md) |
| Open work and follow-ups | [TODO](TODO.md) |
| Portable unit tests and macOS integration | [Testing](TESTING.md) |
| Dynamic linking and libc bridge | [ELF internals](../src/lib/eom/core/elf/README.md) |
| Source layout and subsystem ownership | [Source architecture](../src/README.md) |
| Contribution rules | [Contributing](../CONTRIBUTING.md) |

English is the canonical documentation language. Update the corresponding `.pt-BR.md` page in the same change. The old architecture, startup and ARM64 README paths remain as link-preserving redirects. The [runtime diagram](arquitetura.svg) shows the current EOM, MRC and MOM boundaries; it is a high-level overview, not an implementation specification.
