#define _POSIX_C_SOURCE 200809L
#include "src/lib/bind/audio/openal_bridge.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
static _Thread_local unsigned depth;
uintptr_t eom_host_tls_enter(void) { return depth++; }
void eom_host_tls_leave(uintptr_t saved) { assert(depth == saved + 1); depth = (unsigned)saved; }
#define RESOLVE(ret, name, args) ret (*name) args = (ret (*) args)eom_openal_resolve(#name); assert(name)
int main(int argc, char **argv) {
  assert(argc == 2);
  assert(eom_openal_soname("libopenal.so.1"));
  assert(eom_openal_soname("/usr/lib/libopenal.so"));
  assert(!eom_openal_soname("libopenal.so.2"));
  assert(setenv("EOM_OPENAL_BACKEND", "auto", 1) == 0);
  assert(setenv("EOM_OPENAL_LIBRARY", argv[1], 1) == 0);
  assert(eom_openal_available());
  assert(!eom_openal_resolve("system"));
  assert(!eom_openal_resolve("alBufferCallbackSOFT"));
  RESOLVE(Device *, alcOpenDevice, (const char *));
  RESOLVE(char, alcCloseDevice, (Device *));
  RESOLVE(void, alListener3f, (int, float, float, float));
  RESOLVE(void, alGetListenerf, (int, float *));
  RESOLVE(float, alGetFloat, (int));
  RESOLVE(double, alGetDouble, (int));
  RESOLVE(const char *, alGetString, (int));
  RESOLVE(char, alIsExtensionPresent, (const char *));
  RESOLVE(void *, alGetProcAddress, (const char *));
  RESOLVE(const char *, alcGetString, (Device *, int));
  RESOLVE(void *, alcGetProcAddress, (Device *, const char *));
  Device *device = alcOpenDevice(0);
  assert(device);
  assert(alGetFloat(123) == 0.75f && alGetDouble(123) == 0.125);
  alListener3f(0, 0.25f, 0.5f, 0.75f);
  float value = 0;
  alGetListenerf(0, &value);
  assert(value == 1.5f);
  assert(!strcmp(alGetString(0xB004), "AL_EXT_FLOAT32"));
  assert(alIsExtensionPresent("AL_EXT_FLOAT32"));
  assert(!alIsExtensionPresent("AL_SOFT_callback_buffer"));
  assert(alGetProcAddress("alGetFloat") == (void *)alGetFloat);
  assert(!alGetProcAddress("alcOpenDevice"));
  assert(!alcGetProcAddress(device, "alGetFloat"));
  assert(!alcGetProcAddress(device, "alcEventCallbackSOFT"));
  assert(alcGetProcAddress(device, "alcRenderSamplesSOFT"));
  assert(!strcmp(alcGetString(device, 0x1006), "ALC_EXT_EFX ALC_EXT_thread_local_context ALC_SOFT_loopback"));
  assert(alcCloseDevice(device));
  assert(depth == 0);
  return 0;
}
