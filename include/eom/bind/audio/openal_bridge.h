#ifndef EOM_OPENAL_BRIDGE_H
#define EOM_OPENAL_BRIDGE_H
#include <stdint.h>
typedef struct ALCdevice_struct Device;
typedef struct ALCcontext_struct Context;
int eom_openal_soname(const char *name);
int eom_openal_available(void);
uintptr_t eom_openal_resolve(const char *name);
#endif
