# MachOnMac (MOM): macOS personality / Mach-O compatibility layer.
# Darwin-host only; the shared runtime core lives in RuntimeCore.cmake.
if(NOT APPLE)
  return()
endif()

if(EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
  set(MOM_ENTER_SOURCE src/lib/mom/enter_arm64.s)
elseif(EOM_ARCH MATCHES "^(x86_64|amd64|AMD64)$")
  set(MOM_ENTER_SOURCE src/lib/mom/enter_x86_64.s)
  set(MOM_UNICORN_ROOT "" CACHE PATH "x86_64 Unicorn 2 SDK for MOM under Rosetta")
else()
  message(STATUS "MachOnMac: MOM supports ARM64 and x86_64 hosts")
  return()
endif()

# libmom: Mach-O loader, Darwin personality and execution engines.
if(NOT CMAKE_OBJC_COMPILER_LOADED)
  enable_language(OBJC)
endif()
add_library(mom SHARED
  src/lib/mom/macho.c
  src/lib/mom/process.c
  src/lib/mom/fd_table.c
  src/lib/mom/darwin.c
  src/lib/mom/mach.c
  src/lib/mom/engine.c
  src/lib/mom/fex_backend.c
  src/lib/mom/fex_host.c
  src/lib/mom/i386_frameworks.m
  src/lib/mom/dyld.c
  src/lib/mom/commpage.c
  src/lib/mom/shared_cache.c
  src/lib/mom/dyld_env.c
  src/lib/mom/trap.c
  ${MOM_ENTER_SOURCE})
target_include_directories(mom PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(mom PUBLIC c_std_11)
target_link_libraries(mom PUBLIC mrc)
target_link_libraries(mom PRIVATE "-framework AppKit" "-framework CoreFoundation"
                                  "-framework Carbon" "-framework IOKit"
                                  "-framework CoreGraphics" "-framework OpenGL"
                                  "-framework CFNetwork" "-framework AudioToolbox"
                                  "-framework CoreAudio" "-framework Security"
                                  "-framework CoreText" "-framework CoreVideo"
                                  "-framework CoreServices" iconv)
if(EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$" OR
   (MOM_UNICORN_ROOT AND MOM_SDL2_LIBRARY))
  find_path(MOM_SDL2_INCLUDE SDL.h PATH_SUFFIXES SDL2)
  find_library(MOM_SDL2_LIBRARY NAMES SDL2)
  if(MOM_SDL2_INCLUDE AND MOM_SDL2_LIBRARY)
    # sdl2-compat opens SDL3 before main. This dependency is invisible to otool.
    file(STRINGS "${MOM_SDL2_LIBRARY}" mom_sdl3_loader
         REGEX "@loader_path/libSDL3\\.dylib" LIMIT_COUNT 1)
    if(mom_sdl3_loader)
      get_filename_component(mom_sdl_dir "${MOM_SDL2_LIBRARY}" DIRECTORY)
      find_file(MOM_SDL3_RUNTIME libSDL3.dylib HINTS "${mom_sdl_dir}" PATH_SUFFIXES lib)
      if(MOM_SDL3_RUNTIME)
        add_custom_command(TARGET mom POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MOM_SDL3_RUNTIME}"
                  "$<TARGET_FILE_DIR:mom>/libSDL3.dylib"
          VERBATIM)
        set_property(TARGET mom APPEND PROPERTY LINK_DEPENDS "${MOM_SDL3_RUNTIME}")
      else()
        message(WARNING "MachOnMac: sdl2-compat requires libSDL3.dylib; disabling SDL2")
        set(MOM_SDL2_LIBRARY "")
      endif()
    endif()
  endif()
  if(MOM_SDL2_INCLUDE AND MOM_SDL2_LIBRARY)
    target_include_directories(mom PRIVATE "${MOM_SDL2_INCLUDE}")
    target_link_libraries(mom PRIVATE "${MOM_SDL2_LIBRARY}")
    target_compile_definitions(mom PRIVATE MOM_HOST_SDL2=1)
    if(EOM_ARCH MATCHES "^(x86_64|amd64|AMD64)$")
      get_filename_component(mom_sdl_dir "${MOM_SDL2_LIBRARY}" DIRECTORY)
      target_link_options(mom PRIVATE "-Wl,-rpath,${mom_sdl_dir}")
    endif()
  endif()
endif()
if(EOM_ARCH MATCHES "^(x86_64|amd64|AMD64)$" AND MOM_UNICORN_ROOT)
  find_library(MOM_UNICORN_LIBRARY NAMES unicorn unicorn.2
               PATHS "${MOM_UNICORN_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
  target_sources(mom PRIVATE src/lib/mom/rosetta_i386.c)
  target_include_directories(mom PRIVATE "${MOM_UNICORN_ROOT}/include")
  target_link_libraries(mom PRIVATE "${MOM_UNICORN_LIBRARY}")
  target_compile_definitions(mom PRIVATE MOM_ROSETTA_I386=1)
endif()
eom_shared_library(mom)

# Launcher: separate from libmom.
add_executable(mom_cli src/bin/mom/main.c)
set_target_properties(mom_cli PROPERTIES OUTPUT_NAME mom)
target_link_libraries(mom_cli PRIVATE mom mrc "-framework CoreFoundation")
target_compile_features(mom_cli PRIVATE c_std_11)
