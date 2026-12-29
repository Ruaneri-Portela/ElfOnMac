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
set(EOM_CORE "${EOM_ROOT}/src/lib/eom/core")

eom_regression(threading threading_test.c ${EOM_ROOT}/src/lib/eom/proc/threading.c)
eom_regression(fuse_fs fuse_fs_test.c
  ${EOM_ROOT}/src/lib/eom/fs/fuse_fs.c
  ${EOM_ROOT}/src/lib/eom/syscall/vectored_io.c)
if(APPLE)
  eom_regression(rosetta_route rosetta_route_test.c
    ${EOM_ROOT}/src/lib/eom/core/loader/rosetta_route.c
    ${EOM_ROOT}/src/lib/eom/engine/fex_backend.c)
endif()
eom_regression(native_thread_reaper native_thread_reaper_test.c ${EOM_ROOT}/src/lib/eom/proc/native_thread_reaper.c)
eom_regression(mrc_core mrc_core_test.c)
target_link_libraries(mrc_core_test PRIVATE mrc)
eom_regression(mrc_guest_memory mrc_guest_memory_test.c)
target_link_libraries(mrc_guest_memory_test PRIVATE mrc)
eom_regression(mrc_initial_stack mrc_initial_stack_test.c)
target_link_libraries(mrc_initial_stack_test PRIVATE mrc)
eom_regression(mrc_range_map mrc_range_map_test.c)
target_link_libraries(mrc_range_map_test PRIVATE mrc)
eom_regression(translated_elf translated_elf_test.c)
eom_regression(translated_stat translated_stat_test.c)
eom_regression(i386_tls i386_tls_test.c)
eom_regression(mom_i386_syscall mom_i386_syscall_test.c)
target_link_libraries(mom_i386_syscall_test PRIVATE mrc)

