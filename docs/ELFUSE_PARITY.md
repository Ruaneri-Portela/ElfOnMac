# elfuse feature parity

This comparison tracks elfuse parity. Current host/engine selection is documented in [Engines](ENGINES.md).

**English** · [Português (BR)](ELFUSE_PARITY.pt-BR.md) · [Compatibility](COMPATIBILITY.md)

This matrix compares the requested [elfuse](https://github.com/sysprog21/elfuse)
feature set with ElfOnMac. “Partial” means an implementation exists but does
not meet the full behavior or evidence described by the target. Native-backend
support does not imply the same support in HVF.

| Requested capability | ElfOnMac status |
| --- | --- |
| One signed macOS binary under 1 MiB; no required daemon or disk image | Not met by the ARM64 `build/eom` measured 2026-12-23: it is a 37,056-byte ad-hoc-signed launcher with a separate 2,509,968-byte runtime dylib. Codesign verification passes, but the launcher is not self-contained. No host daemon or disk image is required. |
| Millisecond VM startup and microsecond syscall overhead | Not established for HVF. On this M4 Pro/macOS 27.3.1 host, `tests/bench.py` measured native ARM64 startup at 41.1 ms (median, AOT off) and guest getpid/read/futex operations at 388 ns/1.74 us/4.18 us. These are native EOM measurements, not HVF VM startup/syscall measurements; the x86-64 run was skipped because `build-x64/eom` is absent. |
| Apple Silicon execution through Hypervisor.framework | Partial. An experimental ARM64 HVF backend exists; see [HVF results and limits](../src/lib/eom/engine/hvf/arm64/README.md). |
| Static and dynamic AArch64 Linux ELFs | Partial in HVF. Static and dynamic interpreter/`DT_NEEDED` paths run, but wider dynamic TLS/IFUNC compatibility remains incomplete. |
| x86-64 Linux ELFs via Rosetta, ELF auto-detection, and `--no-rosetta` | Partial. On Apple Silicon, an ARM64 launcher detects an x86-64 ELF and re-executes its x86-64 slice under Rosetta; `--no-rosetta` disables this. A temporary universal launcher was exercised with installed Rosetta: all four x86-64 BusyBox acceptance cases passed and matched their expected output. This does not establish full ELF compatibility or validate a release bundle. |
| Processes, up to 64 HVF threads, signals, timers, futex PI, and polling | Partial in HVF. The runner has 64 thread slots and tested guest signals, timers, polling, and PI lock/requeue operations through the shared futex implementation. `fork` still returns ENOSYS; host scheduler priority boosting and complete robust owner-death semantics are not modeled. |
| Direct macOS filesystem access without an overlay or volume layer | Implemented through translated host filesystem calls, root paths, and binds; exact elfuse path behavior is not claimed. |
| Byte-exact Linux filenames under `--sysroot`, including case-collisions on case-folding APFS | Not implemented or validated. |
| Synthetic `/proc` and selected `/dev` | Partial. Native EOM and HVF expose synthetic views; the available files and behavior are not identical to elfuse. |
| USB passthrough via IOKit and usbdevfs, including enumeration, transfers, and URBs | Partial. Opt-in `--usb` enumerates USB devices and implements usbdevfs control/bulk/interrupt/isochronous paths and URBs, with a fake-backend regression. Physical-device operation is unverified; device capture can fail, and `DISCARDURB` does not guarantee per-transfer hardware cancellation. |
| USB game controllers exposed as Linux input devices | Partial. Opt-in `--gamepad` maps supported HID buttons, axes, and d-pad events to `/dev/input/eventN`; the `/dev/input/jsN` joydev stream scales axis ranges to signed 16-bit values and provides metadata/map ioctls. It also enables `--usb`. Full capability/calibration mapping and physical-controller validation remain absent. |
| USB serial port passthrough | Partial. Opt-in `--serial` maps recognized host `/dev/cu.*` names to Linux `ttyUSB`/`ttyACM` nodes, lists the virtual nodes under guest `/dev`, and translates Linux open flags. Enumeration is a startup snapshot with name-based matching; no serial hardware has been validated. |
| Guest-internal FUSE (`/dev/fuse`, `mount("fuse")`) | Partial on the native syscall path. A socketpair-backed `/dev/fuse` supports INIT, LOOKUP, GETATTR, ACCESS, STATFS, SETATTR (mode, owner/group, timestamps, and file size), CREATE (for `open(O_CREAT)`), MKDIR, MKNOD, UNLINK, RMDIR, RENAME/RENAME2 (NOREPLACE and EXCHANGE), LINK, SYMLINK, READLINK, OPEN, append/positional/vectored READ/WRITE, POSIX record locks and flock, FALLOCATE, SEEK_DATA/SEEK_HOLE, SET/GET/LIST/REMOVE XATTR, FLUSH, FSYNC/FSYNCDIR, OPENDIR, READDIR, RELEASE, RELEASEDIR, and FORGET. In-mount relative and absolute symlink targets are followed with loop detection; paths escaping the mount are not resolved across filesystems. FUSE request headers carry guest effective IDs; ACCESS selects real or effective IDs according to `AT_EACCESS`. Broader permission/credential semantics and broader mount options are not implemented; no guest ELF has been validated end-to-end. |
| Built-in GDB Remote Serial Protocol stub | Not implemented. Existing crash-handler controls do not provide an RSP server. |
| QEMU differential matrix and separate Rosetta acceptance suite | A standalone JSONL harness exists at `tests/elfuse_acceptance.py`. Latest run: all four native and four Rosetta BusyBox cases passed, with all four native/Rosetta output comparisons matching; QEMU skipped because no rootfs was configured. The five helper self-checks pass. Rosetta used a temporary universal launcher/runtime, not a release bundle. |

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

The FUSE backend is an in-process protocol bridge: the guest's FUSE daemon
reads and writes `/dev/fuse`, while filesystem requests are forwarded over a
socketpair. It negotiates POSIX and BSD-style locks only when the daemon and
protocol minor support them. `fuse_fs_regression` uses a fake guest daemon to
exercise the implemented request subset, lock range translation, flock
release, `open(O_CREAT)`/`O_EXCL`, mkdir/unlink/rmdir, mode and umask handling,
and teardown behavior; it does not demonstrate a real FUSE filesystem ELF or
complete Linux FUSE compatibility.

These are implementation-status notes, not a Linux compatibility or
performance certification. See [Compatibility](COMPATIBILITY.md) for the
evidence policy and current platform-specific validation.
