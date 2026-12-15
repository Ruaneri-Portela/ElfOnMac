cmake_minimum_required(VERSION 3.10.0)
project(ElfOnMac VERSION 0.2.0 LANGUAGES C ASM)

if(NOT APPLE)
  message(FATAL_ERROR "ElfOnMac requires a macOS target")
endif()

# Source selection must follow the target, not the build host.
set(EOM_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
if(CMAKE_OSX_ARCHITECTURES)
  list(LENGTH CMAKE_OSX_ARCHITECTURES EOM_ARCH_COUNT)
  if(NOT EOM_ARCH_COUNT EQUAL 1)
    message(FATAL_ERROR "Build arm64 and x86_64 separately; universal builds are not supported")
  endif()
  set(EOM_ARCH "${CMAKE_OSX_ARCHITECTURES}")
endif()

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
  guest_vm.c
  guest_limits.c
  src/core/guest_exec.c
  src/core/guest_process.c
  src/core/guest_cred.c
  src/core/guest_cred_wire.c
  src/core/guest_stack.c
  src/core/guest_fcntl.c
  elf/stub_alloc.c
  elf/libc_stub_link.c
)

# Portabilidade: as dylibs ficam em build/lib junto do executavel.
set(CMAKE_MACOSX_RPATH ON)
set(CMAKE_INSTALL_RPATH "@loader_path/lib")
set(CMAKE_BUILD_RPATH "@loader_path/lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)

if(EOM_ARCH MATCHES "x86_64|AMD64|amd64")
  message(STATUS "ElfOnMac: alvo x86-64 (JIT em C, asm minimo)")
  set(ARCH_SOURCES arch/amd64/syscall.c src/core/guest_x86_emit.c)
elseif(EOM_ARCH MATCHES "arm64|aarch64|AARCH64")
  message(STATUS "ElfOnMac: alvo ARM64 (trampolines em assembly)")
  enable_language(ASM)
  set(ARCH_SOURCES arch/arm64/syscall.c arch/arm64/hooks.s)
else()
  message(FATAL_ERROR "Arquitetura nao suportada: ${EOM_ARCH}")
endif()

add_executable(ElfOnMac ${COMMON_SOURCES} ${ARCH_SOURCES})

include(CheckSymbolExists)
check_symbol_exists(pipe2 "unistd.h;fcntl.h" EOM_HAVE_PIPE2)
if(EOM_HAVE_PIPE2)
  target_compile_definitions(ElfOnMac PRIVATE EOM_HAVE_PIPE2=1)
endif()

if(EOM_ARCH MATCHES "x86_64|AMD64|amd64")
  find_path(CAPSTONE_INCLUDE_DIR capstone/capstone.h PATHS /opt/local/include /opt/homebrew/include /usr/local/include)
  find_library(CAPSTONE_LIBRARY capstone PATHS /opt/local/lib /opt/homebrew/lib /usr/local/lib)
  if(NOT CAPSTONE_INCLUDE_DIR OR NOT CAPSTONE_LIBRARY)
    message(FATAL_ERROR "Capstone nao encontrado (brew install capstone ou sudo port install capstone)")
  endif()
  target_include_directories(ElfOnMac PRIVATE ${CAPSTONE_INCLUDE_DIR})
  target_link_libraries(ElfOnMac PRIVATE ${CAPSTONE_LIBRARY})
endif()


target_compile_options(ElfOnMac PRIVATE
  -Wall -Wextra -g
  -Wno-deprecated-declarations
  -Wno-int-conversion
)

target_include_directories(ElfOnMac PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include /opt/local/include)

# Modulo OpenGL: shim para o OpenGL.framework do macOS + X11 (XQuartz).
# NO_DEFAULT_PATH primeiro: sem ele o find_path casa o stub X11/Xlib.h do
# Tk.framework do SDK (sem XOpenDisplay) antes dos prefixes reais.
find_path(X11_INCLUDE_DIR X11/Xlib.h PATHS /opt/local/include /opt/homebrew/include /usr/local/include /opt/X11/include /usr/X11/include NO_DEFAULT_PATH)
if(NOT X11_INCLUDE_DIR)
  find_path(X11_INCLUDE_DIR X11/Xlib.h PATHS /opt/local/include /opt/homebrew/include /usr/X11/include)
endif()
if(NOT X11_INCLUDE_DIR)
  message(FATAL_ERROR "X11 headers nao encontrados (brew install libx11 ou sudo port install xorg-libX11)")
endif()
if(X11_INCLUDE_DIR)
  file(STRINGS "${X11_INCLUDE_DIR}/X11/Xlib.h" _elfonmac_xlib_content REGEX "XOpenDisplay")
  if(NOT _elfonmac_xlib_content)
    message(FATAL_ERROR "X11 headers invalidos em ${X11_INCLUDE_DIR} (Xlib.h sem XOpenDisplay; stub do Tk.framework?). Instale libX11: brew install libx11  ou  sudo port install xorg-libX11")
  endif()
endif()
find_library(X11_LIBRARY X11 PATHS /opt/local/lib /opt/homebrew/lib /opt/X11/lib /usr/X11/lib /usr/local/lib)
if(NOT X11_LIBRARY)
  message(FATAL_ERROR "libX11 nao encontrada; instale libx11 ou XQuartz")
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
# GLX (apenas header) precisa ser visível ao host, mas os headers X11
# falsos de modules/ nao devem sombrear os reais do Homebrew.
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/hostinclude)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/modules/include/GL DESTINATION ${CMAKE_BINARY_DIR}/hostinclude)
target_include_directories(ElfOnMac PRIVATE ${CMAKE_BINARY_DIR}/hostinclude)
target_link_libraries(ElfOnMac PRIVATE "-framework OpenGL")
target_link_libraries(ElfOnMac PRIVATE ${X11_LIBRARY})