if(APPLE AND TARGET mom)
  add_test(NAME mom_cli_options
    COMMAND ${CMAKE_COMMAND} "-DMOM=$<TARGET_FILE:mom_cli>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/mom_cli_options.cmake")
  set_tests_properties(mom_cli_options PROPERTIES TIMEOUT 30)
  eom_regression(mom_macho mom_macho_test.c)
  target_link_libraries(mom_macho_test PRIVATE mom mrc)
  eom_regression(mom_process mom_process_test.c)
  target_link_libraries(mom_process_test PRIVATE mom mrc)
  eom_regression(mom_fd_table mom_fd_table_test.c)
  target_link_libraries(mom_fd_table_test PRIVATE mom mrc)
  eom_regression(mom_darwin mom_darwin_test.c)
  target_link_libraries(mom_darwin_test PRIVATE mom mrc)
  eom_regression(mom_mach mom_mach_test.c)
  target_link_libraries(mom_mach_test PRIVATE mom mrc)
  eom_regression(mom_engine mom_engine_test.c)
  target_link_libraries(mom_engine_test PRIVATE mom mrc)
  eom_regression(mom_commpage mom_commpage_test.c)
  target_link_libraries(mom_commpage_test PRIVATE mom mrc)
  eom_regression(mom_shared_cache mom_shared_cache_test.c)
  target_link_libraries(mom_shared_cache_test PRIVATE mom mrc)
  set_tests_properties(mom_shared_cache_regression PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 60)
  eom_regression(mom_dyld_env mom_dyld_env_test.c)
  target_link_libraries(mom_dyld_env_test PRIVATE mom mrc)
  set_tests_properties(mom_dyld_env_regression PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 60)
  add_library(fex_mock SHARED mom_fex_mock.c)
  target_include_directories(fex_mock PRIVATE "${PROJECT_SOURCE_DIR}/include")
  add_executable(mom_fex_backend_test mom_fex_backend_test.c)
  target_include_directories(mom_fex_backend_test PRIVATE "${PROJECT_SOURCE_DIR}/include")
  target_compile_features(mom_fex_backend_test PRIVATE c_std_11)
  target_compile_options(mom_fex_backend_test PRIVATE -UNDEBUG)
  target_link_libraries(mom_fex_backend_test PRIVATE mom mrc Threads::Threads)
  add_dependencies(mom_fex_backend_test fex_mock)
  add_test(NAME mom_fex_backend_regression
    COMMAND mom_fex_backend_test $<TARGET_FILE:fex_mock>)
  set_tests_properties(mom_fex_backend_regression PROPERTIES TIMEOUT 30)
  find_program(MOM_PYTHON3 python3)
  if(EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
    set(MOM_HELLO "${CMAKE_CURRENT_BINARY_DIR}/mom_hello")
    add_custom_command(OUTPUT "${MOM_HELLO}"
      COMMAND ${CMAKE_C_COMPILER} -nostdlib -static -Wl,-e,_start
              -o "${MOM_HELLO}" "${CMAKE_CURRENT_SOURCE_DIR}/mom_hello_arm64.s"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_hello_arm64.s"
      COMMENT "Building the freestanding Mach-O fixture"
      VERBATIM)
    add_custom_target(mom_hello_fixture DEPENDS "${MOM_HELLO}")
    add_test(NAME mom_hello_build COMMAND
      ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target mom_hello_fixture)
    set_tests_properties(mom_hello_build PROPERTIES
      FIXTURES_SETUP mom_hello TIMEOUT 120)
    add_test(NAME mom_exec_hello COMMAND mom_cli run "${MOM_HELLO}")
    set_tests_properties(mom_exec_hello PROPERTIES
      FIXTURES_REQUIRED mom_hello TIMEOUT 30
      PASS_REGULAR_EXPRESSION "MOM-OK")
    add_test(NAME mom_guest_cli_options
      COMMAND mom_cli run "${MOM_HELLO}" --engine guest-engine --dry-run)
    set_tests_properties(mom_guest_cli_options PROPERTIES
      FIXTURES_REQUIRED mom_hello TIMEOUT 30
      PASS_REGULAR_EXPRESSION "MOM-OK")

    set(MOM_HELLO_APP "${CMAKE_CURRENT_BINARY_DIR}/MOMHello.app")
    set(MOM_HELLO_APP_EXECUTABLE
      "${MOM_HELLO_APP}/Contents/MacOS/MOMHello")
    file(MAKE_DIRECTORY "${MOM_HELLO_APP}/Contents/MacOS")
    file(WRITE "${MOM_HELLO_APP}/Contents/Info.plist"
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<plist version=\"1.0\"><dict>"
      "<key>CFBundleExecutable</key><string>MOMHello</string>"
      "<key>CFBundlePackageType</key><string>APPL</string>"
      "</dict></plist>\n")
    add_custom_command(OUTPUT "${MOM_HELLO_APP_EXECUTABLE}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "${MOM_HELLO}" "${MOM_HELLO_APP_EXECUTABLE}"
      DEPENDS "${MOM_HELLO}"
      COMMENT "Building the Mach-O app-bundle fixture"
      VERBATIM)
    add_custom_target(mom_hello_app_fixture
      DEPENDS "${MOM_HELLO_APP_EXECUTABLE}")
    add_test(NAME mom_hello_app_build COMMAND
      ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target mom_hello_app_fixture)
    set_tests_properties(mom_hello_app_build PROPERTIES
      FIXTURES_REQUIRED mom_hello FIXTURES_SETUP mom_hello_app TIMEOUT 120)
    add_test(NAME mom_exec_hello_app COMMAND mom_cli run "${MOM_HELLO_APP}")
    set_tests_properties(mom_exec_hello_app PROPERTIES
      FIXTURES_REQUIRED mom_hello_app TIMEOUT 30
      PASS_REGULAR_EXPRESSION "MOM-OK")

    if(MOM_PYTHON3)
      set(MOM_I386_APP "${CMAKE_CURRENT_BINARY_DIR}/MOM Legacy.app")
      set(MOM_I386_APP_EXECUTABLE "${MOM_I386_APP}/Contents/MacOS/MOMLegacy")
      file(MAKE_DIRECTORY "${MOM_I386_APP}/Contents/MacOS")
      file(WRITE "${MOM_I386_APP}/Contents/Info.plist"
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>"
        "<key>CFBundleExecutable</key><string>MOMLegacy</string>"
        "<key>CFBundlePackageType</key><string>APPL</string>"
        "</dict></plist>\n")
      add_custom_command(OUTPUT "${MOM_I386_APP_EXECUTABLE}"
        COMMAND ${MOM_PYTHON3} "${CMAKE_CURRENT_SOURCE_DIR}/make_i386_macho.py"
                ${CMAKE_C_COMPILER} "${CMAKE_CURRENT_SOURCE_DIR}/mom_i386_app.s"
                "${MOM_I386_APP_EXECUTABLE}" --main
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_i386_app.s"
                "${CMAKE_CURRENT_SOURCE_DIR}/make_i386_macho.py"
        COMMENT "Building the i386 Mach-O app-bundle fixture"
        VERBATIM)
      add_custom_target(mom_i386_app_fixture DEPENDS "${MOM_I386_APP_EXECUTABLE}")
      add_test(NAME mom_i386_app_build COMMAND
        ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target mom_i386_app_fixture)
      set_tests_properties(mom_i386_app_build PROPERTIES
        FIXTURES_SETUP mom_i386_app TIMEOUT 120)
      add_test(NAME mom_i386_app_rosetta_dry_run
        COMMAND mom_cli run --engine rosetta --dry-run "${MOM_I386_APP}")
      set_tests_properties(mom_i386_app_rosetta_dry_run PROPERTIES
        FIXTURES_REQUIRED mom_i386_app TIMEOUT 30
        PASS_REGULAR_EXPRESSION "rosetta: i386 image requires x86_64 MOM with Unicorn")
      if(NOT "$ENV{MOM_X86_64_PATH}" STREQUAL "")
        add_test(NAME mom_exec_i386_app_rosetta
          COMMAND mom_cli run --engine rosetta -- "${MOM_I386_APP}" -fex)
        set_tests_properties(mom_exec_i386_app_rosetta PROPERTIES
          FIXTURES_REQUIRED mom_i386_app TIMEOUT 30
          PASS_REGULAR_EXPRESSION "MOM-I386-APP"
          ENVIRONMENT "MOM_X86_64_PATH=$ENV{MOM_X86_64_PATH}")
      endif()
    endif()
  endif()

  # Intel guest fixture: executes only when the FEXCore-Darwin adapter is built.
  set(MOM_HELLO_X64 "${CMAKE_CURRENT_BINARY_DIR}/mom_hello_x86_64")
  add_custom_command(OUTPUT "${MOM_HELLO_X64}"
    COMMAND ${CMAKE_C_COMPILER} -target x86_64-apple-macos11 -nostdlib -static
            -Wl,-e,_start -o "${MOM_HELLO_X64}"
            "${CMAKE_CURRENT_SOURCE_DIR}/mom_hello_x86_64.s"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_hello_x86_64.s"
    COMMENT "Building the freestanding x86-64 Mach-O fixture"
    VERBATIM)
  add_custom_target(mom_hello_x86_64_fixture DEPENDS "${MOM_HELLO_X64}")
  if(TARGET momfex)
    add_test(NAME mom_hello_x86_64_build COMMAND
      ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target mom_hello_x86_64_fixture)
    set_tests_properties(mom_hello_x86_64_build PROPERTIES
      FIXTURES_SETUP mom_hello_x86_64 TIMEOUT 120)
    add_test(NAME mom_exec_x86_64
      COMMAND mom_cli run --cpu x86_64 "${MOM_HELLO_X64}")
    set_tests_properties(mom_exec_x86_64 PROPERTIES
      FIXTURES_REQUIRED mom_hello_x86_64 TIMEOUT 60
      ENVIRONMENT "MOM_FEXCORE_PATH=${CMAKE_BINARY_DIR}/lib/libmomfex.dylib"
      PASS_REGULAR_EXPRESSION "MOM-X86")
    add_test(NAME mom_exec_x86_64_wrong_cpu
      COMMAND mom_cli run --cpu i386 "${MOM_HELLO_X64}")
    set_tests_properties(mom_exec_x86_64_wrong_cpu PROPERTIES
      FIXTURES_REQUIRED mom_hello_x86_64 TIMEOUT 30 WILL_FAIL TRUE)

    # Real Intel macOS binary: /usr/bin/true imports nothing, so it runs
    # without dyld through the leaf-entry path.
    if(EXISTS "/usr/bin/true")
      add_test(NAME mom_exec_true COMMAND mom_cli run /usr/bin/true)
      set_tests_properties(mom_exec_true PROPERTIES
        TIMEOUT 30
        ENVIRONMENT "MOM_FEXCORE_PATH=${CMAKE_BINARY_DIR}/lib/libmomfex.dylib")
    endif()

    # Minimal dyld regression: an x86-64 fixture imports shim_write from a
    # freestanding libSystem shim built for x86-64.
    if(TARGET momfex)
      set(MOM_SHIM_DIR "${CMAKE_CURRENT_BINARY_DIR}/shim")
      set(MOM_SHIM "${MOM_SHIM_DIR}/libSystem.dylib")
      add_custom_command(OUTPUT "${MOM_SHIM}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${MOM_SHIM_DIR}"
        COMMAND ${CMAKE_C_COMPILER} -target x86_64-apple-macos11 -dynamiclib
                -nostdlib -fno-builtin -fno-stack-protector -O2 -o "${MOM_SHIM}"
                "${CMAKE_CURRENT_SOURCE_DIR}/mom_libsystem_shim.c"
                -Wl,-install_name,@rpath/libSystemShim.dylib -lSystem
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_libsystem_shim.c"
        COMMENT "Building the x86-64 libSystem shim"
        VERBATIM)
      add_custom_target(mom_libsystem_shim DEPENDS "${MOM_SHIM}")

      set(MOM_SHIM_HELLO "${CMAKE_CURRENT_BINARY_DIR}/mom_shim_hello_x86_64")
      add_custom_command(OUTPUT "${MOM_SHIM_HELLO}"
        COMMAND ${CMAKE_C_COMPILER} -target x86_64-apple-macos11 -nostdlib
                -Wl,-e,_start -Wl,-undefined,dynamic_lookup
                -o "${MOM_SHIM_HELLO}"
                "${CMAKE_CURRENT_SOURCE_DIR}/mom_shim_hello_x86_64.s" -lSystem
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_shim_hello_x86_64.s"
        COMMENT "Building the x86-64 dyld fixture"
        VERBATIM)
      add_custom_target(mom_shim_hello_fixture DEPENDS "${MOM_SHIM_HELLO}")
      add_dependencies(mom_shim_hello_fixture mom_libsystem_shim)

      add_test(NAME mom_shim_hello_build COMMAND
        ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target mom_shim_hello_fixture)
      set_tests_properties(mom_shim_hello_build PROPERTIES
        FIXTURES_SETUP mom_shim_hello TIMEOUT 180)
      add_test(NAME mom_exec_shim COMMAND mom_cli run "${MOM_SHIM_HELLO}")
      set_tests_properties(mom_exec_shim PROPERTIES
        FIXTURES_REQUIRED mom_shim_hello TIMEOUT 60
        ENVIRONMENT "MOM_FEXCORE_PATH=${CMAKE_BINARY_DIR}/lib/libmomfex.dylib;MOM_LIBSYSTEM_SHIM=${MOM_SHIM}"
        PASS_REGULAR_EXPRESSION "SHIM-OK")
      add_test(NAME mom_exec_echo COMMAND mom_cli run /bin/echo hello-from-mom)
      set_tests_properties(mom_exec_echo PROPERTIES
        FIXTURES_REQUIRED mom_shim_hello TIMEOUT 60
        ENVIRONMENT "MOM_FEXCORE_PATH=${CMAKE_BINARY_DIR}/lib/libmomfex.dylib;MOM_LIBSYSTEM_SHIM=${MOM_SHIM}"
        PASS_REGULAR_EXPRESSION "hello-from-mom")

      # Two guest dylibs: each fixture import must resolve in a different shim.
      set(MOM_SHIM2 "${MOM_SHIM_DIR}/libSystem2.dylib")
      add_custom_command(OUTPUT "${MOM_SHIM2}"
        COMMAND ${CMAKE_C_COMPILER} -target x86_64-apple-macos11 -dynamiclib
                -nostdlib -fno-builtin -fno-stack-protector -O2 -o "${MOM_SHIM2}"
                "${CMAKE_CURRENT_SOURCE_DIR}/mom_libsystem_shim2.c"
                -Wl,-install_name,@rpath/libSystemShim2.dylib -lSystem
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_libsystem_shim2.c"
        COMMENT "Building the second x86-64 libSystem shim"
        VERBATIM)
      add_custom_target(mom_libsystem_shim2 DEPENDS "${MOM_SHIM2}")

      set(MOM_SHIM_MULTI "${CMAKE_CURRENT_BINARY_DIR}/mom_shim_multi_x86_64")
      add_custom_command(OUTPUT "${MOM_SHIM_MULTI}"
        COMMAND ${CMAKE_C_COMPILER} -target x86_64-apple-macos11 -nostdlib
                -Wl,-e,_start -Wl,-undefined,dynamic_lookup
                -o "${MOM_SHIM_MULTI}"
                "${CMAKE_CURRENT_SOURCE_DIR}/mom_shim_multi_x86_64.s" -lSystem
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_shim_multi_x86_64.s"
        COMMENT "Building the multi-dylib x86-64 fixture"
        VERBATIM)
      add_custom_target(mom_shim_multi_fixture DEPENDS "${MOM_SHIM_MULTI}")
      add_dependencies(mom_shim_multi_fixture mom_libsystem_shim
                       mom_libsystem_shim2)

      add_test(NAME mom_shim_multi_build COMMAND
        ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target mom_shim_multi_fixture)
      set_tests_properties(mom_shim_multi_build PROPERTIES
        FIXTURES_SETUP mom_shim_multi TIMEOUT 180)
      add_test(NAME mom_exec_multi_shim COMMAND mom_cli run "${MOM_SHIM_MULTI}")
      set_tests_properties(mom_exec_multi_shim PROPERTIES
        FIXTURES_REQUIRED mom_shim_multi TIMEOUT 60
        ENVIRONMENT "MOM_FEXCORE_PATH=${CMAKE_BINARY_DIR}/lib/libmomfex.dylib;MOM_LIBSYSTEM_SHIM=${MOM_SHIM}:${MOM_SHIM2}"
        PASS_REGULAR_EXPRESSION "TWO!")

      # i386 ABI fixture. ld64 no longer links i386, so a script wraps the
      # assembled __text in a minimal 32-bit Mach-O executable.
      if(MOM_PYTHON3)
        set(MOM_I386 "${CMAKE_CURRENT_BINARY_DIR}/mom_hello_i386")
        add_custom_command(OUTPUT "${MOM_I386}"
          COMMAND ${MOM_PYTHON3} "${CMAKE_CURRENT_SOURCE_DIR}/make_i386_macho.py"
                  ${CMAKE_C_COMPILER} "${CMAKE_CURRENT_SOURCE_DIR}/mom_i386_hello.s"
                  "${MOM_I386}"
          DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_i386_hello.s"
                  "${CMAKE_CURRENT_SOURCE_DIR}/make_i386_macho.py"
          COMMENT "Building the i386 Mach-O fixture"
          VERBATIM)
        add_custom_target(mom_i386_fixture DEPENDS "${MOM_I386}")
        set(MOM_I386_DYNAMIC "${CMAKE_CURRENT_BINARY_DIR}/mom_i386_dynamic")
        add_custom_command(OUTPUT "${MOM_I386_DYNAMIC}"
          COMMAND ${CMAKE_COMMAND} -E copy_if_different
                  "${MOM_I386}" "${MOM_I386_DYNAMIC}"
          DEPENDS "${MOM_I386}"
          COMMENT "Preparing the i386 dynamic image fixture"
          VERBATIM)
        add_custom_target(mom_i386_dynamic_fixture
          DEPENDS "${MOM_I386_DYNAMIC}")
        add_dependencies(mom_i386_fixture mom_i386_dynamic_fixture)
        add_test(NAME mom_i386_build COMMAND
          ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target mom_i386_fixture)
        set_tests_properties(mom_i386_build PROPERTIES
          FIXTURES_SETUP mom_i386 TIMEOUT 120)
        add_test(NAME mom_exec_i386 COMMAND mom_cli run --cpu i386 "${MOM_I386}")
        set_tests_properties(mom_exec_i386 PROPERTIES
          FIXTURES_REQUIRED mom_i386 TIMEOUT 60
          ENVIRONMENT "MOM_FEXCORE_PATH=${CMAKE_BINARY_DIR}/lib/libmomfex.dylib;MOM_LIBSYSTEM_SHIM=${MOM_I386}"
          PASS_REGULAR_EXPRESSION "MOM-386")
        add_test(NAME mom_exec_i386_app_fex
          COMMAND mom_cli run --engine fex -- "${MOM_I386_APP}" -fex)
        set_tests_properties(mom_exec_i386_app_fex PROPERTIES
          FIXTURES_REQUIRED "mom_i386;mom_i386_app" TIMEOUT 60
          ENVIRONMENT "MOM_FEXCORE_PATH=${CMAKE_BINARY_DIR}/lib/libmomfex.dylib;MOM_LIBSYSTEM_SHIM=${MOM_I386}")
        # Each assembly fixture calls import slots at 0x3000 + 4 * index.
        # Keep the lists in ABI order; append new imports at the end.
        function(mom_i386_import_test name)
          set(fixture "mom_i386_${name}")
          set(image "${CMAKE_CURRENT_BINARY_DIR}/${fixture}")
          set(source "${CMAKE_CURRENT_SOURCE_DIR}/${fixture}.s")
          set(generator "${CMAKE_CURRENT_SOURCE_DIR}/make_i386_macho.py")
          add_custom_command(OUTPUT "${image}"
            COMMAND ${MOM_PYTHON3} "${generator}" ${CMAKE_C_COMPILER}
                    "${source}" "${image}" --main --imports ${ARGN}
            DEPENDS "${source}" "${generator}" "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
            VERBATIM)
          add_custom_target(${fixture}_fixture DEPENDS "${image}")
          add_test(NAME ${fixture}_build COMMAND
            ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target ${fixture}_fixture)
          set_tests_properties(${fixture}_build PROPERTIES
            FIXTURES_SETUP ${fixture} TIMEOUT 120)
          add_test(NAME mom_exec_i386_${name}
            COMMAND mom_cli run --engine fex --cpu i386 "${image}")
          set_tests_properties(mom_exec_i386_${name} PROPERTIES
            FIXTURES_REQUIRED ${fixture} TIMEOUT 30
            ENVIRONMENT "MOM_FEXCORE_PATH=${CMAKE_BINARY_DIR}/lib/libmomfex.dylib;MOM_LIBSYSTEM_SHIM=")
          if(NOT "$ENV{MOM_X86_64_PATH}" STREQUAL "")
            add_test(NAME mom_exec_i386_${name}_rosetta
              COMMAND mom_cli run --engine rosetta --cpu i386 "${image}")
            set_tests_properties(mom_exec_i386_${name}_rosetta PROPERTIES
              FIXTURES_REQUIRED ${fixture} TIMEOUT 30
              ENVIRONMENT "MOM_X86_64_PATH=$ENV{MOM_X86_64_PATH};MOM_LIBSYSTEM_SHIM=")
          endif()
        endfunction()

        mom_i386_import_test(jit_rollover _write)
        mom_i386_import_test(scan _sscanf)
        mom_i386_import_test(keymgr __keymgr_get_and_lock_processwide_ptr
                  __keymgr_get_and_lock_processwide_ptr_2
                  __keymgr_set_and_unlock_processwide_ptr
                  ___keymgr_dwarf2_register_sections)
        mom_i386_import_test(dlclose _dlopen ___cxa_atexit _dlclose)
        add_dependencies(mom_i386_dlclose_fixture mom_i386_dynamic_fixture)
        option(MOM_TEST_SDL2 "Test SDL2 events on all configured i386 engines" OFF)
        if(MOM_TEST_SDL2)
          mom_i386_import_test(sdl_events _SDL_Init _SDL_PushEvent _SDL_PollEvent _SDL_Quit)
        endif()
        mom_i386_import_test(frameworks
                  _NSPasteboardTypeString _CFGetTypeID _CFStringGetCString
                  _objc_sync_enter _objc_sync_exit _NSPointInRect
                  _NSZeroPoint _kCFBooleanTrue _CFRelease _CFStringGetLength
                  _kCFAllocatorDefault)
        mom_i386_import_test(bridge
                  _strlen _strcmp _strncmp _strcasecmp _strncasecmp
                  _strchr _strrchr _strstr _strlcpy _strlcat
                  _memcpy _memmove _memset _memcmp ___memmove_chk ___memset_chk
                  _atoi _strtol _strtoul _abs ___tolower ___toupper
                  _mach_timebase_info _CFStringCreateWithCString _CFGetTypeID
                  _CFStringGetLength _CFStringGetCString _CFArrayGetCount
                  _CFArrayGetValueAtIndex _NSSearchPathForDirectoriesInDomains
                  _CFRelease _CFArrayGetTypeID _malloc _free _calloc _realloc
                  _strdup _getenv _setenv$UNIX2003 ___error _gettimeofday
                  _sysconf _nanosleep$UNIX2003
                  _mach_absolute_time _CFAbsoluteTimeGetCurrent _sin _sinf
                  _pow _scalbn _atof _strtod$UNIX2003 _strtoll _strtoull
                  _OSAtomicCompareAndSwap32Barrier _sched_get_priority_max
                  _sched_get_priority_min _sysctl _sysctlbyname _mkdir
                  _fopen _fwrite _fflush _fseek _ftell _fread _fgets _ferror
                  _fclose ___divdi3 ___moddi3 ___udivdi3 ___umoddi3
                  _CFBundleGetMainBundle _CFBundleGetInfoDictionary
                  _CFDictionaryGetValue _CFDictionaryGetValueIfPresent
                  _CFDictionaryGetTypeID _CFRunLoopGetCurrent
                  _CFStringCompare _CFStringGetSystemEncoding
                  _CFStringGetMaximumSizeForEncoding _CFNumberCreate
                  _CFNumberGetValue __DefaultRuneLocale ___maskrune
                  ___cxa_atexit _exit __exit ___stderrp
                  _pthread_create _pthread_join$UNIX2003 _pthread_key_create
                  _pthread_setspecific _pthread_getspecific _pthread_yield_np
                  _snprintf _qsort _setjmp _longjmp _sscanf
                  _CGLGetParameter ___dynamic_cast
                  __ZTVN10__cxxabiv117__class_type_infoE
                  __ZTVN10__cxxabiv121__vmi_class_type_infoE _FSPathMakeRef
                  _iconv_open _iconv _iconv_close _select$DARWIN_EXTSN _inet_addr
                  _malloc_size _swprintf _wcstod _finite ___isnanf ___cxa_finalize)
        add_executable(mom_i386_shared_window_test
          mom_i386_shared_window_test.c)
        target_include_directories(mom_i386_shared_window_test PRIVATE
          "${PROJECT_SOURCE_DIR}/include")
        target_compile_features(mom_i386_shared_window_test PRIVATE c_std_11)
        target_compile_options(mom_i386_shared_window_test PRIVATE -UNDEBUG)
        target_link_libraries(mom_i386_shared_window_test PRIVATE mom mrc
          Threads::Threads)
        add_test(NAME mom_i386_shared_window_regression
          COMMAND mom_i386_shared_window_test "${MOM_I386}" "${MOM_I386}"
                  "${MOM_I386_DYNAMIC}")
        set_tests_properties(mom_i386_shared_window_regression PROPERTIES
          FIXTURES_REQUIRED mom_i386 TIMEOUT 30)
      endif()

      # Initializer traversal: two guest functions run in order on one FEX
      # thread and increment a shared counter.
      set(MOM_INIT_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/mom_init_fixture_x86_64")
      add_custom_command(OUTPUT "${MOM_INIT_FIXTURE}"
        COMMAND ${CMAKE_C_COMPILER} -target x86_64-apple-macos11 -nostdlib
                -static -Wl,-e,_start -o "${MOM_INIT_FIXTURE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/mom_init_fixture_x86_64.s"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_init_fixture_x86_64.s"
        COMMENT "Building the initializer traversal fixture"
        VERBATIM)
      add_custom_target(mom_init_fixture DEPENDS "${MOM_INIT_FIXTURE}")
      add_test(NAME mom_init_fixture_build COMMAND
        ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target mom_init_fixture)
      set_tests_properties(mom_init_fixture_build PROPERTIES
        FIXTURES_SETUP mom_init_fixture TIMEOUT 120)
      add_executable(mom_initializers_test mom_initializers_test.c)
      target_include_directories(mom_initializers_test PRIVATE
        "${PROJECT_SOURCE_DIR}/include")
      target_compile_features(mom_initializers_test PRIVATE c_std_11)
      target_compile_options(mom_initializers_test PRIVATE -UNDEBUG)
      target_link_libraries(mom_initializers_test PRIVATE
        mom mrc Threads::Threads)
      add_test(NAME mom_initializers_regression COMMAND
        mom_initializers_test "${MOM_INIT_FIXTURE}"
        "${CMAKE_BINARY_DIR}/lib/libmomfex.dylib")
      set_tests_properties(mom_initializers_regression PROPERTIES
        FIXTURES_REQUIRED mom_init_fixture TIMEOUT 60)
    endif()
  endif()

  if(EOM_ARCH MATCHES "^(x86_64|amd64|AMD64)$")
    set(MOM_NATIVE_X64 "${CMAKE_CURRENT_BINARY_DIR}/mom_hello_x86_64_native")
    add_custom_command(OUTPUT "${MOM_NATIVE_X64}"
      COMMAND ${CMAKE_C_COMPILER} -target x86_64-apple-macos11 -nostdlib -static
              -Wl,-e,_start -o "${MOM_NATIVE_X64}"
              "${CMAKE_CURRENT_SOURCE_DIR}/mom_hello_x86_64_native.s"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mom_hello_x86_64_native.s"
      COMMENT "Building the native x86-64 Mach-O fixture"
      VERBATIM)
    add_custom_target(mom_native_x86_64_fixture DEPENDS "${MOM_NATIVE_X64}")
    add_test(NAME mom_native_x86_64_build COMMAND
      ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target mom_native_x86_64_fixture)
    set_tests_properties(mom_native_x86_64_build PROPERTIES
      FIXTURES_SETUP mom_native_x86_64 TIMEOUT 120)
    add_test(NAME mom_exec_x86_64_native
      COMMAND mom_cli run --cpu x86_64 "${MOM_NATIVE_X64}")
    set_tests_properties(mom_exec_x86_64_native PROPERTIES
      FIXTURES_REQUIRED mom_native_x86_64 TIMEOUT 60
      PASS_REGULAR_EXPRESSION "MOM-X64")
    add_test(NAME mom_guest_cli_options_x86_64
      COMMAND mom_cli run "${MOM_NATIVE_X64}" --engine guest-engine --dry-run)
    set_tests_properties(mom_guest_cli_options_x86_64 PROPERTIES
      FIXTURES_REQUIRED mom_native_x86_64 TIMEOUT 60
      PASS_REGULAR_EXPRESSION "MOM-X64")
    if(EXISTS "/usr/bin/true")
      add_test(NAME mom_exec_true_native COMMAND mom_cli run /usr/bin/true)
      set_tests_properties(mom_exec_true_native PROPERTIES TIMEOUT 30)
    endif()
    set(MOM_ROSETTA_CACHE
      "/System/Volumes/Preboot/Cryptexes/Rosetta/System/Library/dyld/dyld_shared_cache_x86_64")
    if(EXISTS "${MOM_ROSETTA_CACHE}" AND EXISTS "/usr/bin/true")
      add_test(NAME mom_rosetta_cache_reuse
        COMMAND arch -x86_64 $<TARGET_FILE:mom_cli> run --cpu x86_64
                /usr/bin/true)
      set_tests_properties(mom_rosetta_cache_reuse PROPERTIES
        TIMEOUT 30
        ENVIRONMENT "MOM_MAP_CACHE=${MOM_ROSETTA_CACHE}")
    endif()
  endif()
endif()
eom_regression(futex_interrupt futex_interrupt_test.c ${EOM_ROOT}/src/lib/eom/proc/threading.c)
set_tests_properties(futex_interrupt_regression PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 40)
eom_regression(libc_stub_pure libc_stub_pure_test.c)
eom_regression(crash_output crash_output_test.c ${EOM_ROOT}/src/lib/eom/core/crash_output.c)
eom_regression(libc_stat_abi libc_stat_abi_test.c)
eom_regression(stub_alloc stub_alloc_test.c ${EOM_ROOT}/src/lib/eom/bind/libc/allocator.c)
eom_regression(guest_shared_futex guest_shared_futex_test.c ${EOM_ROOT}/src/lib/eom/proc/shared_futex.c
  ${EOM_ROOT}/src/lib/eom/sys/virtual_memory.c)
eom_regression(guest_fcntl guest_fcntl_test.c ${EOM_ROOT}/src/lib/eom/fs/fcntl_flags.c)
eom_regression(guest_trap guest_trap_test.c)
eom_regression(guest_stack guest_stack_test.c ${EOM_ROOT}/src/lib/eom/core/stack.c)
eom_regression(guest_cred_exec guest_cred_wire_test.c ${EOM_ROOT}/src/lib/eom/proc/credentials_wire.c)
eom_regression(guest_cred guest_cred_test.c ${EOM_ROOT}/src/lib/eom/proc/credentials.c)
eom_regression(guest_process guest_process_test.c ${EOM_ROOT}/src/lib/eom/proc/process.c)
eom_regression(guest_exec guest_exec_test.c ${EOM_ROOT}/src/lib/eom/proc/exec.c)
eom_regression(guest_limits guest_limits_test.c
  ${EOM_ROOT}/src/lib/eom/sys/resource_limits.c
  ${EOM_ROOT}/src/lib/eom/proc/root_session.c)
eom_regression(guest_root_session guest_root_session_test.c
  ${EOM_ROOT}/src/lib/eom/sys/resource_limits.c
  ${EOM_ROOT}/src/lib/eom/proc/root_session.c)
eom_regression(guest_vm guest_vm_test.c ${EOM_ROOT}/src/lib/eom/sys/virtual_memory.c)
eom_regression(subpage_vm subpage_vm_test.c ${EOM_ROOT}/src/lib/eom/sys/virtual_memory.c)
eom_regression(lfs_cursor lfs_cursor_test.c)
eom_regression(usb_passthrough usb_passthrough_test.c
  ${EOM_ROOT}/src/lib/eom/fs/usb_passthrough.c)
eom_regression(serial_passthrough serial_passthrough_test.c
  ${EOM_ROOT}/src/lib/eom/fs/serial_passthrough.c)
eom_regression(gamepad_input gamepad_test.c
  ${EOM_ROOT}/src/lib/eom/fs/gamepad.c)
eom_regression(guest_paths guest_paths_test.c ${EOM_ROOT}/src/lib/eom/fs/path_resolver.c
  ${EOM_ROOT}/src/lib/eom/fs/drm_device.c)
eom_regression(apk_metadata apk_metadata_test.c ${EOM_ROOT}/src/lib/eom/fs/apk_metadata.c)
eom_regression(drm_device drm_device_test.c ${EOM_ROOT}/src/lib/eom/fs/drm_device.c)
eom_regression(network_policy network_policy_test.c
  ${EOM_ROOT}/src/lib/eom/net/interface_policy.c)
eom_regression(abstract_unix abstract_unix_test.c ${EOM_ROOT}/src/lib/eom/net/abstract_unix.c)
eom_regression(peer_channel peer_channel_test.c ${EOM_ROOT}/src/lib/eom/proc/peer_channel.c)
eom_regression(ldt_probe ldt_probe_test.c ${EOM_ROOT}/src/lib/eom/engine/native/amd64/fs_ldt.c)
eom_regression(aot_cache aot_cache_test.c ${EOM_ROOT}/src/lib/eom/engine/native/amd64/aot_cache.c)
eom_regression(host_compat host_compat_test.c ${EOM_ROOT}/src/lib/eom/sys/host_compat.c)
target_link_libraries(host_compat_test PRIVATE mrc)
eom_regression(elf_reloc elf_reloc_test.c ${EOM_ROOT}/src/lib/eom/core/elf/relocation.c)
eom_regression(guest_tls_layout guest_tls_layout_test.c)
eom_regression(dynload dynload_test.c dynload_tls_stub.c ${EOM_ROOT}/src/lib/eom/core/elf/dynamic_loader.c ${EOM_ROOT}/src/lib/eom/core/elf/relocation.c)
eom_regression(software_gl software_gl_test.c ${EOM_ROOT}/src/lib/eom/bind/graphics/software_renderer.c)
target_link_libraries(software_gl_test PRIVATE m)
if(X11_INCLUDE_DIR AND X11_LIBRARY AND XEXT_LIBRARY)
  eom_regression(x11_error_scope x11_error_scope_test.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/x11_error_scope.c)
  target_include_directories(x11_error_scope_test PRIVATE ${X11_INCLUDE_DIR} ${X11_PROTO_INCLUDE_DIR})
  target_link_libraries(x11_error_scope_test PRIVATE ${X11_LIBRARY})
  eom_regression(x11_present x11_present_test.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/x11_error_scope.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/x11_present.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/gpu_caps.c)
  set_tests_properties(x11_present_regression PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)
  target_include_directories(x11_present_test PRIVATE
    ${X11_INCLUDE_DIR} ${X11_PROTO_INCLUDE_DIR}
    ${EOM_ROOT}/src/lib/eom/bind/graphics)
  target_link_libraries(x11_present_test PRIVATE ${X11_LIBRARY} ${XEXT_LIBRARY})
  if(XCB_INCLUDE_DIR AND XCB_LIBRARY AND XCB_SHM_LIBRARY)
    target_compile_definitions(x11_present_test PRIVATE EOM_HAVE_XCB_SHM=1)
    target_include_directories(x11_present_test PRIVATE ${XCB_INCLUDE_DIR})
    target_link_libraries(x11_present_test PRIVATE ${XCB_LIBRARY} ${XCB_SHM_LIBRARY})
  endif()
endif()
eom_regression(opencl_handles opencl_handles_test.c
  ${EOM_ROOT}/src/lib/eom/bind/graphics/opencl_handles.c)
if(APPLE)
  find_package(Vulkan QUIET)
  if(Vulkan_FOUND)
    eom_regression(vulkan_host_probe vulkan_host_probe.c)
    target_link_libraries(vulkan_host_probe_test PRIVATE Vulkan::Vulkan)
    set_tests_properties(vulkan_host_probe_regression PROPERTIES
      SKIP_RETURN_CODE 77)
  endif()
  eom_regression(vulkan_dispatch vulkan_dispatch_test.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/vulkan.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/macos_window.m
    ${EOM_ROOT}/src/lib/eom/bind/graphics/gpu_interop.m
    ${EOM_ROOT}/src/lib/eom/bind/graphics/opencl_memory.c
    ${EOM_ROOT}/src/lib/eom/fs/drm_device.c)
  target_link_libraries(vulkan_dispatch_test PRIVATE
    "-framework AppKit" "-framework QuartzCore" "-framework Metal"
    "-framework OpenGL" "-framework CoreVideo" "-framework IOSurface"
    "-framework CoreFoundation")
  # Guest Vulkan shim -> host bridge -> MoltenVK, importing a DRM PRIME
  # descriptor (VA-API export) as VkDeviceMemory. Skips (77) without an ICD.
  eom_regression(vulkan_import vulkan_import_test.c
    ${EOM_ROOT}/src/lib/eom/bind/vulkan_shim.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/vulkan.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/macos_window.m
    ${EOM_ROOT}/src/lib/eom/bind/graphics/gpu_interop.m
    ${EOM_ROOT}/src/lib/eom/bind/graphics/opencl_memory.c
    ${EOM_ROOT}/src/lib/eom/fs/drm_device.c
    ${EOM_ROOT}/src/lib/eom/sys/host_compat.c)
  target_compile_definitions(vulkan_import_test PRIVATE EOM_VK_TEST_TRANSPORT=1)
  target_link_libraries(vulkan_import_test PRIVATE
    mrc
    "-framework AppKit" "-framework QuartzCore" "-framework Metal"
    "-framework OpenGL"
    "-framework CoreVideo" "-framework IOSurface" "-framework CoreFoundation")
  set_tests_properties(vulkan_import_regression PROPERTIES SKIP_RETURN_CODE 77)
  # Headless virtual-WSI present regression: acquire/present batching, one
  # wait semaphore shared by several swapchains, per-swapchain pResults,
  # pNext hint validation, OUT_OF_DATE/resize and teardown with pending work.
  # Skips (77) without an ICD / Metal device; no window or X server.
  eom_regression(vulkan_present vulkan_present_test.c
    ${EOM_ROOT}/src/lib/eom/bind/vulkan_shim.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/vulkan.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/macos_window.m
    ${EOM_ROOT}/src/lib/eom/bind/graphics/gpu_interop.m
    ${EOM_ROOT}/src/lib/eom/bind/graphics/opencl_memory.c
    ${EOM_ROOT}/src/lib/eom/fs/drm_device.c
    ${EOM_ROOT}/src/lib/eom/sys/host_compat.c)
  target_compile_definitions(vulkan_present_test PRIVATE EOM_VK_TEST_TRANSPORT=1)
  target_link_libraries(vulkan_present_test PRIVATE
    mrc
    "-framework AppKit" "-framework QuartzCore" "-framework Metal"
    "-framework OpenGL"
    "-framework CoreVideo" "-framework IOSurface" "-framework CoreFoundation")
  set_tests_properties(vulkan_present_regression PROPERTIES SKIP_RETURN_CODE 77
    ENVIRONMENT "EOM_VK_WSI_STRICT=1")
  # Same binary without the strict resize policy: the WSI must keep presenting
  # the valid swapchain images scaled into the resized window.
  add_test(NAME vulkan_resize_regression COMMAND vulkan_present_test)
  set_tests_properties(vulkan_resize_regression PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
  # Native Cocoa/Metal presentation (D4): visible NSWindow + CAMetalLayer, a
  # real swapchain, a GPU-cleared frame presented, then a window resize that
  # must invalidate the old swapchain. Skips (77) without ICD/Metal.
  add_test(NAME vulkan_native_present_regression COMMAND vulkan_present_test)
  set_tests_properties(vulkan_native_present_regression PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 60 ENVIRONMENT "EOM_VK_NATIVE_TEST=1")
  eom_regression(opencl_memory opencl_memory_test.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/opencl_memory.c)
  eom_regression(opencl_dispatch opencl_dispatch_test.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/opencl.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/opencl_handles.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/opencl_memory.c)
  target_link_libraries(opencl_dispatch_test PRIVATE "-framework OpenCL")
  eom_regression(video_toolbox video_toolbox_test.c ${EOM_ROOT}/src/lib/eom/bind/graphics/video_toolbox.c)
  target_link_libraries(video_toolbox_test PRIVATE
    "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo" "-framework CoreFoundation")
  set_tests_properties(video_toolbox_regression PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(EOM_ARCH MATCHES "^(x86_64|AMD64|amd64)$")
  eom_regression(guest_x86_emit guest_x86_emit_test.c ${EOM_ROOT}/src/lib/eom/engine/native/amd64/emitter.c ${EOM_ROOT}/src/lib/eom/engine/native/amd64/hook_stack.c)
  eom_regression(guest_x86_hook_stack guest_x86_hook_stack_test.c ${EOM_ROOT}/src/lib/eom/engine/native/amd64/hook_stack.c)
  set_tests_properties(guest_x86_hook_stack_regression PROPERTIES SKIP_RETURN_CODE 77)
endif()

find_program(EOM_PYTHON3 python3)
if(APPLE AND TARGET eom_cli AND TARGET eomfex AND EOM_PYTHON3
   AND EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
  add_test(NAME eom_fex_x86_64_smoke
    COMMAND "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/fex_x86_64_smoke.py"
      $<TARGET_FILE:eom_cli> "${PROJECT_SOURCE_DIR}/assets/eom-alpine-x64"
      $<TARGET_FILE:eomfex>)
  set_tests_properties(eom_fex_x86_64_smoke PROPERTIES TIMEOUT 20)
endif()
if(APPLE AND TARGET eom_cli AND EOM_PYTHON3)
  if(EOM_ARCH MATCHES "^(x86_64|AMD64|amd64)$")
    set(_eom_x11_root "${PROJECT_SOURCE_DIR}/assets/eom-alpine-x64")
  else()
    set(_eom_x11_root "${PROJECT_SOURCE_DIR}/assets/eom-alpine")
  endif()
  add_test(NAME x11_forwarding_smoke
    COMMAND "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/x11_forwarding_smoke.py"
      $<TARGET_FILE:eom_cli> "${_eom_x11_root}")
  set_tests_properties(x11_forwarding_smoke PROPERTIES
    TIMEOUT 120 SKIP_RETURN_CODE 77)
endif()
if(APPLE AND TARGET eom_cli AND EOM_PYTHON3 AND EOM_ARCH MATCHES "^(x86_64|AMD64|amd64)$")
  add_test(NAME amd64_direct_syscall_regression
    COMMAND "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/loader_regression.py"
      $<TARGET_FILE:eom_cli> --direct-syscall)
  set_tests_properties(amd64_direct_syscall_regression PROPERTIES TIMEOUT 60)
endif()
if(EOM_PYTHON3)
  add_test(NAME guest_supervisor_regression
    COMMAND "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/supervisor_test.py")
  set_tests_properties(guest_supervisor_regression PROPERTIES TIMEOUT 30)
  add_test(NAME guest_service_regression
    COMMAND "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/service_test.py")
  set_tests_properties(guest_service_regression PROPERTIES TIMEOUT 30)
endif()

eom_regression(hvf_memory hvf_memory_test.c ${EOM_ROOT}/src/lib/eom/engine/hvf/arm64/memory.c)

eom_regression(hvf_descriptors hvf_descriptors_test.c ${EOM_ROOT}/src/lib/eom/engine/hvf/arm64/descriptors.c ${EOM_ROOT}/src/lib/eom/sys/host_compat.c ${EOM_ROOT}/src/lib/eom/fs/fcntl_flags.c)
target_link_libraries(hvf_descriptors_test PRIVATE mrc)

eom_regression(hvf_image hvf_image_test.c ${EOM_ROOT}/src/lib/eom/engine/hvf/arm64/image.c)


eom_regression(guest_iov guest_iov_test.c ${EOM_ROOT}/src/lib/eom/syscall/vectored_io.c)

eom_regression(hvf_trap hvf_trap_test.c)

# The legacy software GL renderer is portable and does not require X11.
eom_regression(gl_software gl_software_test.c ${EOM_ROOT}/src/lib/eom/bind/graphics/software_renderer.c)
if(NOT APPLE)
  target_link_libraries(gl_software_test PRIVATE m)
endif()

# Native GLX backend against the stock XQuartz server. Skips (77) when no
# display is available; CI without XQuartz therefore stays green.
if(APPLE AND X11_LIBRARY)
  eom_regression(glx_native glx_native_test.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/glx_backend.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/gpu_caps.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/x11_present.c
    ${EOM_ROOT}/src/lib/eom/bind/graphics/x11_error_scope.c)
  target_include_directories(glx_native_test PRIVATE ${X11_INCLUDE_DIR}
    ${EOM_ROOT}/src/lib/eom/bind/graphics ${CMAKE_BINARY_DIR}/hostinclude)
  target_link_libraries(glx_native_test PRIVATE ${X11_LIBRARY} ${XEXT_LIBRARY}
    "-framework OpenGL" "-framework IOSurface" "-framework CoreFoundation"
    "-framework ApplicationServices" "-framework ImageIO")
  set_tests_properties(glx_native_regression PROPERTIES SKIP_RETURN_CODE 77)
endif()

# IOSurface <-> GL <-> Metal interoperability. Headless: needs CGL and a GPU,
# not an X server. Skips (77) where the frameworks are unavailable.
if(APPLE)
  eom_regression(gpu_interop gpu_interop_test.m
    ${EOM_ROOT}/src/lib/eom/bind/graphics/gpu_interop.m)
  target_link_libraries(gpu_interop_test PRIVATE
    "-framework OpenGL" "-framework IOSurface" "-framework Metal"
    "-framework CoreVideo" "-framework Foundation" "-framework CoreFoundation")
  set_tests_properties(gpu_interop_regression PROPERTIES SKIP_RETURN_CODE 77)

  # Shared CGL context visibility and the thread that may perform the
  # IOSurface import. Headless like gpu_interop.
  eom_regression(gpu_cgl_share gpu_cgl_share_test.m)
  target_link_libraries(gpu_cgl_share_test PRIVATE
    "-framework OpenGL" "-framework IOSurface" "-framework CoreFoundation")
  set_tests_properties(gpu_cgl_share_regression PROPERTIES SKIP_RETURN_CODE 77)

  # NV12 (VideoToolbox layout) -> Metal GPU conversion -> BGRA IOSurface.
  eom_regression(va_nv12_metal va_nv12_metal_test.m)
  target_link_libraries(va_nv12_metal_test PRIVATE
    "-framework Metal" "-framework IOSurface" "-framework CoreVideo"
    "-framework CoreFoundation" "-framework Foundation")
  set_tests_properties(va_nv12_metal_regression PROPERTIES SKIP_RETURN_CODE 77)
endif()

# The legacy syscall shim currently targets Linux amd64 only.
if(EOM_ARCH MATCHES "^(x86_64|AMD64|amd64)$")
  eom_regression(glx_abi glx_abi_test.c ${EOM_ROOT}/src/lib/eom/bind/gl_shim.c)
  target_include_directories(glx_abi_test PRIVATE "${EOM_ROOT}/include/eom/bind/include")
  # Host-side ABI test: the guest syscall transport cannot run on macOS.
  target_compile_definitions(glx_abi_test PRIVATE EOM_GL_SHIM_HOST_TEST)
endif()

# Device-free OpenAL ABI and extension allowlist regression.
add_library(openal_mock SHARED openal_mock.c)
target_include_directories(openal_mock PRIVATE "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/include")
add_executable(openal_bridge_test openal_bridge_test.c ${EOM_ROOT}/src/lib/eom/bind/audio/openal_bridge.c)
target_include_directories(openal_bridge_test PRIVATE "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/include")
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
    ${EOM_ROOT}/src/lib/eom/bind/vulkan_native_shim.c)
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

# File transfer ABI against real regular files in a matching guest root.
if(APPLE AND TARGET eom_cli AND EXISTS "${EOM_GUEST_ROOT}/usr/bin/python3")
  add_test(NAME eom_file_transfer_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}"
    --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/file_transfer_guest.py)
  set_tests_properties(eom_file_transfer_regression PROPERTIES TIMEOUT 60)
endif()

# Guest VA-API DRM PRIME export through /dev/dri/renderD128. Only registered
# when the guest VA modules have already been built (modules-va is opt-in).
if(EXISTS "${CMAKE_BINARY_DIR}/modules/va/elfonmac_drv_video.so" AND
   EXISTS "${EOM_GUEST_ROOT}/usr/bin/python3")
  add_test(NAME va_prime_export_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --vaapi
    --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/va_prime_export_guest.py)
  set_tests_properties(va_prime_export_regression PROPERTIES TIMEOUT 60)
  add_test(NAME va_buffer_handle_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --vaapi
    --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/va_buffer_handle_guest.py)
  set_tests_properties(va_buffer_handle_regression PROPERTIES TIMEOUT 60)
  add_test(NAME va_surface_formats_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --vaapi
    --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/va_surface_formats_guest.py)
  set_tests_properties(va_surface_formats_regression PROPERTIES TIMEOUT 60)
  # Legacy vaPutSurface presentation into a real X11 window, verified with
  # XGetImage (exits 77 without a display).
  add_test(NAME va_put_surface_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}"
    --x11 --vaapi --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/va_put_surface_guest.py)
  set_tests_properties(va_put_surface_regression PROPERTIES
    TIMEOUT 60 SKIP_RETURN_CODE 77)
endif()

# EGL DMA-BUF import + glEGLImageTargetTexture2DOES through the guest GL shims.
if(EXISTS "${CMAKE_BINARY_DIR}/modules/gpu/libEGL.so.1" AND
   EXISTS "${CMAKE_BINARY_DIR}/modules/va/elfonmac_drv_video.so" AND
   EXISTS "${EOM_GUEST_ROOT}/usr/bin/python3")
  add_test(NAME egl_dmabuf_import_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}"
    --x11 --gpu --vaapi --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/egl_dmabuf_import_guest.py)
  set_tests_properties(egl_dmabuf_import_regression PROPERTIES
    TIMEOUT 60 SKIP_RETURN_CODE 77)
endif()

# EGL pbuffer make-current: the pbuffer sentinel must never be queried as an
# X11 window (VLC's OpenGL probe aborted with BadWindow before the fix).
if(EXISTS "${CMAKE_BINARY_DIR}/modules/gpu/libEGL.so.1" AND
   EXISTS "${EOM_GUEST_ROOT}/usr/bin/python3")
  add_test(NAME egl_pbuffer_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}"
    --x11 --gpu --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/egl_pbuffer_guest.py)
  set_tests_properties(egl_pbuffer_regression PROPERTIES
    TIMEOUT 60 SKIP_RETURN_CODE 77)
  # NPOT advertisement + GL_UNPACK_ROW_LENGTH forwarding, checked at pixel
  # level for RGBA (subpictures) and GL_RED (video planes).
  add_test(NAME gl_rowlen_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}"
    --x11 --gpu --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/gl_rowlen_guest.py)
  set_tests_properties(gl_rowlen_regression PROPERTIES
    TIMEOUT 60 SKIP_RETURN_CODE 77)
  # EGL window-surface semantics on the default CGL backend and on the
  # opt-in native GLX backend: surface geometry after resize, swap interval
  # acceptance, EGL_SWAP_BEHAVIOR/EGL_BUFFER_AGE, context sharing.
  add_test(NAME egl_window_semantics_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}"
    --x11 --gpu --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/egl_glx_semantics_guest.py cgl)
  set_tests_properties(egl_window_semantics_regression PROPERTIES
    TIMEOUT 60 SKIP_RETURN_CODE 77)
  add_test(NAME egl_glx_semantics_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}"
    --x11 --gpu --bind "${PROJECT_SOURCE_DIR}/tests:/mnt/eom-tests"
    /usr/bin/python3 /mnt/eom-tests/egl_glx_semantics_guest.py glx)
  set_tests_properties(egl_glx_semantics_regression PROPERTIES
    TIMEOUT 60 SKIP_RETURN_CODE 77 ENVIRONMENT "EOM_PRESENT=glx")
