# Guest modules: Linux ELF shims built for the guest ISA and grouped under
# modules/{gpu,va,libc}. The shims are compiled with the host clang targeting
# the guest and linked with the guest ld.bfd through the freshly built
# ElfOnMac, so no external zig toolchain is needed.
#
# Targets:
#   modules-gpu   GL/EGL/Vulkan/OpenAL/OpenCL shims
#   modules-va    VA-API driver + libva-drm shim
#   modules-libc  link-time libc provider generated from the bridge symbol list
#   modules       all of the above
#
# Relevant variables:
#   EOM_GUEST_ROOT     guest rootfs (default: matching assets/eom-alpine*)
#   EOM_GUEST_TARGET   clang target triple (default: derived from the host build)
#   EOM_MODULES_DIR    output directory (default: <build>/modules)

option(EOM_GUEST_MODULES_IN_ALL "Build the guest modules as part of 'all'" OFF)

set(EOM_MODULES_DIR "${CMAKE_BINARY_DIR}/modules" CACHE PATH
    "Directory for the guest modules (gpu/va/libc)")

if(NOT EOM_GUEST_TARGET)
  if(EOM_ARCH MATCHES "x86_64|AMD64|amd64")
    set(EOM_GUEST_TARGET "x86_64-linux-musl")
  elseif(EOM_ARCH MATCHES "arm64|aarch64|AARCH64")
    set(EOM_GUEST_TARGET "aarch64-linux-musl")
  endif()
endif()

if(NOT EOM_GUEST_ROOT)
  if(EOM_GUEST_TARGET MATCHES "x86_64")
    set(EOM_GUEST_ROOT "${CMAKE_SOURCE_DIR}/assets/eom-alpine-x64")
  else()
    set(EOM_GUEST_ROOT "${CMAKE_SOURCE_DIR}/assets/eom-alpine")
  endif()
endif()

find_program(EOM_XCRUN xcrun)

if(NOT EOM_XCRUN OR NOT EOM_GUEST_TARGET OR
   NOT EXISTS "${EOM_GUEST_ROOT}/usr/bin/ld.bfd" OR
   NOT EXISTS "${EOM_GUEST_ROOT}/usr/include/dlfcn.h")
  message(STATUS "ElfOnMac: guest modules disabled "
                 "(root '${EOM_GUEST_ROOT}', target '${EOM_GUEST_TARGET}')")
  return()
endif()

message(STATUS "ElfOnMac: guest modules -> ${EOM_MODULES_DIR} "
               "(${EOM_GUEST_TARGET}, root ${EOM_GUEST_ROOT})")

set(EOM_GUEST_CFLAGS -target "${EOM_GUEST_TARGET}" -fPIC -ffreestanding -O2
    -isystem "${EOM_GUEST_ROOT}/usr/include"
    -I "${CMAKE_SOURCE_DIR}/include")
set(EOM_GUEST_BIND "${EOM_MODULES_DIR}:/mnt/eom-modules")
set(EOM_GUEST_LINK
    $<TARGET_FILE:ElfOnMac> --root "${EOM_GUEST_ROOT}" --bind "${EOM_GUEST_BIND}"
    /usr/bin/ld.bfd -shared -z max-page-size=16384)