# Apos linkar, reescreve install names para @loader_path/lib (portabilidade).
add_custom_command(TARGET ElfOnMac POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:ElfOnMac>/lib
  COMMAND sh ${CMAKE_SOURCE_DIR}/scripts/fixlibs.sh $<TARGET_FILE_DIR:ElfOnMac>
  COMMENT "Ajustando dylibs para @loader_path"
  VERBATIM)

# Host-only regression tests; the guest integration suite remains manual.
include(CTest)
if(BUILD_TESTING)
  find_program(EOM_PYTHON3 python3)
  if(EOM_PYTHON3)
    add_test(NAME guest_supervisor_regression COMMAND "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/supervisor_test.py")
    set_tests_properties(guest_supervisor_regression PROPERTIES TIMEOUT 30)
  endif()
  if(EOM_ARCH MATCHES "^(x86_64|AMD64)$")
    add_executable(guest_x86_emit_test tests/guest_x86_emit_test.c src/core/guest_x86_emit.c)
    target_include_directories(guest_x86_emit_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(guest_x86_emit_test PRIVATE -UNDEBUG)
    add_test(NAME guest_x86_emit_regression COMMAND guest_x86_emit_test)
    set_tests_properties(guest_x86_emit_regression PROPERTIES TIMEOUT 30)
  endif()
  find_package(Threads REQUIRED)
  add_executable(threading_test tests/threading_test.c src/threads/threading.c)
  target_include_directories(threading_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(threading_test PRIVATE -UNDEBUG)
  target_link_libraries(threading_test PRIVATE Threads::Threads)
  add_executable(stub_alloc_test tests/stub_alloc_test.c elf/stub_alloc.c)
  target_include_directories(stub_alloc_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_compile_options(stub_alloc_test PRIVATE -UNDEBUG)
  target_link_libraries(stub_alloc_test PRIVATE Threads::Threads)
  add_test(NAME stub_alloc_regression COMMAND stub_alloc_test)
  set_tests_properties(stub_alloc_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_shared_futex_test tests/guest_shared_futex_test.c src/core/guest_shared_futex.c)
  target_include_directories(guest_shared_futex_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(guest_shared_futex_test PRIVATE -UNDEBUG)
  add_test(NAME guest_shared_futex_regression COMMAND guest_shared_futex_test)
  set_tests_properties(guest_shared_futex_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_fcntl_test tests/guest_fcntl_test.c src/core/guest_fcntl.c)
  target_include_directories(guest_fcntl_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(guest_fcntl_test PRIVATE -UNDEBUG)
  add_test(NAME guest_fcntl_regression COMMAND guest_fcntl_test)
  set_tests_properties(guest_fcntl_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_stack_test tests/guest_stack_test.c src/core/guest_stack.c)
  target_include_directories(guest_stack_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(guest_stack_test PRIVATE -UNDEBUG)
  add_test(NAME guest_stack_regression COMMAND guest_stack_test)
  set_tests_properties(guest_stack_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_cred_wire_test tests/guest_cred_wire_test.c src/core/guest_cred_wire.c)
  target_include_directories(guest_cred_wire_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(guest_cred_wire_test PRIVATE -UNDEBUG)
  add_test(NAME guest_cred_exec_regression COMMAND guest_cred_wire_test)
  set_tests_properties(guest_cred_exec_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_cred_test tests/guest_cred_test.c src/core/guest_cred.c)
  target_include_directories(guest_cred_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(guest_cred_test PRIVATE -UNDEBUG)
  add_test(NAME guest_cred_regression COMMAND guest_cred_test)
  set_tests_properties(guest_cred_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_process_test tests/guest_process_test.c src/core/guest_process.c)
  target_include_directories(guest_process_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(guest_process_test PRIVATE -UNDEBUG)
  add_test(NAME guest_process_regression COMMAND guest_process_test)
  set_tests_properties(guest_process_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_exec_test tests/guest_exec_test.c src/core/guest_exec.c)
  target_include_directories(guest_exec_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(guest_exec_test PRIVATE -UNDEBUG)
  add_test(NAME guest_exec_regression COMMAND guest_exec_test)
  set_tests_properties(guest_exec_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_limits_test tests/guest_limits_test.c guest_limits.c)
  target_include_directories(guest_limits_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_compile_options(guest_limits_test PRIVATE -UNDEBUG)
  target_link_libraries(guest_limits_test PRIVATE Threads::Threads)
  add_test(NAME guest_limits_regression COMMAND guest_limits_test)
  set_tests_properties(guest_limits_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_vm_test tests/guest_vm_test.c guest_vm.c)
  target_include_directories(guest_vm_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_compile_options(guest_vm_test PRIVATE -UNDEBUG)
  target_link_libraries(guest_vm_test PRIVATE Threads::Threads)
  add_test(NAME guest_vm_regression COMMAND guest_vm_test)
  set_tests_properties(guest_vm_regression PROPERTIES TIMEOUT 30)
  add_executable(guest_paths_test tests/guest_paths_test.c src/fs/guest_paths.c)
  target_include_directories(guest_paths_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(guest_paths_test PRIVATE -UNDEBUG)
  add_test(NAME guest_paths_regression COMMAND guest_paths_test)
  set_tests_properties(guest_paths_regression PROPERTIES TIMEOUT 30)
  add_executable(host_compat_test tests/host_compat_test.c
    src/helpers/host_compat.c)
  target_include_directories(host_compat_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(host_compat_test PRIVATE -UNDEBUG)
  add_test(NAME host_compat_regression COMMAND host_compat_test)
  set_tests_properties(host_compat_regression PROPERTIES TIMEOUT 30)
  add_executable(elf_reloc_test tests/elf_reloc_test.c elf/elf_reloc.c)
  target_include_directories(elf_reloc_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(elf_reloc_test PRIVATE -UNDEBUG)
  add_test(NAME elf_reloc_regression COMMAND elf_reloc_test)
  set_tests_properties(elf_reloc_regression PROPERTIES TIMEOUT 30)
  add_executable(dynload_test tests/dynload_test.c elf/dynload.c elf/elf_reloc.c)
  target_include_directories(dynload_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(dynload_test PRIVATE -UNDEBUG)
  add_test(NAME dynload_regression COMMAND dynload_test)
  set_tests_properties(dynload_regression PROPERTIES TIMEOUT 30)
  add_test(NAME threading_regression COMMAND threading_test)
  set_tests_properties(threading_regression PROPERTIES TIMEOUT 30)
endif()
