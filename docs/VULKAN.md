# Experimental native Vulkan bridge

The native ARM64 and AMD64 engines now have a separate private Vulkan
syscall (0x2100). It is independent of the existing OpenGL/X11 shims.
The Linux ELF library exports a deliberately limited subset of Vulkan:
instance creation/destruction, physical-device enumeration, basic physical
properties/features/memory/format/queue-family queries, logical-device
creation/destruction, queue retrieval, and idle waits. Both proc-address
entry points return ELF wrappers, never Mach-O pointers.

This is **not** a complete Vulkan 1.0 implementation or an ICD. It is not
yet sufficient for vulkaninfo, vkcube, DXVK or Vulkan rendering. Surface,
swapchain, command buffer, synchronization, resource allocation and pipeline
commands are not implemented. Unsupported proc addresses are NULL; no WSI
extensions, layers or device extensions are advertised to the guest.
Custom allocation callbacks, arbitrary pNext chains and guest extensions
are rejected. Application/engine names are not forwarded yet.

## Build

Install Vulkan-Headers (e.g. Homebrew vulkan-headers or the LunarG SDK)
and a native Vulkan loader plus an appropriate Metal-backed driver.
The launcher automatically enables the bridge if the headers are found;
otherwise it still builds and returns VK_ERROR_INCOMPATIBLE_DRIVER.

    cmake -S . -B build -DEOM_VULKAN_HEADERS=/path/to/include
    cmake --build build
    VULKAN_HEADERS=/path/to/include ELFONMAC_LIB_PATH=/tmp/eom-vulkan-arm64 \
      sh src/lib/bind/build-vulkan.sh arm64

Use amd64 instead of arm64 for an Intel guest, and keep architecture-specific
shim directories separate. The result is libvulkan.so.1 (ELF), not the
macOS dylib. For a guest using its own Linux dynamic interpreter, install the
matching shim in an explicit guest library directory and set the guest
LD_LIBRARY_PATH accordingly. Do not overwrite the distribution's loader
globally. The minimal ElfOnMac shim loader is AMD64-only; ARM64 requires
its normal guest interpreter.

Set EOM_VULKAN_LIBRARY to the absolute path of the host Vulkan loader
(libvulkan.1.dylib) before starting ElfOnMac if it is not found automatically.
The loader selects installed ICDs; configure their manifests on the host
as appropriate. On supported recent Apple Silicon, KosmicKrisp is an
option; MoltenVK remains an alternative. The bridge internally enables
portability enumeration and properties2 when the loader advertises them,
and enables the portability subset on a logical device when required.
The host Vulkan version does not imply the same guest feature coverage.

## ABI and validation

The protocol uses LP64 native guests only, opaque IDs scoped to the
launcher, a locked handle registry, bounded arrays, and host-owned copies
of input/output structures (including queue priorities). On Darwin guest
memory is transferred using Mach VM calls. No guest pointer is used as
a Vulkan allocator callback or host dispatchable handle. The current
native execution model is not a sandbox. HVF has a separate address space
and must implement explicit guest-memory transport before this protocol
can be enabled there; it is intentionally not wired to HVF.

The bridge currently serializes calls for lifecycle correctness.
Run the Vulkan shim regression in CTest on a build with Vulkan-Headers.
A real macOS driver smoke test is additionally required before marking
hardware support validated.

## Next milestones

1. Add a real driver integration regression (instance/device/queue on Metal).
2. Implement buffers, device memory, map/unmap with explicit guest mapping,
   command pools/buffers, submit, fences, semaphores and headless transfer.
3. Implement shaders, descriptors, pipelines and compute/rendering.
4. Implement Xlib/XCB WSI against a real window registry, translate to
   VK_EXT_metal_surface and CAMetalLayer, and validate swapchain resize,
   presentation and destruction. XQuartz alone does not implement Metal WSI.
5. Add HVF copy-in/copy-out transport, lifecycle cleanup on exec/fork,
   extension dispatch generation from vk.xml and Vulkan CTS subsets.
