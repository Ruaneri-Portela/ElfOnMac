# Optional FEXCore-Darwin adapters for EOM (Linux x86-64) and MOM (Mach-O x86).
#
# FEX is an external project (MIT). Point MOM_FEXCORE_ROOT at a FEX-Darwin
# source checkout and MOM_FEXCORE_BUILD at its build tree containing
# FEXCore/Source/libFEXCore.dylib. Without them MOM still builds and reports
# the FEX engine as unsupported.
if(NOT APPLE)
  return()
endif()

if(NOT EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
  message(STATUS "FEXCore-Darwin adapters require an ARM64 host")
  return()
endif()

set(MOM_FEXCORE_ROOT "" CACHE PATH "FEX-Darwin source tree")
set(MOM_FEXCORE_BUILD "" CACHE PATH "FEX-Darwin build tree")
set(MOM_FEXCORE_LIBRARY "" CACHE FILEPATH "libFEXCore.dylib")

if(NOT MOM_FEXCORE_ROOT OR NOT MOM_FEXCORE_BUILD)
  message(STATUS "MachOnMac: FEXCore-Darwin not configured; FEX engine stays unsupported")
  return()
endif()

if(NOT MOM_FEXCORE_LIBRARY)
  set(MOM_FEXCORE_LIBRARY "${MOM_FEXCORE_BUILD}/FEXCore/Source/libFEXCore.dylib")
endif()
if(NOT EXISTS "${MOM_FEXCORE_LIBRARY}")
  message(FATAL_ERROR "FEXCore library not found: ${MOM_FEXCORE_LIBRARY}")
endif()

enable_language(CXX)

add_library(momfex SHARED src/lib/mom/fex_adapter.cpp)
target_include_directories(momfex PRIVATE
  "${PROJECT_SOURCE_DIR}/include"
  "${MOM_FEXCORE_ROOT}/FEXCore/include"
  "${MOM_FEXCORE_ROOT}/FEXCore/Source"
  "${MOM_FEXCORE_BUILD}/include"
  "${MOM_FEXCORE_ROOT}/External/fmt/include"
  "${MOM_FEXCORE_ROOT}/External/unordered_dense/include")
target_compile_features(momfex PRIVATE cxx_std_20)
target_compile_definitions(momfex PRIVATE FMT_HEADER_ONLY=1)
if(EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
  target_compile_definitions(momfex PRIVATE ARCHITECTURE_arm64=1)
endif()
target_link_libraries(momfex PRIVATE "${MOM_FEXCORE_LIBRARY}" mrc)
# libFEXCore is copied beside the adapter; resolve it with @loader_path.
target_link_options(momfex PRIVATE "-Wl,-rpath,@loader_path")
eom_shared_library(momfex)

add_custom_command(TARGET momfex POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MOM_FEXCORE_LIBRARY}"
          "${CMAKE_BINARY_DIR}/lib/libFEXCore.dylib"
  COMMENT "Copying FEXCore-Darwin beside libmomfex"
  VERBATIM)

message(STATUS "MachOnMac: FEXCore-Darwin adapter enabled (${MOM_FEXCORE_ROOT})")

if(TARGET eom AND EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
  add_library(eomfex SHARED src/lib/eom/engine/fex_adapter.cpp)
  target_include_directories(eomfex PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${MOM_FEXCORE_ROOT}/FEXCore/include"
    "${MOM_FEXCORE_ROOT}/FEXCore/Source"
    "${MOM_FEXCORE_BUILD}/include"
    "${MOM_FEXCORE_ROOT}/External/fmt/include"
    "${MOM_FEXCORE_ROOT}/External/unordered_dense/include")
  target_compile_features(eomfex PRIVATE cxx_std_20)
  target_compile_definitions(eomfex PRIVATE FMT_HEADER_ONLY=1)
  target_compile_definitions(eomfex PRIVATE ARCHITECTURE_arm64=1)
  target_link_libraries(eomfex PRIVATE "${MOM_FEXCORE_LIBRARY}" mrc)
  target_link_options(eomfex PRIVATE "-Wl,-rpath,@loader_path")
  eom_shared_library(eomfex)
  add_custom_command(TARGET eomfex POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MOM_FEXCORE_LIBRARY}"
            "${CMAKE_BINARY_DIR}/lib/libFEXCore.dylib"
    COMMENT "Copying FEXCore-Darwin beside libeomfex"
    VERBATIM)
  message(STATUS "ElfOnMac: Linux x86-64 FEX adapter enabled")
endif()
