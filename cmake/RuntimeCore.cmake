# MacRuntimeCore: shared binary-compatibility infrastructure.
# The runtime is a shared library; personalities link it, they do not
# recompile it. Headers are public under include/mrc.
find_package(Threads REQUIRED)

# Common properties for the mrc/eom/mom shared libraries.
function(eom_shared_library target)
  set_target_properties(${target} PROPERTIES
    MACOSX_RPATH ON
    INSTALL_NAME_DIR "@rpath"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
endfunction()

add_library(mrc SHARED
  src/lib/mrc/version.c
  src/lib/mrc/status.c
  src/lib/mrc/log.c
  src/lib/mrc/platform.c
  src/lib/mrc/hardware.c
  src/lib/mrc/guest_memory.c
  src/lib/mrc/initial_stack.c)
target_include_directories(mrc PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(mrc PUBLIC c_std_11)
target_link_libraries(mrc PUBLIC Threads::Threads)
eom_shared_library(mrc)