endif()

# Real guest consumer of the DRM PRIME -> Vulkan per-plane import: FFmpeg
# decodes H.264 on the virtual VA-API device, maps the surface to DRM PRIME and
# the guest Vulkan shim imports the NV12 planes as R8/RG8. Cross-compiled with
# zig against the guest rootfs (FFmpeg headers come from the host install; the
# guest libav* versions in assets/eom-alpine match them).
find_program(EOM_ZIG zig)
find_path(EOM_FFMPEG_INCLUDE libavcodec/avcodec.h
  HINTS /opt/homebrew/include /opt/local/include /usr/local/include)
# The headers must match the guest libav* ABI (63.x/61.x in assets/eom-alpine).
set(EOM_FFMPEG_ABI_OK 0)
if(EOM_FFMPEG_INCLUDE)
  file(STRINGS "${EOM_FFMPEG_INCLUDE}/libavcodec/version_major.h" _avcodec_major
       REGEX "^#define LIBAVCODEC_VERSION_MAJOR")
  file(STRINGS "${EOM_FFMPEG_INCLUDE}/libavutil/version.h" _avutil_major
       REGEX "^#define LIBAVUTIL_VERSION_MAJOR")
  if(_avcodec_major MATCHES " 63$" AND _avutil_major MATCHES " 61$")
    set(EOM_FFMPEG_ABI_OK 1)
  endif()
