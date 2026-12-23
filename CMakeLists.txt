cmake_minimum_required(VERSION 3.16)
project(ElfOnMac VERSION 0.2.0 LANGUAGES C ASM)

# The launcher requires Darwin. Portable regressions are also buildable on Linux.
option(EOM_PORTABLE_TESTS_ONLY "Build host-only regressions without the macOS launcher" OFF)
option(EOM_TEST_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer for portable C tests" OFF)
include(CTest)

set(EOM_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
if(CMAKE_OSX_ARCHITECTURES)
  list(LENGTH CMAKE_OSX_ARCHITECTURES EOM_ARCH_COUNT)
  if(NOT EOM_ARCH_COUNT EQUAL 1)
    message(FATAL_ERROR "Build arm64 and x86_64 separately; universal builds are not supported")
  endif()
  set(EOM_ARCH "${CMAKE_OSX_ARCHITECTURES}")
endif()

include(cmake/RuntimeCore.cmake)

if(EOM_PORTABLE_TESTS_ONLY)
  if(NOT BUILD_TESTING)
    message(FATAL_ERROR "EOM_PORTABLE_TESTS_ONLY requires BUILD_TESTING=ON")
  endif()
else()
  if(NOT APPLE)
    message(FATAL_ERROR "The launcher requires macOS. Use -DEOM_PORTABLE_TESTS_ONLY=ON for Linux host tests.")
  endif()
  enable_language(OBJC)
  include(cmake/ElfOnMac.cmake)
  # Guest modules (modules/{gpu,va,libc}); opt-in targets, see
  # cmake/GuestModules.cmake.
  include(cmake/GuestModules.cmake)
endif()

include(cmake/MachOnMac.cmake)
include(cmake/FexBackend.cmake)

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
