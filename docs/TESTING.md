# Testing

**English** · [Português (BR)](TESTING.pt-BR.md) · [Usage](USAGE.md) · [Documentation](README.md)

## Engine and PPC regressions

Configure Unicorn on both host architectures as described in [Engines](ENGINES.md). New tests:

```sh
ctest --test-dir build -R 'mom_ppc|mom_unicorn|eom_unicorn|eom_fex_i386' --output-on-failure
```

PPC32/PPC64 fixtures cover thin/fat parsing, output and exit; PPC64 exercises an address above 4 GiB. ELF/i386 cases check output and exit; FEX i386 requires the ARM64 adapter. Registered tests are not passing results. macOS CI configures Unicorn on both host architectures; fresh native results must still be checked.

ElfOnMac has two test layers:

1. **Host regressions** (`ctest`): portable C tests of the loader pieces,
   ABI tables, filesystems, process bookkeeping, JIT emitters and the HVF
   helpers. They do not execute a Linux guest.
2. **Native guest tests**: run a matching Linux ELF under the launcher. They
   need a guest binary (or a rootfs) built for the host ISA.

A feature is not "validated" because a hook exists or a portable test passes;
see [Compatibility](COMPATIBILITY.md) for the evidence policy.

## Requirements

- macOS with Xcode Command Line Tools and CMake 3.16+.
- X11 headers/library (`brew install libx11 xorgproto`) and Capstone
  (`brew install capstone`; Intel builds need the x86-64 slice).
- Python 3 for integration scripts.
- Optional: Zig (`zig cc`) to build Linux guest fixtures, and the
  `tests/linux_amd64` cross tools for Intel guests.

## Build and run the host regressions

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

The suites registered by `tests/CMakeLists.txt` cover:

| Area | Suites |
| --- | --- |
| Threading and sync | `threading`, `guest_shared_futex` |
| libc bridge ABI | `libc_stub_pure`, `libc_stat_abi`, `stub_alloc` |
| Filesystem and paths | `guest_fcntl`, `guest_paths`, `lfs_cursor` |
| Stack, VM and limits | `guest_stack`, `guest_vm`, `guest_limits`, `guest_root_session` |
| Processes, credentials and exec | `guest_cred`, `guest_cred_exec`, `guest_process`, `guest_exec` |
| ELF and dynamic linking | `elf_reloc`, `dynload` |
| Networking policy | `network_policy` |
| Host services | `host_compat`, `guest_supervisor`, `guest_service` |
| Graphics and compute | `software_gl`, `opencl_handles`, `opencl_memory`, `opencl_dispatch`, `vulkan_host_probe`, `vulkan_dispatch` |
| HVF helpers (portable) | `hvf_memory`, `hvf_descriptors`, `hvf_image` |

Individual suite: `ctest --test-dir build -R guest_paths --output-on-failure`.

## Native guest tests

Always bound guest runs (the shell or `scripts/supervise.py`). A faulting guest
can spin in the loader crash-recovery path.

### Basic smoke on Apple Silicon

```sh
timeout -k 1 10 ./build/eom ./assets/busybox.elf echo OK
timeout -k 1 10 ./build/eom ./assets/busybox.elf uname -a
timeout -k 1 10 ./build/eom ./assets/busybox.elf sh -c 'echo abc | tr a-z A-Z'
```

`tests/linux_arm64/hello.elf` is a known-broken fixture and must not be used as
a smoke test; `tests/linux_arm64/test.elf` needs a dynamic loader from the
rootfs setup.

### Loader and ABI regressions

```sh
python3 tests/loader_regression.py build/eom
python3 tests/loader_regression.py build/eom --busybox assets/busybox.elf
python3 tests/libc_stub_regression.py build/eom /tmp/elfonmac-fixtures/aarch64
python3 tests/event_wait_regression.py build/eom /tmp/elfonmac-fixtures/aarch64/event_wait.elf
```

On an Intel host use `x86_64` fixture paths. `tests/build_libc_stub_guests.sh
DIR` builds the real ELF fixtures on Linux (or with the cross tools) for both
guest architectures.

### Virtual filesystem, binds and BusyBox

```sh
python3 tests/virtual_fs_guest_smoke.py build/eom assets/busybox.elf
python3 tests/bind_no_root_smoke.py build/eom assets/busybox.elf
python3 tests/no_root_identity_smoke.py build/eom assets/busybox.elf
python3 tests/lzo_guest_roundtrip.py build/eom assets/busybox.elf
python3 tests/ssl_client_loopback.py build/eom assets/busybox.elf
python3 tests/bb_functional.py [APPLET...]
python3 tests/bb_shell_chain.py build/eom assets/eom-alpine
```

### Process visibility, segmentation and policy

```sh
python3 tests/root_process_visibility_integration.py \
  --launcher ./build/eom --guest ./assets/busybox.elf
python3 tests/process_segmentation_integration.py \
  --launcher ./build/eom --guest ./assets/busybox.elf
sh tests/network_policy_e2e.sh
python3 tests/block_policy_e2e.py
python3 tests/block_partition_policy_e2e.py
```

The block tests attach disposable raw images and must not be run against real
disks. `tests/chroot_hard_privileged.sh` checks the native `--chroot-hard macos`
path and `--no-root` forwarding of `SUDO_UID`/`SUDO_GID`; it requires `sudo`.

### Service and supervisor

```sh
python3 tests/service_test.py
python3 tests/supervisor_test.py
```

### HVF engine (Apple Silicon)

```sh
cmake -S . -B build-hvf -DEOM_ENABLE_HVF=ON
cmake --build build-hvf
python3 tests/hvf_smoke.py build-hvf/eom build-hvf/fixtures/hvf_guest.elf
```