# ---------------------------------------------------------------------------
# modules/gpu
# ---------------------------------------------------------------------------
set(GPU_DIR "${EOM_MODULES_DIR}/gpu")
set(GPU_OBJ "${GPU_DIR}/.obj")
set(GPU_SOURCES
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/gl_shim.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vulkan_shim.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/egl_shim.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/openal_shim.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/opencl_shim.c")
set(GPU_OUTPUTS
    "${GPU_DIR}/libGL.so.1" "${GPU_DIR}/libEGL.so.1" "${GPU_DIR}/libvulkan.so.1"
    "${GPU_DIR}/libopenal.so.1" "${GPU_DIR}/libOpenCL.so.1")

add_custom_command(
  OUTPUT ${GPU_OUTPUTS}
  COMMAND ${CMAKE_COMMAND} -E make_directory "${GPU_DIR}" "${GPU_OBJ}"
  COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS}
          -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/gl_shim.c" -o "${GPU_OBJ}/gl_shim.o"
  COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS}
          -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vulkan_shim.c" -o "${GPU_OBJ}/vulkan_shim.o"
  COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS}
          -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/egl_shim.c" -o "${GPU_OBJ}/egl_shim.o"
  COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS}
          -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/openal_shim.c" -o "${GPU_OBJ}/openal_shim.o"
  COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS}
          -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/opencl_shim.c" -o "${GPU_OBJ}/opencl_shim.o"
  COMMAND ${EOM_GUEST_LINK} -soname libGL.so.1
          -o /mnt/eom-modules/gpu/libGL.so.1 /mnt/eom-modules/gpu/.obj/gl_shim.o
  COMMAND ${EOM_GUEST_LINK} -soname libEGL.so.1
          -o /mnt/eom-modules/gpu/libEGL.so.1 /mnt/eom-modules/gpu/.obj/egl_shim.o
  COMMAND ${EOM_GUEST_LINK} -soname libvulkan.so.1
          -o /mnt/eom-modules/gpu/libvulkan.so.1 /mnt/eom-modules/gpu/.obj/vulkan_shim.o
  COMMAND ${EOM_GUEST_LINK} -soname libopenal.so.1
          -o /mnt/eom-modules/gpu/libopenal.so.1 /mnt/eom-modules/gpu/.obj/openal_shim.o
  COMMAND ${EOM_GUEST_LINK} -soname libOpenCL.so.1
          -o /mnt/eom-modules/gpu/libOpenCL.so.1 /mnt/eom-modules/gpu/.obj/opencl_shim.o
  COMMAND ${CMAKE_COMMAND} -E create_symlink libGL.so.1 "${GPU_DIR}/libGL.so"
  COMMAND ${CMAKE_COMMAND} -E create_symlink libEGL.so.1 "${GPU_DIR}/libEGL.so"
  COMMAND ${CMAKE_COMMAND} -E create_symlink libvulkan.so.1 "${GPU_DIR}/libvulkan.so"
  COMMAND ${CMAKE_COMMAND} -E create_symlink libopenal.so.1 "${GPU_DIR}/libopenal.so"
  COMMAND ${CMAKE_COMMAND} -E create_symlink libOpenCL.so.1 "${GPU_DIR}/libOpenCL.so"
  COMMAND ${CMAKE_COMMAND} -E create_symlink libGL.so.1 "${GPU_DIR}/libGLESv2.so.2"
  # Epoxy (GDK/xfwm4) looks GLX up through libGLX.so.0 and libOpenGL.so.0.
  # They are the same shim image, not copies: two copies would duplicate the
  # shim's global GL/GLX state.
  COMMAND ${CMAKE_COMMAND} -E create_symlink libGL.so.1 "${GPU_DIR}/libGLX.so.0"
  COMMAND ${CMAKE_COMMAND} -E create_symlink libGL.so.1 "${GPU_DIR}/libOpenGL.so.0"
  DEPENDS ${GPU_SOURCES} ElfOnMac
  COMMENT "Building guest GPU modules (modules/gpu)"
  VERBATIM)
add_custom_target(modules-gpu DEPENDS ${GPU_OUTPUTS})

# ---------------------------------------------------------------------------
# modules/va
# ---------------------------------------------------------------------------
set(VA_DIR "${EOM_MODULES_DIR}/va")
set(VA_OBJ "${VA_DIR}/.obj")
set(VA_SOURCES
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_shim.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_drm_shim.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_wayland_shim.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_h264.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_hevc.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_vp9.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_av1.c"
    "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_jpeg.c")

