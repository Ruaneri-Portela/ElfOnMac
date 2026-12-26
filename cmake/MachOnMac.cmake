# MachOnMac (MOM): macOS personality / Mach-O compatibility layer.
# Darwin-host only; the shared runtime core lives in RuntimeCore.cmake.
if(NOT APPLE)
  return()
endif()

if(EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
  set(MOM_ENTER_SOURCE src/lib/mom/enter_arm64.s)
elseif(EOM_ARCH MATCHES "^(x86_64|amd64|AMD64)$")
  set(MOM_ENTER_SOURCE src/lib/mom/enter_x86_64.s)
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
target_link_libraries(mom PRIVATE "-framework AppKit" "-framework CoreFoundation")
eom_shared_library(mom)

# Launcher: separate from libmom.
add_executable(mom_cli src/bin/mom/main.c)
set_target_properties(mom_cli PROPERTIES OUTPUT_NAME mom)
target_link_libraries(mom_cli PRIVATE mom mrc "-framework CoreFoundation")
target_compile_features(mom_cli PRIVATE c_std_11)
