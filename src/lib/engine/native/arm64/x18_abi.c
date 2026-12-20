/* Per-thread transitions between the Darwin ABI and the guest ABI that owns
 * x18. Uses Apple's custom x18 ABI mode when the SDK and the running OS
 * provide it; older hosts keep the previous behaviour (no-ops here). */
#include "x18_abi.h"

#if defined(__aarch64__) || defined(__arm64__)

#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>

#if __has_include(<os/arch/arm64.h>)
#include <os/arch/arm64.h>
/* Weak so binaries still run on hosts without the API. */
extern void os_set_custom_x18_abi_enabled(bool) __attribute__((weak_import));
extern bool os_custom_x18_abi_enabled(void) __attribute__((weak_import));
#define EOM_X18_ABI_API 1
#endif

static _Thread_local unsigned x18_depth;

static int x18_api(void) {
#ifdef EOM_X18_ABI_API
  return os_set_custom_x18_abi_enabled != NULL && os_custom_x18_abi_enabled != NULL;
#else
  return 0;
#endif
}

static int x18_enabled(void) {
#ifdef EOM_X18_ABI_API
  return x18_api() && os_custom_x18_abi_enabled();
#else
  return 0;
#endif
}

static void x18_set(int enable) {
#ifdef EOM_X18_ABI_API
  if (x18_api())
    os_set_custom_x18_abi_enabled(enable != 0);
#else
  (void)enable;
#endif
}

/* Diagnostic switches (cached on first use, never in a signal context). */
static int x18_env_off(const char *name) {
  const char *v = getenv(name);
  return v && *v == '1';
}

/* The custom ABI integration is opt-in until the trampoline-exit call is
 * understood: EOM_X18_ABI=1 enables it. */
static int x18_abi_enabled(void) {
  const char *v = getenv("EOM_X18_ABI");
  return v && *v == '1';
}

void eom_x18_guest_enter(void) {
  if (!x18_abi_enabled() || x18_env_off("EOM_NO_X18_ENTER"))
    return;
  x18_depth++;
  if (x18_depth == 1 && !x18_enabled())
    x18_set(1);
}

void eom_x18_guest_leave(void) {
  if (!x18_abi_enabled() || x18_env_off("EOM_NO_X18_LEAVE"))
    return;
  if (!x18_depth)
    return;
  if (--x18_depth == 0 && x18_enabled())
    x18_set(0);
}

unsigned eom_x18_suspend(void) {
  unsigned saved = x18_depth;
  x18_depth = 0;
  if (saved && x18_enabled())
    x18_set(0);
  return saved;
}

#else

void eom_x18_guest_enter(void) {}
void eom_x18_guest_leave(void) {}
unsigned eom_x18_suspend(void) { return 0; }

#endif
