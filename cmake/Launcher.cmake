set(COMMON_SOURCES
  src/core/main.c
  src/core/os.c
  src/core/linux_syscalls.c
  src/fs/linuxfs.c
  src/threads/threading.c
  src/core/guest_shared_futex.c
  src/graphics/opengl.c
  elf/dynload.c
  elf/elf_reloc.c
  src/graphics/glsw.c
  src/net/nethelper.c
  src/helpers/dumphelper.c
  src/net/netlink.c
  src/helpers/host_compat.c
  src/fs/guest_paths.c
  elf/libc_stub.c
  elf/libc_stub_start.S
  src/core/guest_vm.c
  src/core/guest_limits.c
  src/core/guest_exec.c
  src/core/guest_process.c
  src/core/guest_cred.c
  src/core/guest_cred_wire.c
  src/core/guest_stack.c
  src/core/x18_rewrite.c
  src/core/mach_demand.c
  src/core/guest_fcntl.c
  elf/stub_alloc.c
  elf/libc_stub_link.c
)

# Keep bundled dylibs beside the executable in build/lib.
set(CMAKE_MACOSX_RPATH ON)
set(CMAKE_INSTALL_RPATH "@loader_path/lib")
set(CMAKE_BUILD_RPATH "@loader_path/lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)

if(EOM_ARCH MATCHES "x86_64|AMD64|amd64")
  message(STATUS "ElfOnMac: x86-64 target (C JIT, minimal assembly)")
  set(ARCH_SOURCES arch/amd64/syscall.c src/core/guest_x86_emit.c
                   arch/amd64/libc_jump.s)
elseif(EOM_ARCH MATCHES "arm64|aarch64|AARCH64")
  message(STATUS "ElfOnMac: ARM64 target (assembly trampolines)")
  enable_language(ASM)
  set(ARCH_SOURCES arch/arm64/syscall.c arch/arm64/hooks.s
                   arch/arm64/libc_jump.s)
else()
  message(FATAL_ERROR "Unsupported architecture: ${EOM_ARCH}")
endif()

add_executable(ElfOnMac ${COMMON_SOURCES} ${ARCH_SOURCES})
target_compile_definitions(ElfOnMac PRIVATE EOM_VERSION="${PROJECT_VERSION}")

include(CheckSymbolExists)
check_symbol_exists(pipe2 "unistd.h;fcntl.h" EOM_HAVE_PIPE2)
if(EOM_HAVE_PIPE2)
  target_compile_definitions(ElfOnMac PRIVATE EOM_HAVE_PIPE2=1)
endif()

# Capstone is used by the x86-64 JIT and by the arm64 x18 rewriter.
find_path(CAPSTONE_INCLUDE_DIR capstone/capstone.h PATHS /opt/local/include /opt/homebrew/include /usr/local/include)
find_library(CAPSTONE_LIBRARY capstone PATHS /opt/local/lib /opt/homebrew/lib /usr/local/lib)
if(NOT CAPSTONE_INCLUDE_DIR OR NOT CAPSTONE_LIBRARY)
  message(FATAL_ERROR "Capstone not found (brew install capstone or sudo port install capstone)")
endif()
target_include_directories(ElfOnMac PRIVATE ${CAPSTONE_INCLUDE_DIR})
target_link_libraries(ElfOnMac PRIVATE ${CAPSTONE_LIBRARY})


target_compile_options(ElfOnMac PRIVATE
  -Wall -Wextra -g
  -Wno-deprecated-declarations
  -Wno-int-conversion
)

target_include_directories(ElfOnMac PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include /opt/local/include)

# Graphics bridge: macOS OpenGL.framework and X11 (XQuartz).
# Prefer real X11 installations to the SDK's Tk.framework stub.
find_path(X11_INCLUDE_DIR X11/Xlib.h PATHS /opt/local/include /opt/homebrew/include /usr/local/include /opt/X11/include /usr/X11/include NO_DEFAULT_PATH)
if(NOT X11_INCLUDE_DIR)
  find_path(X11_INCLUDE_DIR X11/Xlib.h PATHS /opt/local/include /opt/homebrew/include /usr/X11/include)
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
find_library(X11_LIBRARY X11 PATHS /opt/local/lib /opt/homebrew/lib /opt/X11/lib /usr/X11/lib /usr/local/lib)
if(NOT X11_LIBRARY)
  message(FATAL_ERROR "libX11 not found; install libx11 or XQuartz")
endif()
if(X11_INCLUDE_DIR)
  target_include_directories(ElfOnMac PRIVATE ${X11_INCLUDE_DIR})
endif()
find_path(X11_PROTO_INCLUDE_DIR X11/X.h
  PATHS /opt/homebrew/opt/xorgproto/include /usr/local/opt/xorgproto/include
        /opt/local/include /opt/X11/include /opt/homebrew/include /usr/local/include
  NO_DEFAULT_PATH)
if(NOT X11_PROTO_INCLUDE_DIR)
  message(FATAL_ERROR "X11 protocol headers missing (install xorgproto)")
endif()
target_include_directories(ElfOnMac PRIVATE ${X11_PROTO_INCLUDE_DIR})
# Expose guest GL headers to host graphics code, but never shadow real X11 headers.
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/hostinclude)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/modules/include/GL DESTINATION ${CMAKE_BINARY_DIR}/hostinclude)
target_include_directories(ElfOnMac PRIVATE ${CMAKE_BINARY_DIR}/hostinclude)
target_link_libraries(ElfOnMac PRIVATE "-framework OpenGL")
target_link_libraries(ElfOnMac PRIVATE ${X11_LIBRARY})

# Preserve the @loader_path/lib install-name scheme after linking.
add_custom_command(TARGET ElfOnMac POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:ElfOnMac>/lib
  COMMAND sh ${CMAKE_SOURCE_DIR}/scripts/fixlibs.sh $<TARGET_FILE_DIR:ElfOnMac>
  COMMENT "Adjusting dylib install names for @loader_path"
  VERBATIM)