endif()
if(APPLE AND EOM_ZIG AND EOM_FFMPEG_ABI_OK AND EOM_GUEST_TARGET AND EOM_GUEST_ROOT AND
   EXISTS "${EOM_GUEST_ROOT}/usr/lib/libavcodec.so.63" AND
   EXISTS "${EOM_GUEST_ROOT}/usr/lib/libavutil.so.61")
  set(EOM_VK_PRIME_GUEST "${CMAKE_CURRENT_BINARY_DIR}/vulkan_prime_guest.elf")
  add_custom_command(
    OUTPUT "${EOM_VK_PRIME_GUEST}"
    COMMAND ${EOM_ZIG} cc -target "${EOM_GUEST_TARGET}" -O2
            -I "${PROJECT_SOURCE_DIR}/include" -I "${EOM_FFMPEG_INCLUDE}"
            -L "${EOM_GUEST_ROOT}/usr/lib"
            -o "${EOM_VK_PRIME_GUEST}" "${CMAKE_CURRENT_SOURCE_DIR}/vulkan_prime_guest.c"
            -l:libavcodec.so.63 -l:libavutil.so.61
            "${CMAKE_BINARY_DIR}/modules/gpu/libvulkan.so.1"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vulkan_prime_guest.c" modules-gpu modules-va
    COMMENT "Building the guest Vulkan DRM PRIME consumer"
    VERBATIM)
  add_custom_target(vulkan_prime_guest_elf DEPENDS "${EOM_VK_PRIME_GUEST}")
  add_test(NAME vulkan_prime_guest_build
    COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target vulkan_prime_guest_elf)
  set_tests_properties(vulkan_prime_guest_build PROPERTIES
    FIXTURES_SETUP vulkan_prime_guest TIMEOUT 300)
  add_test(NAME vulkan_prime_guest_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --gpu --vaapi
    --bind "${CMAKE_CURRENT_SOURCE_DIR}:/mnt/eom-tests"
    --bind "${CMAKE_CURRENT_BINARY_DIR}:/mnt/eom-bin"
    /mnt/eom-bin/vulkan_prime_guest.elf /mnt/eom-tests/media/h264_64x64.h264)
  set_tests_properties(vulkan_prime_guest_regression PROPERTIES
    FIXTURES_REQUIRED vulkan_prime_guest TIMEOUT 120 SKIP_RETURN_CODE 77)
