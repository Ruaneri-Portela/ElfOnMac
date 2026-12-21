# Host-only regression targets; no guest ELF is executed here.
find_package(Threads REQUIRED)

function(eom_regression name)
  add_executable(${name}_test ${ARGN})
  target_include_directories(${name}_test PRIVATE
    "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/include")
  target_compile_features(${name}_test PRIVATE c_std_11)
  target_compile_options(${name}_test PRIVATE -UNDEBUG)
  target_link_libraries(${name}_test PRIVATE Threads::Threads)
  if(EOM_TEST_SANITIZERS)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
      message(FATAL_ERROR "EOM_TEST_SANITIZERS requires Clang or GCC")
    endif()
    target_compile_options(${name}_test PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(${name}_test PRIVATE -fsanitize=address,undefined)
  endif()
  add_test(NAME ${name}_regression COMMAND ${name}_test)
  set_tests_properties(${name}_regression PROPERTIES TIMEOUT 30)
endfunction()

set(EOM_ROOT "${PROJECT_SOURCE_DIR}")
set(EOM_CORE "${EOM_ROOT}/src/lib/core")

eom_regression(threading threading_test.c ${EOM_ROOT}/src/lib/proc/threading.c)
eom_regression(libc_stub_pure libc_stub_pure_test.c)
eom_regression(libc_stat_abi libc_stat_abi_test.c)
eom_regression(stub_alloc stub_alloc_test.c ${EOM_ROOT}/src/lib/bind/libc/allocator.c)
eom_regression(guest_shared_futex guest_shared_futex_test.c ${EOM_ROOT}/src/lib/proc/shared_futex.c)
eom_regression(guest_fcntl guest_fcntl_test.c ${EOM_ROOT}/src/lib/fs/fcntl_flags.c)
eom_regression(guest_trap guest_trap_test.c)
eom_regression(guest_stack guest_stack_test.c ${EOM_ROOT}/src/lib/core/stack.c)
eom_regression(guest_cred_exec guest_cred_wire_test.c ${EOM_ROOT}/src/lib/proc/credentials_wire.c)
eom_regression(guest_cred guest_cred_test.c ${EOM_ROOT}/src/lib/proc/credentials.c)
eom_regression(guest_process guest_process_test.c ${EOM_ROOT}/src/lib/proc/process.c)
eom_regression(guest_exec guest_exec_test.c ${EOM_ROOT}/src/lib/proc/exec.c)
eom_regression(guest_limits guest_limits_test.c
  ${EOM_ROOT}/src/lib/sys/resource_limits.c
  ${EOM_ROOT}/src/lib/proc/root_session.c)
eom_regression(guest_root_session guest_root_session_test.c
  ${EOM_ROOT}/src/lib/sys/resource_limits.c
  ${EOM_ROOT}/src/lib/proc/root_session.c)
eom_regression(guest_vm guest_vm_test.c ${EOM_ROOT}/src/lib/sys/virtual_memory.c)
eom_regression(lfs_cursor lfs_cursor_test.c)
eom_regression(guest_paths guest_paths_test.c ${EOM_ROOT}/src/lib/fs/path_resolver.c)
eom_regression(network_policy network_policy_test.c
  ${EOM_ROOT}/src/lib/net/interface_policy.c)
eom_regression(abstract_unix abstract_unix_test.c ${EOM_ROOT}/src/lib/net/abstract_unix.c)
eom_regression(peer_channel peer_channel_test.c ${EOM_ROOT}/src/lib/proc/peer_channel.c)
eom_regression(ldt_probe ldt_probe_test.c ${EOM_ROOT}/src/lib/engine/native/amd64/fs_ldt.c)
eom_regression(aot_cache aot_cache_test.c ${EOM_ROOT}/src/lib/engine/native/amd64/aot_cache.c)
eom_regression(host_compat host_compat_test.c ${EOM_ROOT}/src/lib/sys/host_compat.c)
eom_regression(elf_reloc elf_reloc_test.c ${EOM_ROOT}/src/lib/core/elf/relocation.c)
eom_regression(dynload dynload_test.c dynload_tls_stub.c ${EOM_ROOT}/src/lib/core/elf/dynamic_loader.c ${EOM_ROOT}/src/lib/core/elf/relocation.c)
eom_regression(software_gl software_gl_test.c ${EOM_ROOT}/src/lib/bind/graphics/software_renderer.c)
target_link_libraries(software_gl_test PRIVATE m)
if(X11_INCLUDE_DIR AND X11_LIBRARY AND XEXT_LIBRARY)
  eom_regression(x11_present x11_present_test.c
    ${EOM_ROOT}/src/lib/bind/graphics/x11_present.c
    ${EOM_ROOT}/src/lib/bind/graphics/gpu_caps.c)
  target_include_directories(x11_present_test PRIVATE
    ${X11_INCLUDE_DIR} ${X11_PROTO_INCLUDE_DIR}
    ${EOM_ROOT}/src/lib/bind/graphics)
  target_link_libraries(x11_present_test PRIVATE ${X11_LIBRARY} ${XEXT_LIBRARY})
  if(XCB_INCLUDE_DIR AND XCB_LIBRARY AND XCB_SHM_LIBRARY)
    target_compile_definitions(x11_present_test PRIVATE EOM_HAVE_XCB_SHM=1)
    target_include_directories(x11_present_test PRIVATE ${XCB_INCLUDE_DIR})
    target_link_libraries(x11_present_test PRIVATE ${XCB_LIBRARY} ${XCB_SHM_LIBRARY})
  endif()
endif()
eom_regression(opencl_handles opencl_handles_test.c
  ${EOM_ROOT}/src/lib/bind/graphics/opencl_handles.c)
if(APPLE)
  find_package(Vulkan QUIET)
  if(Vulkan_FOUND)
    eom_regression(vulkan_host_probe vulkan_host_probe.c)
    target_link_libraries(vulkan_host_probe_test PRIVATE Vulkan::Vulkan)
    set_tests_properties(vulkan_host_probe_regression PROPERTIES
      SKIP_RETURN_CODE 77)
  endif()
  eom_regression(vulkan_dispatch vulkan_dispatch_test.c
    ${EOM_ROOT}/src/lib/bind/graphics/vulkan.c
    ${EOM_ROOT}/src/lib/bind/graphics/macos_window.m
    ${EOM_ROOT}/src/lib/bind/graphics/opencl_memory.c)
  target_link_libraries(vulkan_dispatch_test PRIVATE
    "-framework AppKit" "-framework QuartzCore" "-framework Metal")
  eom_regression(opencl_memory opencl_memory_test.c
    ${EOM_ROOT}/src/lib/bind/graphics/opencl_memory.c)
  eom_regression(opencl_dispatch opencl_dispatch_test.c
    ${EOM_ROOT}/src/lib/bind/graphics/opencl.c
    ${EOM_ROOT}/src/lib/bind/graphics/opencl_handles.c
    ${EOM_ROOT}/src/lib/bind/graphics/opencl_memory.c)
  target_link_libraries(opencl_dispatch_test PRIVATE "-framework OpenCL")
  eom_regression(video_toolbox video_toolbox_test.c ${EOM_ROOT}/src/lib/bind/graphics/video_toolbox.c)
  target_link_libraries(video_toolbox_test PRIVATE
    "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo" "-framework CoreFoundation")
  set_tests_properties(video_toolbox_regression PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(EOM_ARCH MATCHES "^(x86_64|AMD64|amd64)$")
  eom_regression(guest_x86_emit guest_x86_emit_test.c ${EOM_ROOT}/src/lib/engine/native/amd64/emitter.c)
endif()

find_program(EOM_PYTHON3 python3)
if(EOM_PYTHON3)
  add_test(NAME guest_supervisor_regression
    COMMAND "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/supervisor_test.py")
  set_tests_properties(guest_supervisor_regression PROPERTIES TIMEOUT 30)
  add_test(NAME guest_service_regression
    COMMAND "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/service_test.py")
  set_tests_properties(guest_service_regression PROPERTIES TIMEOUT 30)
endif()

eom_regression(hvf_memory hvf_memory_test.c ${EOM_ROOT}/src/lib/engine/hvf/arm64/memory.c)

eom_regression(hvf_descriptors hvf_descriptors_test.c ${EOM_ROOT}/src/lib/engine/hvf/arm64/descriptors.c ${EOM_ROOT}/src/lib/sys/host_compat.c ${EOM_ROOT}/src/lib/fs/fcntl_flags.c)

eom_regression(hvf_image hvf_image_test.c ${EOM_ROOT}/src/lib/engine/hvf/arm64/image.c)


eom_regression(guest_iov guest_iov_test.c ${EOM_ROOT}/src/lib/syscall/vectored_io.c)

eom_regression(hvf_trap hvf_trap_test.c)

# The legacy software GL renderer is portable and does not require X11.
eom_regression(gl_software gl_software_test.c ${EOM_ROOT}/src/lib/bind/graphics/software_renderer.c)
if(NOT APPLE)
  target_link_libraries(gl_software_test PRIVATE m)
endif()

# Native GLX backend against the stock XQuartz server. Skips (77) when no
# display is available; CI without XQuartz therefore stays green.
if(APPLE AND X11_LIBRARY)
  eom_regression(glx_native glx_native_test.c
    ${EOM_ROOT}/src/lib/bind/graphics/glx_backend.c
    ${EOM_ROOT}/src/lib/bind/graphics/gpu_caps.c
    ${EOM_ROOT}/src/lib/bind/graphics/x11_present.c)
  target_include_directories(glx_native_test PRIVATE ${X11_INCLUDE_DIR}
    ${EOM_ROOT}/src/lib/bind/graphics ${CMAKE_BINARY_DIR}/hostinclude)
  target_link_libraries(glx_native_test PRIVATE ${X11_LIBRARY} ${XEXT_LIBRARY}
    "-framework OpenGL" "-framework IOSurface" "-framework CoreFoundation")
  set_tests_properties(glx_native_regression PROPERTIES SKIP_RETURN_CODE 77)
endif()

# IOSurface <-> GL <-> Metal interoperability. Headless: needs CGL and a GPU,
# not an X server. Skips (77) where the frameworks are unavailable.
if(APPLE)
  eom_regression(gpu_interop gpu_interop_test.m)
  target_link_libraries(gpu_interop_test PRIVATE
    "-framework OpenGL" "-framework IOSurface" "-framework Metal"
    "-framework CoreFoundation")
  set_tests_properties(gpu_interop_regression PROPERTIES SKIP_RETURN_CODE 77)

  # NV12 (VideoToolbox layout) -> Metal GPU conversion -> BGRA IOSurface.
  eom_regression(va_nv12_metal va_nv12_metal_test.m)
  target_link_libraries(va_nv12_metal_test PRIVATE
    "-framework Metal" "-framework IOSurface" "-framework CoreVideo"
    "-framework CoreFoundation" "-framework Foundation")
  set_tests_properties(va_nv12_metal_regression PROPERTIES SKIP_RETURN_CODE 77)
endif()

# The legacy syscall shim currently targets Linux amd64 only.
if(EOM_ARCH MATCHES "^(x86_64|AMD64|amd64)$")
  eom_regression(glx_abi glx_abi_test.c ${EOM_ROOT}/src/lib/bind/gl_shim.c)
  target_include_directories(glx_abi_test PRIVATE "${EOM_ROOT}/src/lib/bind/include")
  # Host-side ABI test: the guest syscall transport cannot run on macOS.
  target_compile_definitions(glx_abi_test PRIVATE EOM_GL_SHIM_HOST_TEST)
endif()

# Device-free OpenAL ABI and extension allowlist regression.
add_library(openal_mock SHARED openal_mock.c)
target_include_directories(openal_mock PRIVATE "${PROJECT_SOURCE_DIR}")
add_executable(openal_bridge_test openal_bridge_test.c ${EOM_ROOT}/src/lib/bind/audio/openal_bridge.c)
target_include_directories(openal_bridge_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_compile_features(openal_bridge_test PRIVATE c_std_11)
target_compile_options(openal_bridge_test PRIVATE -UNDEBUG)
target_link_libraries(openal_bridge_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
add_test(NAME openal_bridge_regression COMMAND openal_bridge_test $<TARGET_FILE:openal_mock>)
set_tests_properties(openal_bridge_regression PROPERTIES TIMEOUT 30)

# Guest wrapper regression; no GPU/driver is required.
find_path(EOM_VULKAN_HEADERS vulkan/vulkan.h
  HINTS "$ENV{VULKAN_SDK}/include" /opt/homebrew/include /opt/local/include /usr/local/include)
if(EOM_VULKAN_HEADERS)
  eom_regression(vulkan_shim vulkan_shim_test.c
    ${EOM_ROOT}/src/lib/bind/vulkan_native_shim.c)
  target_include_directories(vulkan_shim_test PRIVATE ${EOM_VULKAN_HEADERS})
  target_compile_definitions(vulkan_shim_test PRIVATE EOM_VK_TEST_TRANSPORT=1)
  # Vulkan -> IOSurface -> Metal import (VK_EXT_metal_objects). Skips (77)
  # without an ICD that supports it; KosmicKrisp does not, MoltenVK does.
  find_library(VULKAN_LIBRARY vulkan PATHS /opt/homebrew/lib /opt/local/lib /usr/local/lib)
  if(APPLE AND VULKAN_LIBRARY)
    eom_regression(gpu_vulkan_interop gpu_vulkan_interop_test.m)
    target_include_directories(gpu_vulkan_interop_test PRIVATE ${EOM_VULKAN_HEADERS})
    target_link_libraries(gpu_vulkan_interop_test PRIVATE ${VULKAN_LIBRARY}
      "-framework IOSurface" "-framework Metal" "-framework CoreFoundation")
    set_tests_properties(gpu_vulkan_interop_regression PROPERTIES SKIP_RETURN_CODE 77)
  endif()
endif()
