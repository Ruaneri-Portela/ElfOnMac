/* Native OpenAL bridge for the built-in eager ELF linker. */
#include "eom/bind/audio/openal_bridge.h"
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

extern uintptr_t eom_host_tls_enter(void);
extern void eom_host_tls_leave(uintptr_t);
static void restore_tls(uintptr_t *saved) { eom_host_tls_leave(*saved); }
#define HOST_TLS uintptr_t saved_tls __attribute__((cleanup(restore_tls))) = eom_host_tls_enter()

_Static_assert(sizeof(int) == 4 && sizeof(float) == 4 && sizeof(double) == 8, "OpenAL ABI");
enum group { CORE, EFX, THREAD, LOOPBACK, GROUP_COUNT };
static struct {
#define EOM_AL(group, kind, ret, name, args, call) ret (*name) args;
#include "openal_symbols.def"
#undef EOM_AL
} api;
static unsigned ready[GROUP_COUNT];
static void *backend;
static pthread_once_t once = PTHREAD_ONCE_INIT;

int eom_openal_soname(const char *name) {
  if (!name) return 0;
  const char *slash = strrchr(name, '/');
  if (slash) name = slash + 1;
  return !strcmp(name, "libopenal.so") || !strcmp(name, "libopenal.so.1");
}
static int try_backend(const char *path) {
  void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!handle) return 0;
  for (unsigned i = 0; i < GROUP_COUNT; ++i) ready[i] = 1;
#define EOM_AL(group, kind, ret, name, args, call) \
  api.name = (ret (*) args)dlsym(handle, #name); if (!api.name) ready[group] = 0;
#include "openal_symbols.def"
#undef EOM_AL
  if (!ready[CORE]) {
    memset(&api, 0, sizeof(api));
    memset(ready, 0, sizeof(ready));
    dlclose(handle);
    return 0;
  }
  /* Pin the backend: guest function pointers and contexts may outlive dlclose. */
  backend = handle;
  if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[OpenAL] backend: %s\n", path);
  return 1;
}
static void init_backend(void) {
  const char *mode = getenv("EOM_OPENAL_BACKEND");
  if (mode && !strcmp(mode, "off")) return;
  if (mode && strcmp(mode, "auto") && strcmp(mode, "soft") && strcmp(mode, "apple")) return;
  const char *override = getenv("EOM_OPENAL_LIBRARY");
  if (override && *override) {
    if (override[0] == '/') try_backend(override);
    return;
  }
  if (!mode || strcmp(mode, "apple")) {
#ifdef __APPLE__
    static const char *const candidates[] = {
      "@executable_path/lib/libopenal.1.dylib",
      "@executable_path/lib/libopenal.dylib",
      "/opt/homebrew/opt/openal-soft/lib/libopenal.1.dylib",
      "/opt/homebrew/opt/openal-soft/lib/libopenal.dylib",
      "/usr/local/opt/openal-soft/lib/libopenal.1.dylib",
      "/usr/local/opt/openal-soft/lib/libopenal.dylib",
      "/opt/local/lib/libopenal.1.dylib", "/opt/local/lib/libopenal.dylib"
    };
#else
    static const char *const candidates[] = {"libopenal.so.1"};
#endif
    for (size_t i = 0; i < sizeof(candidates)/sizeof(candidates[0]); ++i)
      if (try_backend(candidates[i])) return;
  }
#ifdef __APPLE__
  if (!mode || strcmp(mode, "soft"))
    try_backend("/System/Library/Frameworks/OpenAL.framework/OpenAL");
#endif
}
int eom_openal_available(void) {
  pthread_once(&once, init_backend);
  return backend != NULL;
}

/* Fixed, nonvariadic signatures preserve FP registers and opaque handles. */
#define WRAP_VOID(ret, name, args, call) static ret bridge_##name args { HOST_TLS; api.name call; }
#define WRAP_RETURN(ret, name, args, call) static ret bridge_##name args { HOST_TLS; return api.name call; }
#define WRAP_SPECIAL(ret, name, args, call) static ret bridge_##name args;
#define EOM_AL(group, kind, ret, name, args, call) WRAP_##kind(ret, name, args, call)
#include "openal_symbols.def"
#undef EOM_AL

