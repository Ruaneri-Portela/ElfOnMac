# Testing

**English** · [Português (BR)](TESTING.pt-BR.md) · [Usage](USAGE.md) · [Documentation](README.md)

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
timeout -k 1 10 ./build/ElfOnMac ./assets/busybox.elf echo OK
timeout -k 1 10 ./build/ElfOnMac ./assets/busybox.elf uname -a
timeout -k 1 10 ./build/ElfOnMac ./assets/busybox.elf sh -c 'echo abc | tr a-z A-Z'
```

`tests/linux_arm64/hello.elf` is a known-broken fixture and must not be used as
a smoke test; `tests/linux_arm64/test.elf` needs a dynamic loader from the
rootfs setup.

### Loader and ABI regressions

```sh
python3 tests/loader_regression.py build/ElfOnMac
python3 tests/loader_regression.py build/ElfOnMac --busybox assets/busybox.elf
python3 tests/libc_stub_regression.py build/ElfOnMac /tmp/elfonmac-fixtures/aarch64
python3 tests/event_wait_regression.py build/ElfOnMac /tmp/elfonmac-fixtures/aarch64/event_wait.elf
```

On an Intel host use `x86_64` fixture paths. `tests/build_libc_stub_guests.sh
DIR` builds the real ELF fixtures on Linux (or with the cross tools) for both
guest architectures.

### Virtual filesystem, binds and BusyBox

```sh
python3 tests/virtual_fs_guest_smoke.py build/ElfOnMac assets/busybox.elf
python3 tests/bind_no_root_smoke.py build/ElfOnMac assets/busybox.elf
python3 tests/lzo_guest_roundtrip.py build/ElfOnMac assets/busybox.elf
python3 tests/ssl_client_loopback.py build/ElfOnMac assets/busybox.elf
python3 tests/bb_functional.py [APPLET...]
python3 tests/bb_shell_chain.py build/ElfOnMac assets/eom-alpine
```

### Process visibility, segmentation and policy

```sh
python3 tests/root_process_visibility_integration.py \
  --launcher ./build/ElfOnMac --guest ./assets/busybox.elf
python3 tests/process_segmentation_integration.py \
  --launcher ./build/ElfOnMac --guest ./assets/busybox.elf
sh tests/network_policy_e2e.sh
python3 tests/block_policy_e2e.py
python3 tests/block_partition_policy_e2e.py
```

The block tests attach disposable raw images and must not be run against real
disks. `tests/chroot_hard_privileged.sh` checks the native `--chroot-hard macos`
path and requires `sudo`.

### Service and supervisor

```sh
python3 tests/service_test.py
python3 tests/supervisor_test.py
```

### HVF engine (Apple Silicon)

```sh
cmake -S . -B build-hvf -DEOM_ENABLE_HVF=ON
cmake --build build-hvf
python3 tests/hvf_smoke.py build-hvf/ElfOnMac build-hvf/fixtures/hvf_guest.elf
```

HVF also needs a signed binary with the hypervisor entitlement; see the
[HVF engine README](../src/lib/engine/hvf/arm64/README.md) for the measured
hardware results and limits.

### Alpine desktop and VA-API

Run from an XQuartz session with host FFmpeg installed. The desktop sweep
reads the installed graphical `.desktop` entries, records each app's log
and checks for a new viewable X11 window. It also requires ffplay and mpv to
exit successfully after playing a generated clip. A Parole window counts
only as a startup check.

```sh
sh scripts/build-gl-shim.sh assets/eom-alpine build/gl-shim
python3 tests/alpine_gui_smoke.py build/ElfOnMac assets/eom-alpine \
  build/gl-shim build/alpine-gui-results
sh scripts/build-vaapi-shim.sh assets/eom-alpine build/vaapi-shim
python3 tests/vaapi_roundtrip.py build/ElfOnMac assets/eom-alpine build/vaapi-shim
```

Select desktop entries by repeating `--app ID`, or add `--pulseaudio` to
use a configured PulseAudio server. The VA-API test requires hardware
VideoToolbox: it encodes and decodes H.264 through the shim, and decodes
VP9, AV1 and JPEG (encoded by the host FFmpeg) comparing the NV12 output
with software decoding.

### Intel guests

```sh
cd tests/linux_amd64 && sh build.sh && cd ../..
timeout -k 1 10 ./build/ElfOnMac tests/linux_amd64/test_amd64.elf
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
python3 tests/vaapi_roundtrip.py build/ElfOnMac assets/eom-alpine build/vaapi-shim --codec h264 --native-transcode
```

The test checks native decode/encode log counts, no guest download during transcode, and the decoded output frame count. `EOM_VAAPI_DEBUG=1` enables bridge diagnostics. Set `EOM_VAAPI_DISABLE_ZERO_COPY=1` in the guest environment to exercise the legacy packed path. Run the existing roundtrip suite on both ARM64 and x86-64 (Rosetta) before merging.
