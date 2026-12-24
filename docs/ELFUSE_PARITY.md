# elfuse feature parity

**English** · [Português (BR)](ELFUSE_PARITY.pt-BR.md) · [Compatibility](COMPATIBILITY.md)

This matrix compares the requested [elfuse](https://github.com/sysprog21/elfuse)
feature set with ElfOnMac. “Partial” means an implementation exists but does
not meet the full behavior or evidence described by the target. Native-backend
support does not imply the same support in HVF.

| Requested capability | ElfOnMac status |
| --- | --- |
| One signed macOS binary under 1 MiB; no required daemon or disk image | Not met by the current ARM64 build: it emits a 36,976-byte launcher and a separate 2,348,384-byte runtime dylib. The launcher passes ad-hoc signature verification, but it is not a self-contained artifact. No daemon or disk image is required. |
| Millisecond VM startup and microsecond syscall overhead | Not verified for HVF. `tests/bench.py` measures native ARM64 and x86-64 launcher workloads, not HVF VM startup or its syscall path. |
| Apple Silicon execution through Hypervisor.framework | Partial. An experimental ARM64 HVF backend exists; see [HVF results and limits](../src/lib/eom/engine/hvf/arm64/README.md). |
| Static and dynamic AArch64 Linux ELFs | Partial in HVF. Static and dynamic interpreter/`DT_NEEDED` paths run, but wider dynamic TLS/IFUNC compatibility remains incomplete. |
| x86-64 Linux ELFs via Rosetta, ELF auto-detection, and `--no-rosetta` | Partial by a different route. An x86-64 EOM launcher can run under macOS Rosetta, but an ARM64 launcher does not yet select an x86-64 Linux guest from its ELF header; `--no-rosetta` is absent. |
| Processes, up to 64 HVF threads, signals, timers, futex PI, and polling | Partial in HVF. Process lifecycle, 64 thread slots, guest signal delivery, timers, and polling exist. PI lock/requeue operations now use the shared futex implementation; host scheduler priority boosting and complete robust owner-death semantics are not modeled. |
| Direct macOS filesystem access without an overlay or volume layer | Implemented through translated host filesystem calls, root paths, and binds; exact elfuse path behavior is not claimed. |
| Byte-exact Linux filenames under `--sysroot`, including case-collisions on case-folding APFS | Not implemented or validated. |
| Synthetic `/proc` and selected `/dev` | Partial. Native EOM and HVF expose synthetic views; the available files and behavior are not identical to elfuse. |
| USB passthrough via IOKit and usbdevfs, including enumeration, transfers, and URBs | Partial. Opt-in `--usb` enumerates USB devices and implements usbdevfs control/bulk/interrupt/isochronous paths and URBs, with a fake-backend regression. Physical-device operation is unverified; device capture can fail, and `DISCARDURB` does not guarantee per-transfer hardware cancellation. |
| USB game controllers exposed as Linux input devices | Partial. Opt-in `--gamepad` maps supported HID buttons, axes, and d-pad events to `/dev/input/eventN`; it also enables `--usb`. The legacy `/dev/input/jsN` API and physical-controller validation are absent. |
| USB serial port passthrough | Partial. Opt-in `--serial` maps recognized host `/dev/cu.*` names to Linux `ttyUSB`/`ttyACM` nodes and translates Linux open flags. Enumeration is a startup snapshot with name-based matching; no serial hardware has been validated. |
| Guest-internal FUSE (`/dev/fuse`, `mount("fuse")`) | Not implemented. |
| Built-in GDB Remote Serial Protocol stub | Not implemented. Existing crash-handler controls do not provide an RSP server. |
| QEMU differential matrix and separate Rosetta acceptance suite | Not implemented as a self-contained matrix. Existing native/architecture tests are documented in [Testing](TESTING.md). |

## Current incremental work

HVF now routes `FUTEX_LOCK_PI`, `FUTEX_UNLOCK_PI`, `FUTEX_TRYLOCK_PI`,
`FUTEX_WAIT_REQUEUE_PI`, and `FUTEX_CMP_REQUEUE_PI` through the shared EOM
futex implementation after validating guest-memory ranges. This provides the
same emulated ownership and handoff behavior as the native backend; it does not
raise host thread priority. `hvf_pi_futex_regression` and
`hvf_pi_requeue_regression` exercise the added route when the AArch64 guest
toolchain and HVF entitlement are available.

The native I/O work adds fake-backend regressions for usbdevfs transfers,
virtual USB listings, serial mapping and Linux input-event delivery. These
tests validate the guest-facing ABI without attached hardware; they do not
certify IOKit capture or physical USB/serial/gamepad behavior.

These are implementation-status notes, not a Linux compatibility or
performance certification. See [Compatibility](COMPATIBILITY.md) for the
evidence policy and current platform-specific validation.