HVF also needs a signed binary with the hypervisor entitlement; see the
[HVF engine README](../src/lib/eom/engine/hvf/arm64/README.md) for the measured
hardware results and limits.

### Alpine desktop and VA-API

Run from an XQuartz session with host FFmpeg installed. The desktop sweep
reads the installed graphical `.desktop` entries, records each app's log
and checks for a new viewable X11 window. It also requires ffplay and mpv to
exit successfully after playing a generated clip. A Parole window counts
only as a startup check.

```sh
cmake --build build --target modules
python3 tests/alpine_gui_smoke.py build/eom assets/eom-alpine \
  build/modules/gpu build/alpine-gui-results
python3 tests/vaapi_roundtrip.py build/eom assets/eom-alpine build/modules/va
```

Select desktop entries by repeating `--app ID`, or add `--pulseaudio` to
use a configured PulseAudio server. The VA-API test requires hardware
VideoToolbox: it encodes and decodes H.264 through the shim, and decodes
VP9, AV1 and JPEG (encoded by the host FFmpeg) comparing the NV12 output
with software decoding.

### Intel guests

```sh
cd tests/linux_amd64 && sh build.sh && cd ../..
timeout -k 1 10 ./build/eom tests/linux_amd64/test_amd64.elf
sh tests/linux_amd64/run_busybox.sh echo hello-from-busybox
sh tests/linux_amd64/sweep.sh        # 401 applets with --help; expect OK=401 FAIL=0
```

The X11 fixture scripts (`build_glxgears.sh`, `run_glxgears.sh`,
`build_x11.sh`, `run_x11.sh`, `build_x11_widgets.sh`, `run_x11_widgets.sh`)
need a matching x86-64 rootfs and XQuartz.

## Continuous integration

- `.github/workflows/macos.yml`: native macOS builds on `macos-15` (arm64)
  and `macos-15-intel`, CTest, malformed-ELF checks, libc fallback and bind
  mounts, event waits, HVF smoke when available, and ARM64 BusyBox smoke.
- `.github/workflows/threading.yml`: the portable host regressions with
  ASan/UBSan on macOS and Ubuntu Linux, plus a syntax check of the libc
  fallback linker.

## Interpreting results

- Host regressions passing is not guest compatibility evidence.
- Record native observations with commit SHA, host/guest architecture, macOS
  version, guest binary/version, command, exit status and timeout in
  [Compatibility](COMPATIBILITY.md).
- `scripts/supervise.py` adds wall-clock, RSS and CPU bounds and cleans up the
  process group; it is a helper, not a sandbox.
- If you could not run native tests, say so in the commit message or PR.

### Native VA-API surfaces (experimental)

The VideoToolbox bridge retains IOSurface-backed NV12 decoder frames and passes them directly to the encoder when dimensions match. A full-size identity VPP operation also shares the retained frame. The guest NV12 allocation is materialized when a CPU consumer requests pixels (including `vaDeriveImage`, `vaGetImage`, `vaPutImage` and software VPP). Guest-derived images retain the existing packed layout and prevent native replacement while alive. DMA-BUF export and zero-copy display are not implemented; this does not guarantee that VideoToolbox never performs internal copies.

Build the launcher and shim together, then run the strict native transcode regression on macOS:

```sh
python3 tests/vaapi_roundtrip.py build/eom assets/eom-alpine build/modules/va --codec h264 --native-transcode
```

The test checks native decode/encode log counts, no guest download during transcode, and the decoded output frame count. `EOM_VAAPI_DEBUG=1` enables bridge diagnostics. Set `EOM_VAAPI_DISABLE_ZERO_COPY=1` in the guest environment to exercise the legacy packed path. Run the existing roundtrip suite on both ARM64 and x86-64 (Rosetta) before merging.

### x86-64 / Rosetta parity regression

Configure an x86-64 slice on Apple Silicon with an **x86-64 static Linux
BusyBox** (ELF machine 62, no PT_INTERP), and the x86-64 slices of Capstone
and X11. The guest rootfs must also match the launcher architecture.

```sh
cmake -S . -B build-x64 -DCMAKE_OSX_ARCHITECTURES=x86_64 \
  -DEOM_TEST_BUSYBOX="$PWD/tests/linux_amd64/busybox-linux-x64"
cmake --build build-x64 --parallel 4
ctest --test-dir build-x64 --output-on-failure
python3 tests/chroot_nested_smoke.py --launcher build-x64/eom \
  --guest tests/linux_amd64/busybox-linux-x64 --machine 62
```

The nested chroot test covers two/three levels, rebased binds, chroot into
a bind, /dev/eom, outside-root visibility and real re-exec. Missing BusyBox
is reported as CTest skip (77); a mismatched ELF is an error, not a pass.
Do not count a skip as compatibility evidence.

ARM64 AOT candidate metadata is opt-in via `EOM_AOT_CACHE=1`; test cache
off, cold and warm with a private `EOM_AOT_CACHE_DIR`. The cache stores
instruction offsets, not executable host code. No ARM64 speedup is claimed
until measured on a Mac. Shared futex identity uses backing device/inode
and file offset or an inherited anonymous mapping nonce; the v2 broker
requires all participating launchers to use the same registry version.

For the AssaultCube startup check, install it in the matching x86-64 root
and select its actual desktop entry ID with `tests/alpine_gui_smoke.py --app`.
Use the native x86-64/Rosetta route first; HVF/FEX is a separate test target.
A viewable window is only a startup check, not proof of gameplay or
rendering correctness. No native macOS run was available for this patch.