if(EXISTS "${EOM_GUEST_ROOT}/usr/lib/libva.so.2" AND
   EXISTS "${EOM_GUEST_ROOT}/usr/include/va/va_backend.h")
  add_custom_command(
    OUTPUT "${VA_DIR}/elfonmac_drv_video.so" "${VA_DIR}/libva-drm.so.2"
           "${VA_DIR}/libva-wayland.so.2"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${VA_DIR}" "${VA_OBJ}"
    COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS} -Wall -Wextra
            -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_shim.c" -o "${VA_OBJ}/vaapi_shim.o"
    COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS} -Wall -Wextra
            -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_drm_shim.c" -o "${VA_OBJ}/vaapi_drm_shim.o"
    COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS} -Wall -Wextra
            -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_wayland_shim.c"
            -o "${VA_OBJ}/vaapi_wayland_shim.o"
    COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS} -Wall -Wextra
            -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_h264.c" -o "${VA_OBJ}/vaapi_h264.o"
    COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS} -Wall -Wextra
            -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_hevc.c" -o "${VA_OBJ}/vaapi_hevc.o"
    COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS} -Wall -Wextra
            -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_vp9.c" -o "${VA_OBJ}/vaapi_vp9.o"
    COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS} -Wall -Wextra
            -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_av1.c" -o "${VA_OBJ}/vaapi_av1.o"
    COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS} -Wall -Wextra
            -c "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/vaapi_jpeg.c" -o "${VA_OBJ}/vaapi_jpeg.o"
    COMMAND ${EOM_GUEST_LINK} -o /mnt/eom-modules/va/elfonmac_drv_video.so
            /mnt/eom-modules/va/.obj/vaapi_shim.o /mnt/eom-modules/va/.obj/vaapi_h264.o
            /mnt/eom-modules/va/.obj/vaapi_hevc.o /mnt/eom-modules/va/.obj/vaapi_vp9.o
            /mnt/eom-modules/va/.obj/vaapi_av1.o /mnt/eom-modules/va/.obj/vaapi_jpeg.o
    COMMAND ${EOM_GUEST_LINK} -soname libva-drm.so.2
            -o /mnt/eom-modules/va/libva-drm.so.2
            /mnt/eom-modules/va/.obj/vaapi_drm_shim.o /usr/lib/libva.so.2
    COMMAND ${EOM_GUEST_LINK} -soname libva-wayland.so.2
            -o /mnt/eom-modules/va/libva-wayland.so.2
            /mnt/eom-modules/va/.obj/vaapi_wayland_shim.o /usr/lib/libva.so.2
    DEPENDS ${VA_SOURCES} ElfOnMac
    COMMENT "Building guest VA-API modules (modules/va)"
    VERBATIM)
  add_custom_target(modules-va DEPENDS
                    "${VA_DIR}/elfonmac_drv_video.so" "${VA_DIR}/libva-drm.so.2"
                    "${VA_DIR}/libva-wayland.so.2")
else()
  message(STATUS "ElfOnMac: modules/va skipped (libva-dev not in the guest root)")
  add_custom_target(modules-va)
endif()

# ---------------------------------------------------------------------------
# modules/libc
# ---------------------------------------------------------------------------
# The libc bridge lives inside the launcher; the guest-facing module is the
# link-time provider generated from the same symbol list the bridge serves.
set(LIBC_DIR "${EOM_MODULES_DIR}/libc")
set(LIBC_DEF "${CMAKE_SOURCE_DIR}/src/lib/eom/bind/libc/libc_stub_symbols.def")
file(READ "${LIBC_DEF}" _libc_def)
string(REGEX MATCHALL "X\\(([A-Za-z_][A-Za-z0-9_]*)\\)" _libc_entries "${_libc_def}")
set(_libc_source "/* Generated from libc_stub_symbols.def: link-time libc provider. */\n")
foreach(_entry IN LISTS _libc_entries)
  string(REGEX REPLACE "^X\\(([A-Za-z_][A-Za-z0-9_]*)\\)$" "\\1" _symbol "${_entry}")
  string(APPEND _libc_source "void ${_symbol}(void) {}\n")
endforeach()
file(WRITE "${EOM_MODULES_DIR}/libc/libc_stub_exports.c" "${_libc_source}")

add_custom_command(
  OUTPUT "${LIBC_DIR}/libc.so.6"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${LIBC_DIR}" "${LIBC_DIR}/.obj"
  COMMAND "${EOM_XCRUN}" clang ${EOM_GUEST_CFLAGS} -fno-builtin -nostdlib
          -c "${LIBC_DIR}/libc_stub_exports.c" -o "${LIBC_DIR}/.obj/libc_stub_exports.o"
  COMMAND ${EOM_GUEST_LINK} -soname libc.so.6
          -o /mnt/eom-modules/libc/libc.so.6 /mnt/eom-modules/libc/.obj/libc_stub_exports.o
  DEPENDS "${LIBC_DIR}/libc_stub_exports.c" "${LIBC_DEF}" ElfOnMac
  COMMENT "Building guest libc module (modules/libc)"
  VERBATIM)
add_custom_target(modules-libc DEPENDS "${LIBC_DIR}/libc.so.6")

# ---------------------------------------------------------------------------
# aggregate
# ---------------------------------------------------------------------------
if(EOM_GUEST_MODULES_IN_ALL)
  add_custom_target(modules ALL DEPENDS modules-gpu modules-va modules-libc)
else()
  add_custom_target(modules DEPENDS modules-gpu modules-va modules-libc)
endif()
