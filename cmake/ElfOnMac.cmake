set(COMMON_SOURCES
  src/lib/eom/core/loader.c
  src/lib/eom/core/crash_output.c
  src/lib/eom/core/loader/elf_image.c
  src/lib/eom/core/loader/image_map.c
  src/lib/eom/core/loader/relocations.c
  src/lib/eom/core/loader/cli.c
  src/lib/eom/core/loader/rosetta_route.c
  src/lib/eom/core/loader/guest_env.c
  src/lib/eom/core/loader/process_title.c
  src/lib/eom/core/loader/objdump_scan.c
  src/lib/eom/core/loader/process_bootstrap.c
  src/lib/eom/core/loader/host_services.c
  src/lib/eom/core/loader/runtime_diag.c
  src/lib/eom/core/loader/crash_handler.c
  src/lib/eom/core/loader/options.c
  src/lib/eom/core/loader/interp_loader.c
  src/lib/eom/core/loader/main_image.c
  src/lib/eom/core/loader/runtime_entry.c
  src/lib/eom/core/loader/main_relocs.c
  src/lib/eom/core/loader/libc_stub_setup.c
  src/lib/eom/core/loader/dyn_shims.c
  src/lib/eom/core/loader/image_permissions.c
  src/lib/eom/core/loader/jit_scan.c
  src/lib/eom/core/loader/main_fixups.c
  src/lib/eom/core/loader/thread_pointer.c
  src/lib/eom/core/loader/startup_services.c
  src/lib/eom/core/loader/root_setup.c
  src/lib/eom/core/loader/service_setup.c
  src/lib/eom/core/loader/process_init.c
  src/lib/eom/core/loader/launch_pipeline.c
  src/lib/eom/syscall/host_dispatch.c
  src/lib/eom/syscall/linux_dispatch.c
  src/lib/eom/syscall/vectored_io.c
  src/lib/eom/fs/virtual_fs.c
  src/lib/eom/fs/apk_metadata.c
  src/lib/eom/fs/gamepad.c
  src/lib/eom/fs/gamepad_iokit.m
  src/lib/eom/fs/usb_passthrough.c
  src/lib/eom/fs/usb_iokit.m
  src/lib/eom/fs/serial_passthrough.c
  src/lib/eom/fs/fuse_fs.c
  src/lib/eom/fs/drm_device.c
  src/lib/eom/proc/threading.c
  src/lib/eom/proc/native_thread_reaper.c
  src/lib/eom/proc/shared_futex.c
  src/lib/eom/bind/graphics/opengl.c
  src/lib/eom/bind/graphics/x11_present.c
  src/lib/eom/bind/graphics/x11_error_scope.c
  src/lib/eom/bind/graphics/gpu_caps.c
  src/lib/eom/bind/graphics/glx_backend.c

  src/lib/eom/bind/audio/openal.c
  src/lib/eom/bind/graphics/opencl.c
  src/lib/eom/bind/graphics/opencl_handles.c
  src/lib/eom/bind/graphics/opencl_memory.c
  src/lib/eom/bind/graphics/vulkan.c
  src/lib/eom/bind/graphics/video_bridge.c
  src/lib/eom/bind/graphics/video_toolbox.c
  src/lib/eom/bind/graphics/macos_window.m
  src/lib/eom/bind/graphics/gpu_interop.m
  src/lib/eom/bind/graphics/vulkan_bridge.c
  src/lib/eom/bind/audio/openal_bridge.c
  src/lib/eom/core/elf/dynamic_loader.c
  src/lib/eom/core/elf/relocation.c
  src/lib/eom/bind/graphics/software_renderer.c
  src/lib/eom/net/network_helper.c
  src/lib/eom/fs/dump_helper.c
  src/lib/eom/net/netlink.c
  src/lib/eom/net/interface_policy.c
  src/lib/eom/net/abstract_unix.c
  src/lib/eom/proc/peer_channel.c

  src/lib/eom/sys/host_compat.c
  src/lib/eom/sys/pointer_lock.c
  src/lib/eom/fs/path_resolver.c
  src/lib/eom/bind/libc/bridge.c
  src/lib/eom/bind/libc/startup.S
  src/lib/eom/sys/virtual_memory.c
  src/lib/eom/sys/resource_limits.c
  src/lib/eom/proc/root_session.c
  src/lib/eom/proc/exec.c
  src/lib/eom/proc/process.c
  src/lib/eom/proc/credentials.c
  src/lib/eom/proc/credentials_wire.c
  src/lib/eom/core/stack.c
  src/lib/eom/engine/native/arm64/x18_rewrite.c
  src/lib/eom/engine/native/amd64/aot_cache.c
  src/lib/eom/sys/mach_demand.c
  src/lib/eom/fs/fcntl_flags.c
  src/lib/eom/bind/libc/allocator.c
  src/lib/eom/bind/libc/linker.c
  src/lib/eom/engine/fex_backend.c
)