endif()

# pthread_cancel must interrupt the waits a library hits while tearing down
# threads (condvar, semaphore, pipe read). The guest arms alarm(20), so a lost
# wake turns into a failed test instead of a hung one.
if(EOM_ZIG AND EOM_GUEST_TARGET)
  set(EOM_CANCEL_GUEST "${CMAKE_CURRENT_BINARY_DIR}/cancel_guest.elf")
  add_custom_command(
    OUTPUT "${EOM_CANCEL_GUEST}"
    COMMAND ${EOM_ZIG} cc -target "${EOM_GUEST_TARGET}" -O1 -pthread
            -o "${EOM_CANCEL_GUEST}" "${CMAKE_CURRENT_SOURCE_DIR}/cancel_guest.c"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cancel_guest.c"
    COMMENT "Building the guest pthread_cancel probe"
    VERBATIM)
  add_custom_target(cancel_guest_elf DEPENDS "${EOM_CANCEL_GUEST}")
  add_test(NAME cancel_guest_build
    COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target cancel_guest_elf)
  set_tests_properties(cancel_guest_build PROPERTIES
    FIXTURES_SETUP cancel_guest TIMEOUT 300)
  add_test(NAME cancel_guest_regression COMMAND
    $<TARGET_FILE:eom_cli> "${EOM_CANCEL_GUEST}")
  set_tests_properties(cancel_guest_regression PROPERTIES
    FIXTURES_REQUIRED cancel_guest TIMEOUT 90)

  # Raw Linux futex ABI probes: absolute WAIT_BITSET deadline, PI handoff and
  # robust-list exit after the owner dies. Verified on the ARM64 backend.
  if(EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
    set(EOM_FUTEX_GUESTS futex_wait_bitset_guest pi_futex_guest pi_requeue_guest robust_futex_guest robust_pending_guest pi_robust_stress_guest pi_requeue_stress_guest futex_waitv_mixed_guest)
    set(_eom_futex_elfs "")
    foreach(g ${EOM_FUTEX_GUESTS})
      set(_elf "${CMAKE_CURRENT_BINARY_DIR}/${g}.elf")
      add_custom_command(
        OUTPUT "${_elf}"
        COMMAND ${EOM_ZIG} cc -target "${EOM_GUEST_TARGET}" -static -O1 -pthread
                -o "${_elf}" "${CMAKE_CURRENT_SOURCE_DIR}/${g}.c"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${g}.c"
        COMMENT "Building guest futex probe ${g}"
        VERBATIM)
      list(APPEND _eom_futex_elfs "${_elf}")
    endforeach()
    add_custom_target(futex_guests_elf DEPENDS ${_eom_futex_elfs})
    add_test(NAME futex_guests_build
      COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target futex_guests_elf)
    set_tests_properties(futex_guests_build PROPERTIES
      FIXTURES_SETUP futex_guests TIMEOUT 300)
    foreach(g ${EOM_FUTEX_GUESTS})
      add_test(NAME ${g}_regression COMMAND
        $<TARGET_FILE:eom_cli> "${CMAKE_CURRENT_BINARY_DIR}/${g}.elf")
      set_tests_properties(${g}_regression PROPERTIES
        FIXTURES_REQUIRED futex_guests TIMEOUT 90)
    endforeach()
    if(EOM_ENABLE_HVF)
      set(EOM_HVF_PI_GUEST "${CMAKE_CURRENT_BINARY_DIR}/hvf_pi_futex_guest.elf")
      add_custom_command(
        OUTPUT "${EOM_HVF_PI_GUEST}"
        COMMAND ${EOM_ZIG} cc -target "${EOM_GUEST_TARGET}" -static -O1 -pthread
                -o "${EOM_HVF_PI_GUEST}"
                "${CMAKE_CURRENT_SOURCE_DIR}/hvf_pi_futex_guest.c"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/hvf_pi_futex_guest.c"
        COMMENT "Building the HVF PI futex probe"
        VERBATIM)
      add_custom_target(hvf_pi_futex_guest_elf DEPENDS "${EOM_HVF_PI_GUEST}")
      add_test(NAME hvf_pi_futex_guest_build
        COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}"
                --target hvf_pi_futex_guest_elf)
      set_tests_properties(hvf_pi_futex_guest_build PROPERTIES
        FIXTURES_SETUP hvf_pi_futex_guest TIMEOUT 300)
      add_test(NAME hvf_pi_futex_regression COMMAND
        $<TARGET_FILE:eom_cli> --backend=hvf "${EOM_HVF_PI_GUEST}")
      set_tests_properties(hvf_pi_futex_regression PROPERTIES
        FIXTURES_REQUIRED hvf_pi_futex_guest TIMEOUT 90)
      add_test(NAME hvf_pi_requeue_regression COMMAND
        $<TARGET_FILE:eom_cli> --backend=hvf
        "${CMAKE_CURRENT_BINARY_DIR}/pi_requeue_guest.elf")
      set_tests_properties(hvf_pi_requeue_regression PROPERTIES
        FIXTURES_REQUIRED futex_guests TIMEOUT 90)
    endif()
  endif()

  # Signal/ucontext fidelity probes: masks and 64-bit sigsets, SA_RESTART,
  # SA_ONSTACK, RT delivery, FP state, edited ucontext and explicit
  # rt_sigreturn. Verified on the ARM64 backend.
  if(EOM_ARCH MATCHES "^(arm64|aarch64|AARCH64)$")
    set(EOM_SIGNAL_GUESTS
        rt_signal_guest rt_sigreturn_guest sigframe_guest sa_restart_guest
        sa_restart_readv_guest sigset64_guest rt_async_guest fp_signal_guest
        sa_nested_guest sigreturn_regs_guest sa_resethand_guest
        sigreturn_mask_guest signalfd_guest)
    set(_eom_signal_elfs "")
    foreach(g ${EOM_SIGNAL_GUESTS})
      set(_elf "${CMAKE_CURRENT_BINARY_DIR}/${g}.elf")
      add_custom_command(
        OUTPUT "${_elf}"
        COMMAND ${EOM_ZIG} cc -target "${EOM_GUEST_TARGET}" -static -O1 -pthread
                -o "${_elf}" "${CMAKE_CURRENT_SOURCE_DIR}/${g}.c"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${g}.c"
        COMMENT "Building guest signal probe ${g}"
        VERBATIM)
      list(APPEND _eom_signal_elfs "${_elf}")
    endforeach()
    add_custom_target(signal_guests_elf DEPENDS ${_eom_signal_elfs})
    add_test(NAME signal_guests_build
      COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target signal_guests_elf)
    set_tests_properties(signal_guests_build PROPERTIES
      FIXTURES_SETUP signal_guests TIMEOUT 300)
    foreach(g ${EOM_SIGNAL_GUESTS})
      add_test(NAME ${g}_regression COMMAND
        $<TARGET_FILE:eom_cli> "${CMAKE_CURRENT_BINARY_DIR}/${g}.elf")
      set_tests_properties(${g}_regression PROPERTIES
        FIXTURES_REQUIRED signal_guests TIMEOUT 90)
    endforeach()
  endif()

  # chroot(2) nao muda o cwd: depois de um chroot aninhado, caminhos
  # relativos continuam resolvendo a partir do cwd antigo enquanto "/" ja
  # aponta para a nova raiz.
  set(EOM_NESTED_CWD_GUEST "${CMAKE_CURRENT_BINARY_DIR}/chroot_nested_cwd_guest.elf")
  add_custom_command(
    OUTPUT "${EOM_NESTED_CWD_GUEST}"
    COMMAND ${EOM_ZIG} cc -target "${EOM_GUEST_TARGET}" -O1
            -o "${EOM_NESTED_CWD_GUEST}" "${CMAKE_CURRENT_SOURCE_DIR}/chroot_nested_cwd_guest.c"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/chroot_nested_cwd_guest.c"
    COMMENT "Building the nested chroot cwd probe"
    VERBATIM)
  add_custom_target(chroot_nested_cwd_guest_elf DEPENDS "${EOM_NESTED_CWD_GUEST}")
  add_test(NAME chroot_nested_cwd_build
    COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target chroot_nested_cwd_guest_elf)
  set_tests_properties(chroot_nested_cwd_build PROPERTIES
    FIXTURES_SETUP chroot_nested_cwd TIMEOUT 300)
  add_test(NAME chroot_nested_cwd_regression COMMAND
    $<TARGET_FILE:eom_cli> "${EOM_NESTED_CWD_GUEST}")
  set_tests_properties(chroot_nested_cwd_regression PROPERTIES
    FIXTURES_REQUIRED chroot_nested_cwd TIMEOUT 60)