struct symbol { const char *name; enum group group; uintptr_t address; };
static const struct symbol symbols[] = {
#define EOM_AL(group, kind, ret, name, args, call) {#name, group, (uintptr_t)&bridge_##name},
#include "openal_symbols.def"
#undef EOM_AL
};
uintptr_t eom_openal_resolve(const char *name) {
  if (!name || name[0] != 'a' || name[1] != 'l') return 0;
  for (size_t i = 0; i < sizeof(symbols)/sizeof(symbols[0]); ++i)
    if (!strcmp(symbols[i].name, name))
      return eom_openal_available() && ready[symbols[i].group] ? symbols[i].address : 0;
  return 0;
}

/* Do not advertise extensions with unsupported functions or guest callbacks. */
struct extension { const char *name; enum group group; int alc; };
static const struct extension extensions[] = {
  {"AL_EXT_FLOAT32", CORE, 0}, {"AL_EXT_DOUBLE", CORE, 0},
  {"AL_EXT_MCFORMATS", CORE, 0}, {"AL_EXT_MULAW", CORE, 0},
  {"AL_EXT_ALAW", CORE, 0}, {"AL_EXT_IMA4", CORE, 0},
  {"AL_EXT_LINEAR_DISTANCE", CORE, 0}, {"AL_EXT_EXPONENT_DISTANCE", CORE, 0},
  {"AL_EXT_source_distance_model", CORE, 0}, {"AL_SOFT_loop_points", CORE, 0},
  {"AL_EXT_STEREO_ANGLES", CORE, 0}, {"AL_EXT_SOURCE_RADIUS", CORE, 0},
  {"ALC_ENUMERATION_EXT", CORE, 1}, {"ALC_ENUMERATE_ALL_EXT", CORE, 1},
  {"ALC_EXT_CAPTURE", CORE, 1}, {"ALC_EXT_disconnect", CORE, 1},
  {"ALC_EXT_EFX", EFX, 1}, {"ALC_EXT_thread_local_context", THREAD, 1},
  {"ALC_SOFT_loopback", LOOPBACK, 1}
};
static int allowed(const char *name, int alc) {
  if (!name) return 0;
  for (size_t i = 0; i < sizeof(extensions)/sizeof(extensions[0]); ++i)
    if (extensions[i].alc == alc && ready[extensions[i].group] &&
        !strcasecmp(extensions[i].name, name)) return 1;
  return 0;
}
static _Thread_local char extension_text[2][1024];
static const char *filter(const char *raw, int alc) {
  if (!raw) return NULL;
  char *out = extension_text[alc];
  size_t used = 0;
  while (*raw) {
    while (*raw == ' ') ++raw;
    const char *start = raw;
    while (*raw && *raw != ' ') ++raw;
    size_t n = (size_t)(raw - start);
    char token[128];
    if (!n || n >= sizeof(token)) continue;
    memcpy(token, start, n); token[n] = 0;
    if (!allowed(token, alc) || used + n + 2 > sizeof(extension_text[0])) continue;
    if (used) out[used++] = ' ';
    memcpy(out + used, token, n); used += n;
  }
  out[used] = 0;
  return out;
}
static const char *bridge_alGetString(int param) {
  HOST_TLS;
  const char *raw = api.alGetString(param);
  return param == 0xB004 ? filter(raw, 0) : raw;
}
static const char *bridge_alcGetString(Device *device, int param) {
  HOST_TLS;
  const char *raw = api.alcGetString(device, param);
  return param == 0x1006 ? filter(raw, 1) : raw;
}
static char bridge_alIsExtensionPresent(const char *name) {
  HOST_TLS;
  return name ? allowed(name, 0) && api.alIsExtensionPresent(name) : api.alIsExtensionPresent(name);
}
static char bridge_alcIsExtensionPresent(Device *device, const char *name) {
  HOST_TLS;
  return name ? allowed(name, 1) && api.alcIsExtensionPresent(device, name) : api.alcIsExtensionPresent(device, name);
}
static void *bridge_alGetProcAddress(const char *name) {
  HOST_TLS;
  if (!name) { (void)api.alGetProcAddress(name); return NULL; }
  return strncmp(name, "alc", 3) ? (void *)eom_openal_resolve(name) : NULL;
}
static void *bridge_alcGetProcAddress(Device *device, const char *name) {
  HOST_TLS;
  if (!name) { (void)api.alcGetProcAddress(device, name); return NULL; }
  return !strncmp(name, "alc", 3) ? (void *)eom_openal_resolve(name) : NULL;
}