# Keep bundled dylibs beside the executable in build/lib.
set(CMAKE_MACOSX_RPATH ON)
set(CMAKE_INSTALL_RPATH "@loader_path/lib;@loader_path/../lib")
set(CMAKE_BUILD_RPATH "@loader_path/lib;@loader_path/../lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)

if(EOM_ARCH MATCHES "x86_64|AMD64|amd64")
  message(STATUS "ElfOnMac: x86-64 target (C JIT, minimal assembly)")
  set(ARCH_SOURCES src/lib/eom/engine/native/amd64/syscall_hook.c
                   src/lib/eom/engine/native/amd64/emitter.c
                   src/lib/eom/engine/native/amd64/hook_stack.c
                   src/lib/eom/engine/native/amd64/fs_ldt.c
                   src/lib/eom/engine/native/amd64/guest_image.s
                   src/lib/eom/engine/native/amd64/libc_jump.s)
elseif(EOM_ARCH MATCHES "arm64|aarch64|AARCH64")
  message(STATUS "ElfOnMac: ARM64 target (assembly trampolines)")
  enable_language(ASM)
  set(ARCH_SOURCES src/lib/eom/engine/native/arm64/syscall_hook.c
                   src/lib/eom/engine/native/arm64/trampoline.s
                   src/lib/eom/engine/native/arm64/x18_abi.c
                   src/lib/eom/engine/native/arm64/libc_jump.s)
else()
  message(FATAL_ERROR "Unsupported architecture: ${EOM_ARCH}")
endif()

# A biblioteca concentra toda a emulacao; o executavel e so a entrada.
add_library(eom SHARED ${COMMON_SOURCES} ${ARCH_SOURCES})
eom_shared_library(eom)
add_executable(eom_cli src/bin/eom/main.c)
set_target_properties(eom_cli PROPERTIES OUTPUT_NAME eom)
target_link_libraries(eom_cli PRIVATE eom "-framework CoreFoundation" "-lobjc")
if(EOM_ARCH MATCHES "x86_64|AMD64|amd64")
  # Leave Linux ET_EXEC addresses available, including under Rosetta.
  target_link_options(eom_cli PRIVATE
    -Wl,-no_pie -Wl,-pagezero_size,0x1000
    -Wl,-segaddr,__TEXT,0x100000000 -Wl,-segaddr,__GUEST,0x400000
    -Wl,-segprot,__GUEST,rwx,rw)
endif()

target_compile_definitions(eom PRIVATE EOM_VERSION="${PROJECT_VERSION}")

include(CheckSymbolExists)
check_symbol_exists(pipe2 "unistd.h;fcntl.h" EOM_HAVE_PIPE2)
if(EOM_HAVE_PIPE2)
  target_compile_definitions(eom PRIVATE EOM_HAVE_PIPE2=1)
endif()

# Capstone is used by the x86-64 JIT and by the arm64 x18 rewriter.
find_path(CAPSTONE_INCLUDE_DIR capstone/capstone.h PATHS /opt/local/include /opt/homebrew/include /usr/local/include)
find_library(CAPSTONE_LIBRARY capstone PATHS /opt/local/lib /opt/homebrew/lib /usr/local/lib)
if(NOT CAPSTONE_INCLUDE_DIR OR NOT CAPSTONE_LIBRARY)
  message(FATAL_ERROR "Capstone not found (brew install capstone or sudo port install capstone)")
endif()
target_include_directories(eom PRIVATE ${CAPSTONE_INCLUDE_DIR})
target_link_libraries(eom PRIVATE ${CAPSTONE_LIBRARY})

target_compile_options(eom PRIVATE
  -Wall -Wextra -g
  -Wno-deprecated-declarations
  -Wno-int-conversion
)

# include/ e a API publica (propaga para o executavel); o resto e interno.
target_include_directories(eom
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} /opt/local/include)

