# OpenAL bridge

The native internal linker resolves a fixed allowlist of typed OpenAL AL/ALC functions. Device/context handles remain opaque. FP arguments and return values are preserved; each call uses the existing host TLS guard. Backend initialization is thread-safe and the selected library is pinned for the process lifetime.

Backend order: bundled OpenAL Soft, Homebrew/MacPorts, Apple OpenAL.framework. Set EOM_OPENAL_BACKEND to auto (default), soft, apple or off; an absolute EOM_OPENAL_LIBRARY overrides candidate discovery except in off mode. A backend missing any core export is rejected. Guest dlopen never selects an arbitrary host path.

Core playback, streaming, source/listener/buffer state, distance models, capture and device/context lifecycle are forwarded. Optional EFX, thread-local context and SOFT loopback require complete exported groups; unknown extensions and callback functions are hidden. AL/ALC extension strings use separate per-thread buffers valid until the next same-kind query on that thread. Backend-only proc-address extensions are not implemented.

Run the device-free regression: `ctest --test-dir build -R openal_bridge --output-on-failure`. Linux host-only builds use -DEOM_PORTABLE_TESTS_ONLY=ON. Real hardware, capture permissions, native guest ABI, actual Linux applications and HVF require separate verification. This is not a replacement for a general-purpose Linux dynamic loader.
