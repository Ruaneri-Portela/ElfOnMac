# OpenCL binding plan

**English** · [Português (BR)](OPENCL.pt-BR.md) · [Documentation](README.md)

**Status: experimental vector-add slice.** A Linux guest shim, host dispatch
and ELF loading are implemented for a small OpenCL 1.2 API subset. A vector-add
guest has passed on the tested Apple Silicon and Intel Macs, and `clinfo`
enumerates the Apple platform and device through the shim. This is not evidence
of general OpenCL application compatibility.

## Host runtime evidence

The native probe can be built and run on each supported host:

```sh
clang -Wall -Wextra -Werror -Wno-deprecated-declarations \
  tests/opencl_host_probe.c -framework OpenCL -o /tmp/eom-opencl-host-probe
/tmp/eom-opencl-host-probe
```

On the tested Apple Silicon host, Apple OpenCL 1.2 exposed one available GPU
(`Apple M4 Pro`). On the tested Intel host, Apple OpenCL 1.2 exposed an
available CPU (`12th Gen Intel Core i7-12700H`) and GPU (`AMD - GeForce RTX
3050 Laptop GPU`). This is host-only evidence for those macOS versions and
machines. OpenCL is deprecated by Apple; availability and devices are not a
stable promise for other macOS releases or hardware.

## Implemented guest binding slice

Linux applications expect `libOpenCL.so.1`; macOS provides the OpenCL framework
instead. A guest ELF cannot load the framework directly. The minimum binding
uses:

1. A guest-ABI `libOpenCL.so.1` shim and loader mapping for its SONAME.
2. A custom syscall bridge (`0x6000`) to host-side OpenCL framework dispatch.
3. A deliberately small OpenCL 1.2 vertical slice: platform/device discovery,
   context (including `CL_CONTEXT_PLATFORM` properties) and command queue
   creation, context info, buffer allocation/transfers, source program build,
   kernel arguments and work-group info, NDRange enqueue, blocking readback and
   release operations. The vector-add fixture checks exact results and exits
   successfully on both tested native ISAs. Callback notifications are dropped
   because the host framework cannot run guest code on its own thread;
   `clGetExtensionFunctionAddress` reports no extensions.

Guest ranges are checked against current Mach VM mappings and required
read/write permissions before access; the check does not prove that a mapping
belongs to the guest. OpenCL object handles are translated to opaque guest
tokens instead of exposing host pointers; unknown and wrong-type tokens are
rejected. This is still not a security boundary: mapping checks are subject to
races, the guest executes in the same host process, and the native OpenCL driver
is exposed to guest-controlled kernels. Do not run untrusted guests with this
binding enabled. Pointer-valued context properties, event lists/callbacks,
images, GL sharing, extensions and asynchronous guest callbacks remain
unsupported.

## Acceptance tests

The vector-add fixture currently covers enumeration, buffer transfers, source
build, kernel launch, exact readback and object release. Host regression tests
also reject unmapped/read-only output pointers, malformed strings, invalid
request addresses and invalid/wrong-type object handles. Driver build failures,
exhausted handle capacity and hosts without a usable OpenCL device still need
dedicated tests. The native probe remains host-only evidence.

Build and run the guest fixture on a host with Zig and a usable OpenCL device:

```sh
ZIG=/path/to/zig sh tests/build_opencl_vector_add.sh arm64 build/opencl-arm64
ELFONMAC_LIB_PATH="$PWD/build/opencl-arm64/lib" \
  timeout -k 1 30 ./build/ElfOnMac build/opencl-arm64/opencl-vector-add.elf
```

Use `x86_64` instead of `arm64` on an Intel Mac. The tested vector-add result
was `OpenCL vector-add PASS` on both hosts.

With the shims built by `cmake --build build --target modules` and `clinfo`
installed in the guest rootfs, device enumeration can be checked directly:

```sh
timeout -k 1 30 ./build/ElfOnMac --root assets/eom-alpine --gpu /usr/bin/clinfo
```

OpenCL remains deprecated by Apple, and device/runtime availability is not
guaranteed on other macOS versions or hardware.