# Graphics bridge: macOS OpenGL.framework and X11 (XQuartz).
# Prefer real X11 installations to the SDK's Tk.framework stub and prefer
# XQuartz when installed: its libGL links against its own libX11 image, and
# GLX silently discards rendering when the drawable was created by a
# different libX11 image (see docs/GPU_INTEROP.md 5.1).
find_path(X11_INCLUDE_DIR X11/Xlib.h PATHS /opt/X11/include /opt/local/include /opt/homebrew/include /usr/local/include /usr/X11/include NO_DEFAULT_PATH)
if(NOT X11_INCLUDE_DIR)
  find_path(X11_INCLUDE_DIR X11/Xlib.h PATHS /opt/X11/include /opt/local/include /opt/homebrew/include /usr/X11/include)
endif()
if(NOT X11_INCLUDE_DIR)
  message(FATAL_ERROR "X11 headers not found (brew install libx11 or sudo port install xorg-libX11)")
endif()
if(X11_INCLUDE_DIR)
  file(STRINGS "${X11_INCLUDE_DIR}/X11/Xlib.h" _elfonmac_xlib_content REGEX "XOpenDisplay")
  if(NOT _elfonmac_xlib_content)
    message(FATAL_ERROR "Invalid X11 headers in ${X11_INCLUDE_DIR} (missing XOpenDisplay; Tk.framework stub?). Install libX11: brew install libx11 or sudo port install xorg-libX11")
  endif()
endif()
find_library(X11_LIBRARY X11 HINTS /opt/X11/lib /opt/local/lib /opt/homebrew/lib /usr/X11/lib /usr/local/lib)
if(NOT X11_LIBRARY)
  message(FATAL_ERROR "libX11 not found; install libx11 or XQuartz")
endif()
# XQuartz's libXext is universal; Homebrew's is arm64-only and would be
# ignored by an x86_64 link.
find_library(XEXT_LIBRARY Xext HINTS /opt/X11/lib /opt/local/lib /opt/homebrew/lib /usr/X11/lib /usr/local/lib)

if(NOT XEXT_LIBRARY)
  message(FATAL_ERROR "libXext not found; install libxext or XQuartz")
endif()
# Optional MIT-SHM fd transport. It runs on its own XCB connection: libX11
# and XCB cannot share one connection without corrupting Xlib's sequence
# state. Without XCB the presenter keeps SysV MIT-SHM and XPutImage.
find_path(XCB_INCLUDE_DIR xcb/xcb.h HINTS ${X11_INCLUDE_DIR} /opt/X11/include
          /opt/local/include /opt/homebrew/include /usr/local/include)
find_library(XCB_LIBRARY xcb HINTS /opt/X11/lib /opt/local/lib /opt/homebrew/lib /usr/local/lib)
find_library(XCB_SHM_LIBRARY xcb-shm HINTS /opt/X11/lib /opt/local/lib /opt/homebrew/lib /usr/local/lib)
if(XCB_INCLUDE_DIR AND XCB_LIBRARY AND XCB_SHM_LIBRARY)
  target_compile_definitions(eom PRIVATE EOM_HAVE_XCB_SHM=1)
  target_include_directories(eom PRIVATE ${XCB_INCLUDE_DIR})
  target_link_libraries(eom PRIVATE ${XCB_LIBRARY} ${XCB_SHM_LIBRARY})
  message(STATUS "ElfOnMac: MIT-SHM fd transport (XCB) enabled")
else()
  message(STATUS "ElfOnMac: XCB not found; MIT-SHM fd transport disabled")
