cmake_minimum_required(VERSION 3.10.0)
project(ElfOnMac VERSION 0.2.0 LANGUAGES C)

set(COMMON_SOURCES main.c os.c linuxfs.c threading.c opengl.c elf/dynload.c glsw.c nethelper.c dumphelper.c)

# Portabilidade: as dylibs ficam em build/lib junto do executavel.
set(CMAKE_MACOSX_RPATH ON)
set(CMAKE_INSTALL_RPATH "@loader_path/lib")
set(CMAKE_BUILD_RPATH "@loader_path/lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  message(STATUS "ElfOnMac: alvo x86-64 (JIT em C, asm minimo)")
  set(ARCH_SOURCES arch/amd64/syscall.c)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|AARCH64")
  message(STATUS "ElfOnMac: alvo ARM64 (trampolines em assembly)")
  enable_language(ASM)
  set(ARCH_SOURCES arch/arm64/syscall.c arch/arm64/hooks.s)
else()
  message(FATAL_ERROR "Arquitetura nao suportada: ${CMAKE_SYSTEM_PROCESSOR}")
endif()

add_executable(ElfOnMac ${COMMON_SOURCES} ${ARCH_SOURCES})

if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  find_path(CAPSTONE_INCLUDE_DIR capstone/capstone.h PATHS /opt/local/include)
  find_library(CAPSTONE_LIBRARY capstone PATHS /opt/local/lib)
  if(NOT CAPSTONE_INCLUDE_DIR OR NOT CAPSTONE_LIBRARY)
    message(FATAL_ERROR "Capstone nao encontrado (sudo port install capstone)")
  endif()
  target_include_directories(ElfOnMac PRIVATE ${CAPSTONE_INCLUDE_DIR})
  target_link_libraries(ElfOnMac PRIVATE ${CAPSTONE_LIBRARY})
endif()

target_compile_options(ElfOnMac PRIVATE
  -Wall -Wextra -g
  -Wno-deprecated-declarations
  -Wno-int-conversion
)

target_include_directories(ElfOnMac PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} /opt/local/include)

# Modulo OpenGL: shim para o OpenGL.framework do macOS + X11 (XQuartz).
find_library(X11_LIBRARY X11 PATHS /opt/local/lib)
if(X11_LIBRARY)
  target_link_libraries(ElfOnMac PRIVATE ${X11_LIBRARY} "-framework OpenGL" /opt/local/lib/libGL.dylib)
else()
  message(WARNING "libX11 nao encontrada; modulo OpenGL sem apresentacao X")
  target_link_libraries(ElfOnMac PRIVATE "-framework OpenGL" /opt/local/lib/libGL.dylib)
endif()

# Apos linkar, reescreve install names para @loader_path/lib (portabilidade).
add_custom_command(TARGET ElfOnMac POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:ElfOnMac>/lib
  COMMAND sh ${CMAKE_SOURCE_DIR}/fixlibs.sh $<TARGET_FILE_DIR:ElfOnMac>
  COMMENT "Ajustando dylibs para @loader_path"
  VERBATIM)