endif()

# VLC 3.0 shutdown: after EOF the player must exit on its own. The decoder
# parks with a pending cancellation, so the cancel signal must interrupt its
# futex wait (docs/GPU_INTEROP.md 8.12). Skips (77) without the rootfs.
if(APPLE AND TARGET eom_cli AND EOM_GUEST_ROOT)
  add_test(NAME vlc_shutdown_regression COMMAND
    /usr/bin/python3 "${CMAKE_CURRENT_SOURCE_DIR}/vlc_shutdown_guest.py"
    $<TARGET_FILE:eom_cli> "${EOM_GUEST_ROOT}")
  set_tests_properties(vlc_shutdown_regression PROPERTIES
    TIMEOUT 60 SKIP_RETURN_CODE 77)
endif()

# Static TLS after the first thread creation through the libc stub: the
# frozen layout must reject a new TLS module instead of exposing stale TLS.
# Skips (77) when ld.lld is unavailable.
if(APPLE AND TARGET eom_cli AND EOM_PYTHON3)
  add_test(NAME libc_stub_tls_regression COMMAND
    "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/libc_stub_tls_regression.py"
    $<TARGET_FILE:eom_cli>)
  set_tests_properties(libc_stub_tls_regression PROPERTIES
    TIMEOUT 120 SKIP_RETURN_CODE 77)