endif()
if(X11_INCLUDE_DIR)
  target_include_directories(eom PRIVATE ${X11_INCLUDE_DIR})
endif()
find_path(X11_PROTO_INCLUDE_DIR X11/X.h
  PATHS /opt/homebrew/opt/xorgproto/include /usr/local/opt/xorgproto/include
        /opt/local/include /opt/X11/include /opt/homebrew/include /usr/local/include
  NO_DEFAULT_PATH)
if(NOT X11_PROTO_INCLUDE_DIR)
  message(FATAL_ERROR "X11 protocol headers missing (install xorgproto)")
endif()
target_include_directories(eom PRIVATE ${X11_PROTO_INCLUDE_DIR})

# x18 compatibility strategies for the ARM64 native backend. Each strategy
# is compiled in only when the SDK/host provides it; EOM_X18_SUPPORT=OFF
# removes all of them (for example with an old SDK).
option(EOM_X18_SUPPORT "Enable ARM64 x18 compatibility strategies" ON)
option(EOM_X18_LEGACY_LAUNCHER "Build the SDK 12.3 compatibility launcher" ON)
if(EOM_X18_SUPPORT AND EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
  include(CheckCSourceCompiles)
  check_c_source_compiles(
    "#include <os/arch/arm64.h>\nint main(void){ return 0; }"
    EOM_X18_HAVE_CUSTOM_HEADER)
  target_compile_definitions(eom PRIVATE EOM_X18_ENABLE_REWRITE=1 EOM_X18_ENABLE_LEGACY=1)
  if(EOM_X18_HAVE_CUSTOM_HEADER)
    target_compile_definitions(eom PRIVATE EOM_X18_ENABLE_CUSTOM=1)
    message(STATUS "ElfOnMac: custom x18 ABI available")
  else()
    message(STATUS "ElfOnMac: SDK has no custom x18 ABI header")
  endif()
endif()
# Expose guest GL headers to host graphics code, but never shadow real X11 headers.
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/hostinclude)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/include/eom/bind/include/GL DESTINATION ${CMAKE_BINARY_DIR}/hostinclude)
target_include_directories(eom PRIVATE ${CMAKE_BINARY_DIR}/hostinclude)
target_link_libraries(eom PRIVATE mrc)
target_link_libraries(eom PRIVATE "-framework OpenGL" "-framework IOSurface")
target_link_libraries(eom PRIVATE "-framework OpenCL")
target_link_libraries(eom PRIVATE
  "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo")
target_link_libraries(eom PRIVATE "-framework IOKit" "-framework CoreFoundation")
target_link_libraries(eom PRIVATE "-framework IOUSBHost")
target_link_libraries(eom PRIVATE "-framework AppKit" "-framework QuartzCore" "-framework Metal")
target_link_libraries(eom PRIVATE ${X11_LIBRARY} ${XEXT_LIBRARY})

# Vulkan is optional and resolved dynamically at runtime.
find_path(EOM_VULKAN_HEADERS vulkan/vulkan.h
  HINTS "$ENV{VULKAN_SDK}/include" /opt/homebrew/include /opt/local/include /usr/local/include)
if(EOM_VULKAN_HEADERS)
  target_include_directories(eom PRIVATE ${EOM_VULKAN_HEADERS})
  target_compile_definitions(eom PRIVATE EOM_HAVE_VULKAN_HEADERS=1)
  message(STATUS "ElfOnMac: experimental native Vulkan bridge enabled")
else()
  message(STATUS "ElfOnMac: Vulkan-Headers not found; Vulkan bridge disabled")
endif()

# Preserve the @loader_path/lib install-name scheme after linking.
add_custom_command(TARGET eom_cli POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:eom_cli>/lib
  COMMAND sh ${CMAKE_SOURCE_DIR}/scripts/fixlibs.sh $<TARGET_FILE_DIR:eom_cli> eom
  COMMENT "Adjusting dylib install names for @loader_path"
  VERBATIM)