endif()

# Chroot aninhado no backend nativo: chroot(2) dentro do chroot emulado,
# inclusive para dentro de bind mounts (binds abaixo da nova raiz sao
# rebaseados e o que fica fora deixa de resolver).
if(APPLE AND TARGET eom_cli AND EOM_PYTHON3)
  if(EOM_ARCH MATCHES "^(x86_64|AMD64|amd64)$")
    set(_eom_busybox_default "${PROJECT_SOURCE_DIR}/tests/linux_amd64/busybox-linux-x64")
    set(_eom_busybox_machine 62)
  else()
    set(_eom_busybox_default "${PROJECT_SOURCE_DIR}/assets/busybox.elf")
    set(_eom_busybox_machine 183)
  endif()
  set(EOM_TEST_BUSYBOX "" CACHE FILEPATH "Static Linux BusyBox matching the launcher ISA")
  set(_eom_busybox "${EOM_TEST_BUSYBOX}")
  if(NOT _eom_busybox)
    set(_eom_busybox "${_eom_busybox_default}")
  endif()
  add_test(NAME chroot_nested_smoke COMMAND
    "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/chroot_nested_smoke.py"
    --launcher $<TARGET_FILE:eom_cli>
    --guest "${_eom_busybox}" --machine "${_eom_busybox_machine}")
  set_tests_properties(chroot_nested_smoke PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
  add_test(NAME no_root_identity_smoke COMMAND
    "${EOM_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/no_root_identity_smoke.py"
    $<TARGET_FILE:eom_cli> "${_eom_busybox}")
  set_tests_properties(no_root_identity_smoke PROPERTIES TIMEOUT 30)
endif()

# Guest OpenCL kernel execution: clBuildProgram + NDRange + buffer
# roundtrip through the OpenCL shim. The shim comes from modules-gpu.
if(EOM_ZIG AND EOM_GUEST_TARGET AND EOM_GUEST_ROOT AND
   EXISTS "${EOM_GUEST_ROOT}/usr/lib/libc.so")
  set(EOM_OPENCL_GUEST_DIR "${CMAKE_CURRENT_BINARY_DIR}/opencl_guest")
  set(EOM_OPENCL_GUEST_ELF "${EOM_OPENCL_GUEST_DIR}/opencl-vector-add.elf")
  add_custom_command(
    OUTPUT "${EOM_OPENCL_GUEST_ELF}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${EOM_OPENCL_GUEST_DIR}/lib"
    COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_BINARY_DIR}/modules/gpu/libOpenCL.so.1"
            "${EOM_OPENCL_GUEST_DIR}/lib/libOpenCL.so.1"
    COMMAND ${CMAKE_COMMAND} -E create_symlink libOpenCL.so.1
            "${EOM_OPENCL_GUEST_DIR}/lib/libOpenCL.so"
    COMMAND ${EOM_ZIG} cc -target "${EOM_GUEST_TARGET}" -nostdlib -O0
            -fno-builtin -fno-sanitize=all -I "${PROJECT_SOURCE_DIR}/include"
            -L "${EOM_OPENCL_GUEST_DIR}/lib" -Wl,-e,main
            -Wl,-rpath,'$ORIGIN/lib'
            -o "${EOM_OPENCL_GUEST_ELF}"
            "${CMAKE_CURRENT_SOURCE_DIR}/opencl_vector_add_linux.c" -lOpenCL
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/opencl_vector_add_linux.c" modules-gpu
    COMMENT "Building the guest OpenCL vector-add probe"
    VERBATIM)
  add_custom_target(opencl_vector_add_guest DEPENDS "${EOM_OPENCL_GUEST_ELF}")
  add_test(NAME opencl_vector_add_build COMMAND
    ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target opencl_vector_add_guest)
  set_tests_properties(opencl_vector_add_build PROPERTIES
    FIXTURES_SETUP opencl_guest TIMEOUT 300)
  add_test(NAME opencl_vector_add_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --gpu
    --bind "${EOM_OPENCL_GUEST_DIR}:/mnt/eom-oc"
    /mnt/eom-oc/opencl-vector-add.elf)
  set_tests_properties(opencl_vector_add_regression PROPERTIES
    FIXTURES_REQUIRED opencl_guest TIMEOUT 60)
  if(EXISTS "${EOM_GUEST_ROOT}/usr/bin/clinfo")
    add_test(NAME opencl_clinfo_regression COMMAND
      $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --gpu /usr/bin/clinfo)
    set_tests_properties(opencl_clinfo_regression PROPERTIES
      FIXTURES_REQUIRED opencl_guest TIMEOUT 60
      PASS_REGULAR_EXPRESSION "OpenCL 1\\.2"
      FAIL_REGULAR_EXPRESSION "Number of platforms +0")
  endif()
endif()

# Guest EGL/GLES2 probes: depth occlusion on a headless pbuffer and FBO
# tracking after an X11 window resize (77 without a display).
if(EOM_ZIG AND EOM_GUEST_TARGET AND EOM_GUEST_ROOT AND
   EXISTS "${EOM_GUEST_ROOT}/usr/include/EGL/egl.h" AND
   EXISTS "${EOM_GUEST_ROOT}/usr/lib/libc.so")
  set(EOM_GLES_GUEST_DIR "${CMAKE_CURRENT_BINARY_DIR}/gles_guest")
  set(EOM_GLES_DEPTH_ELF "${EOM_GLES_GUEST_DIR}/gles_depth_probe.elf")
  set(EOM_GLES_RESIZE_ELF "${EOM_GLES_GUEST_DIR}/gles_resize_probe.elf")
  set(EOM_GLES_COMMON
      -target "${EOM_GUEST_TARGET}" -nostdlib -O1 -fno-builtin
      -I "${EOM_GUEST_ROOT}/usr/include" -I "${PROJECT_SOURCE_DIR}/include"
      -L "${CMAKE_BINARY_DIR}/modules/gpu" -L "${EOM_GUEST_ROOT}/usr/lib"
      -Wl,-e,main -Wl,--allow-shlib-undefined -Wl,--no-as-needed)
  add_custom_command(
    OUTPUT "${EOM_GLES_DEPTH_ELF}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${EOM_GLES_GUEST_DIR}"
    COMMAND ${EOM_ZIG} cc ${EOM_GLES_COMMON} -o "${EOM_GLES_DEPTH_ELF}"
            "${CMAKE_CURRENT_SOURCE_DIR}/gles_depth_probe.c"
            -l:libEGL.so.1 -l:libGLESv2.so.2 -l:libc.so
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gles_depth_probe.c"
            "${PROJECT_SOURCE_DIR}/include/eom/tests/guest_probe_io.h" modules-gpu
    COMMENT "Building the guest EGL/GLES2 depth probe"
    VERBATIM)
  add_custom_target(gles_depth_guest DEPENDS "${EOM_GLES_DEPTH_ELF}")
  add_test(NAME gles_depth_build COMMAND
    ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target gles_depth_guest)
  set_tests_properties(gles_depth_build PROPERTIES
    FIXTURES_SETUP gles_depth TIMEOUT 300)
  add_test(NAME gles_depth_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --gpu
    --bind "${EOM_GLES_GUEST_DIR}:/mnt/eom-bin" /mnt/eom-bin/gles_depth_probe.elf)
  set_tests_properties(gles_depth_regression PROPERTIES
    FIXTURES_REQUIRED gles_depth TIMEOUT 60)

  if(EXISTS "${EOM_GUEST_ROOT}/usr/lib/libX11.so.6")
    add_custom_command(
      OUTPUT "${EOM_GLES_RESIZE_ELF}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${EOM_GLES_GUEST_DIR}"
      COMMAND ${EOM_ZIG} cc ${EOM_GLES_COMMON} -o "${EOM_GLES_RESIZE_ELF}"
              "${CMAKE_CURRENT_SOURCE_DIR}/gles_resize_probe.c"
              -l:libEGL.so.1 -l:libGLESv2.so.2 -l:libX11.so.6 -l:libc.so
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gles_resize_probe.c"
              "${PROJECT_SOURCE_DIR}/include/eom/tests/guest_probe_io.h" modules-gpu
      COMMENT "Building the guest EGL/GLES2 resize probe"
      VERBATIM)
    add_custom_target(gles_resize_guest DEPENDS "${EOM_GLES_RESIZE_ELF}")
    add_test(NAME gles_resize_build COMMAND
      ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target gles_resize_guest)
    set_tests_properties(gles_resize_build PROPERTIES
      FIXTURES_SETUP gles_resize TIMEOUT 300)
    add_test(NAME gles_resize_regression COMMAND
      $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --x11 --gpu
      --bind "${EOM_GLES_GUEST_DIR}:/mnt/eom-bin" /mnt/eom-bin/gles_resize_probe.elf)
    set_tests_properties(gles_resize_regression PROPERTIES
      FIXTURES_REQUIRED gles_resize TIMEOUT 60 SKIP_RETURN_CODE 77)

    # MSAA window present: the 4x bridge FBO is resolved before hw_present and
    # the window content is checked with XGetImage (77 without a display).
    set(EOM_GLES_MSAA_ELF "${EOM_GLES_GUEST_DIR}/gles_msaa_present_probe.elf")
    add_custom_command(
      OUTPUT "${EOM_GLES_MSAA_ELF}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${EOM_GLES_GUEST_DIR}"
      COMMAND ${EOM_ZIG} cc ${EOM_GLES_COMMON} -o "${EOM_GLES_MSAA_ELF}"
              "${CMAKE_CURRENT_SOURCE_DIR}/gles_msaa_present_probe.c"
              -l:libEGL.so.1 -l:libGLESv2.so.2 -l:libX11.so.6 -l:libc.so
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gles_msaa_present_probe.c"
              "${PROJECT_SOURCE_DIR}/include/eom/tests/guest_probe_io.h" modules-gpu
      COMMENT "Building the guest EGL/GLES3 MSAA present probe"
      VERBATIM)
    add_custom_target(gles_msaa_present_guest DEPENDS "${EOM_GLES_MSAA_ELF}")
    add_test(NAME gles_msaa_present_build COMMAND
      ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target gles_msaa_present_guest)
    set_tests_properties(gles_msaa_present_build PROPERTIES
      FIXTURES_SETUP gles_msaa_present TIMEOUT 300)
    add_test(NAME gles_msaa_present_regression COMMAND
      $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --x11 --gpu
      --bind "${EOM_GLES_GUEST_DIR}:/mnt/eom-bin" /mnt/eom-bin/gles_msaa_present_probe.elf)
    set_tests_properties(gles_msaa_present_regression PROPERTIES
      FIXTURES_REQUIRED gles_msaa_present TIMEOUT 60 SKIP_RETURN_CODE 77)
  endif()

  # ES3: EGL config/context bits plus VAO, sampler objects, glTexStorage2D and
  # ES3 shaders on an EGL pbuffer (no X display needed).
  set(EOM_GLES3_ELF "${EOM_GLES_GUEST_DIR}/gles3_probe.elf")
  add_custom_command(
    OUTPUT "${EOM_GLES3_ELF}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${EOM_GLES_GUEST_DIR}"
    COMMAND ${EOM_ZIG} cc ${EOM_GLES_COMMON} -o "${EOM_GLES3_ELF}"
            "${CMAKE_CURRENT_SOURCE_DIR}/gles3_probe.c"
            -l:libEGL.so.1 -l:libGLESv2.so.2 -l:libc.so
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gles3_probe.c"
            "${PROJECT_SOURCE_DIR}/include/eom/tests/guest_probe_io.h" modules-gpu
    COMMENT "Building the guest EGL/GLES3 probe"
    VERBATIM)
  add_custom_target(gles3_guest DEPENDS "${EOM_GLES3_ELF}")
  add_test(NAME gles3_build COMMAND
    ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target gles3_guest)
  set_tests_properties(gles3_build PROPERTIES
    FIXTURES_SETUP gles3 TIMEOUT 300)
  add_test(NAME gles3_regression COMMAND
    $<TARGET_FILE:eom_cli> --root "${EOM_GUEST_ROOT}" --gpu
    --bind "${EOM_GLES_GUEST_DIR}:/mnt/eom-bin" /mnt/eom-bin/gles3_probe.elf)
  set_tests_properties(gles3_regression PROPERTIES
    FIXTURES_REQUIRED gles3 TIMEOUT 60)
endif()

# Real OpenAL device/capability smoke through the guest shim (the script
# builds the guest binary with the guest linker and runs it under --gpu).
if(EOM_GUEST_ROOT AND EXISTS "${EOM_GUEST_ROOT}/usr/include/dlfcn.h" AND
   EXISTS "${EOM_GUEST_ROOT}/usr/bin/ld.bfd")
  find_program(EOM_TIMEOUT timeout)
  if(EOM_TIMEOUT)
    add_test(NAME gpu_modules_build COMMAND
      ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target modules-gpu)
    set_tests_properties(gpu_modules_build PROPERTIES
      FIXTURES_SETUP gpu_modules TIMEOUT 300)
    add_test(NAME openal_smoke_regression COMMAND
      ${CMAKE_COMMAND} -E env "ELFONMAC_BIN=$<TARGET_FILE:eom_cli>"
      "ELFONMAC_LIB_PATH=${CMAKE_BINARY_DIR}/modules/gpu" "EOM_GUEST_TARGET=${EOM_GUEST_TARGET}"
      sh "${CMAKE_CURRENT_SOURCE_DIR}/run_openal_smoke.sh" "${EOM_GUEST_ROOT}"
      "${CMAKE_CURRENT_BINARY_DIR}/openal-smoke")
    set_tests_properties(openal_smoke_regression PROPERTIES
      FIXTURES_REQUIRED gpu_modules TIMEOUT 180
      PASS_REGULAR_EXPRESSION "RESULT: PASS")
  endif()
endif()

# PPC32 parser smoke is independent of an old PowerPC SDK; execute when the
# selected host SDK provides Unicorn.
if(TARGET mom_cli)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(NAME mom_ppc_inspect COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/mom_ppc_smoke.py" $<TARGET_FILE:mom_cli>)
    set_tests_properties(mom_ppc_inspect PROPERTIES TIMEOUT 30)
    if(MOM_UNICORN_ROOT)
      add_test(NAME mom_ppc_execute COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/mom_ppc_smoke.py" $<TARGET_FILE:mom_cli> --execute)
      set_tests_properties(mom_ppc_execute PROPERTIES TIMEOUT 30)
    endif()
  endif()
endif()

if(TARGET mom_cli AND Python3_Interpreter_FOUND)
  add_test(NAME mom_ppc64_inspect COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/mom_ppc_smoke.py" $<TARGET_FILE:mom_cli> --ppc64)
  set_tests_properties(mom_ppc64_inspect PROPERTIES TIMEOUT 30)
  if(MOM_UNICORN_ROOT)
    add_test(NAME mom_ppc64_execute COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/mom_ppc_smoke.py" $<TARGET_FILE:mom_cli> --ppc64 --execute)
    set_tests_properties(mom_ppc64_execute PROPERTIES TIMEOUT 30)
  endif()
endif()

if(TARGET eom_cli AND Python3_Interpreter_FOUND)
  if(EOM_UNICORN_ROOT)
    foreach(cpu i386 ppc ppc64)
      add_test(NAME eom_unicorn_${cpu} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/eom_emulated_smoke.py" $<TARGET_FILE:eom_cli> unicorn ${cpu})
      set_tests_properties(eom_unicorn_${cpu} PROPERTIES TIMEOUT 30)
      add_test(NAME eom_unicorn_${cpu}_writev COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/eom_emulated_smoke.py" $<TARGET_FILE:eom_cli> unicorn ${cpu} --vector)
      set_tests_properties(eom_unicorn_${cpu}_writev PROPERTIES TIMEOUT 30)
      add_test(NAME eom_unicorn_${cpu}_vm COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/eom_static_vm_smoke.py" $<TARGET_FILE:eom_cli> unicorn ${cpu})
      set_tests_properties(eom_unicorn_${cpu}_vm PROPERTIES TIMEOUT 30)
      add_test(NAME eom_unicorn_${cpu}_dynamic_bootstrap COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/eom_dynamic_bootstrap_smoke.py" $<TARGET_FILE:eom_cli> ${cpu})
      set_tests_properties(eom_unicorn_${cpu}_dynamic_bootstrap PROPERTIES TIMEOUT 60)
    endforeach()
  endif()
  if(TARGET eomfex)
    add_test(NAME eom_fex_i386_smoke COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/eom_emulated_smoke.py" $<TARGET_FILE:eom_cli> fex i386)
    add_test(NAME eom_fex_i386_writev COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/eom_emulated_smoke.py" $<TARGET_FILE:eom_cli> fex i386 --vector)
    add_test(NAME eom_fex_i386_fd COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/eom_static_vm_smoke.py" $<TARGET_FILE:eom_cli> fex i386 --fd-only)
    set_tests_properties(eom_fex_i386_smoke eom_fex_i386_writev eom_fex_i386_fd PROPERTIES TIMEOUT 30
      ENVIRONMENT "EOM_FEXCORE_PATH=$<TARGET_FILE:eomfex>")
  endif()
endif()
if(TARGET mom_cli AND Python3_Interpreter_FOUND AND MOM_UNICORN_ROOT)
  add_test(NAME mom_unicorn_i386_smoke COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/eom_emulated_smoke.py" $<TARGET_FILE:mom_cli> unicorn i386 --macho)
  add_test(NAME mom_unicorn_i386_raw_bsd COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/eom_static_vm_smoke.py" $<TARGET_FILE:mom_cli> unicorn i386 --macho)
  set_tests_properties(mom_unicorn_i386_smoke mom_unicorn_i386_raw_bsd PROPERTIES TIMEOUT 30)
endif()
if(TARGET mom_cli AND TARGET momfex AND Python3_Interpreter_FOUND)
  add_test(NAME mom_fex_i386_raw_bsd COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/eom_static_vm_smoke.py" $<TARGET_FILE:mom_cli> fex i386 --macho)
  set_tests_properties(mom_fex_i386_raw_bsd PROPERTIES TIMEOUT 30 ENVIRONMENT "MOM_FEXCORE_PATH=$<TARGET_FILE:momfex>")
endif()