# Alternate execution engine, supported on Apple Silicon only.
option(EOM_ENABLE_HVF "Build experimental ARM64 HVF runner" ON)
if(EOM_ENABLE_HVF AND EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
  find_library(EOM_HYPERVISOR_FRAMEWORK Hypervisor)
  if(NOT EOM_HYPERVISOR_FRAMEWORK)
    message(FATAL_ERROR "Hypervisor.framework not found")
  endif()
  target_sources(eom PRIVATE src/lib/eom/engine/hvf/arm64/runtime.c
    src/lib/eom/engine/hvf/arm64/memory.c
    src/lib/eom/engine/hvf/arm64/descriptors.c
    src/lib/eom/engine/hvf/arm64/image.c)
  target_compile_definitions(eom_cli PRIVATE EOM_ENABLE_HVF=1)
  target_include_directories(eom_cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(eom PRIVATE ${EOM_HYPERVISOR_FRAMEWORK})
endif()

# Entitlements for the executable that runs guest code: hypervisor (HVF) and
# the custom x18 ABI used by the native ARM64 backend. Runs after fixlibs so
# the final signature carries them.
add_custom_command(TARGET eom_cli POST_BUILD
  COMMAND codesign --force --sign - --entitlements
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/entitlements.plist"
    "$<TARGET_FILE:eom_cli>"
  VERBATIM)

# The legacy XNU rule reads the main executable's SDK metadata, not its
# deployment target. Keep the modern launcher and a separately linked sibling.
# Both use the same core; runtime probes must still pass on this kernel.
if(EOM_X18_SUPPORT AND EOM_X18_LEGACY_LAUNCHER AND EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
  set(_eom_saved_required_link_options "${CMAKE_REQUIRED_LINK_OPTIONS}")
  list(APPEND CMAKE_REQUIRED_LINK_OPTIONS "-Wl,-platform_version,macos,11.0,12.3")
  check_c_source_compiles("int main(void){ return 0; }" EOM_X18_LEGACY_LINK_SUPPORTED)
  set(CMAKE_REQUIRED_LINK_OPTIONS "${_eom_saved_required_link_options}")
  if(EOM_X18_LEGACY_LINK_SUPPORTED)
    add_executable(eom_legacy_cli src/bin/eom/main.c)
    set_target_properties(eom_legacy_cli PROPERTIES OUTPUT_NAME eom-legacy)
    target_link_libraries(eom_legacy_cli PRIVATE eom "-framework CoreFoundation" "-lobjc")
    target_link_options(eom_legacy_cli PRIVATE "-Wl,-platform_version,macos,11.0,12.3")
    if(EOM_ENABLE_HVF)
      target_compile_definitions(eom_legacy_cli PRIVATE EOM_ENABLE_HVF=1)
      target_include_directories(eom_legacy_cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    endif()
    # fixlibs modifies shared bundled dylibs; serialize the two link steps.
    add_dependencies(eom_legacy_cli eom_cli)
    add_custom_command(TARGET eom_legacy_cli POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:eom_legacy_cli>/lib
      COMMAND sh ${CMAKE_SOURCE_DIR}/scripts/fixlibs.sh $<TARGET_FILE_DIR:eom_legacy_cli> eom-legacy
      COMMAND codesign --force --sign - --entitlements
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/entitlements.plist"
        "$<TARGET_FILE:eom_legacy_cli>"
      VERBATIM)
  else()
    message(STATUS "ElfOnMac: legacy SDK linker option unavailable; runtime will fall back to rewrite")
  endif()
endif()

# Optional Unicorn guests; use a host-architecture SDK for each slice.
set(EOM_UNICORN_ROOT "" CACHE PATH "Unicorn 2 SDK for the selected host architecture")
if(TARGET eom)
  target_sources(eom PRIVATE src/lib/eom/engine/unicorn_guest.c)
  if(EOM_UNICORN_ROOT)
    find_library(EOM_UNICORN_LIBRARY NAMES unicorn unicorn.2
      PATHS "${EOM_UNICORN_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    target_include_directories(eom PRIVATE "${EOM_UNICORN_ROOT}/include")
    target_link_libraries(eom PRIVATE "${EOM_UNICORN_LIBRARY}")
    target_compile_definitions(eom PRIVATE EOM_UNICORN=1)
  endif()
endif()
