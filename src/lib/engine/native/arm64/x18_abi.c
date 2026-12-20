/* ARM64 x18 strategy selection and Darwin/guest ABI transitions. */
#include "x18_abi.h"

#if defined(__aarch64__) || defined(__arm64__)

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if __has_include(<os/arch/arm64.h>)
#include <os/arch/arm64.h>
/* Weak so binaries still run on hosts without the API. */
extern void os_set_custom_x18_abi_enabled(bool) __attribute__((weak_import));
extern bool os_custom_x18_abi_enabled(void) __attribute__((weak_import));
#define EOM_X18_ABI_API 1
#endif

#ifndef EOM_X18_ENABLE_CUSTOM
#define EOM_X18_ENABLE_CUSTOM 0
#endif
#ifndef EOM_X18_ENABLE_LEGACY
#define EOM_X18_ENABLE_LEGACY 0
#endif
#ifndef EOM_X18_ENABLE_REWRITE
#define EOM_X18_ENABLE_REWRITE 0
#endif

static _Thread_local unsigned x18_depth;
static int x18_strategy = -1;
static const char *x18_requested = "auto";

static int custom_api(void) {
#ifdef EOM_X18_ABI_API
  return os_set_custom_x18_abi_enabled != NULL && os_custom_x18_abi_enabled != NULL;
#else
  return 0;
#endif
}

static int custom_available(void) { return EOM_X18_ENABLE_CUSTOM && custom_api(); }
static int legacy_available(void) { return EOM_X18_ENABLE_LEGACY; }
static int rewrite_available(void) { return EOM_X18_ENABLE_REWRITE; }

static int x18_enabled(void) {
  return custom_api() && os_custom_x18_abi_enabled();
}

static void x18_set(int enable) {
#ifdef EOM_X18_ABI_API
  if (custom_api())
    os_set_custom_x18_abi_enabled(enable != 0);
#else
  (void)enable;
#endif
}

static int parse_mode(const char *s) {
  if (!s || !*s || !strcmp(s, "auto"))
    return EOM_X18_STRATEGY_AUTO;
  if (!strcmp(s, "custom"))
    return EOM_X18_STRATEGY_CUSTOM;
  if (!strcmp(s, "legacy"))
    return EOM_X18_STRATEGY_LEGACY;
  if (!strcmp(s, "rewrite"))
    return EOM_X18_STRATEGY_REWRITE;
  if (!strcmp(s, "off") || !strcmp(s, "none") || !strcmp(s, "0"))
    return EOM_X18_STRATEGY_OFF;
  return -1;
}

int eom_x18_strategy(void) {
  if (x18_strategy < 0)
    (void)eom_x18_configure(NULL);
  return x18_strategy;
}

const char *eom_x18_strategy_name(int strategy) {
  switch (strategy) {
  case EOM_X18_STRATEGY_CUSTOM:
    return "custom";
  case EOM_X18_STRATEGY_LEGACY:
    return "legacy";
  case EOM_X18_STRATEGY_REWRITE:
    return "rewrite";
  case EOM_X18_STRATEGY_OFF:
    return "off";
  default:
    return "auto";
  }
}

int eom_x18_native_abi(void) {
  int s = eom_x18_strategy();
  return s == EOM_X18_STRATEGY_CUSTOM || s == EOM_X18_STRATEGY_LEGACY;
}

int eom_x18_rewrite_active(void) {
  return eom_x18_strategy() == EOM_X18_STRATEGY_REWRITE;
}

int eom_x18_configure(const char *choice) {
  /* The default may be resolved early (environment); an explicit choice from
   * the CLI still overrides it before the guest starts. */
  if (x18_strategy >= 0 && !choice)
    return 0;
  if (!choice)
    choice = getenv("EOM_X18_MODE");
  if (!choice && getenv("EOM_X18_ABI") && !strcmp(getenv("EOM_X18_ABI"), "1"))
    choice = "custom";
  if (!choice && getenv("EOM_X18_CUSTOM"))
    choice = "custom";
  if (!choice && getenv("EOM_X18_REWRITE") && !strcmp(getenv("EOM_X18_REWRITE"), "1"))
    choice = "rewrite";
  if (!choice)
    choice = "auto";
  int requested = parse_mode(choice);
  if (requested < 0)
    return -1;
  int effective = requested;
  if (requested == EOM_X18_STRATEGY_AUTO) {
    if (custom_available())
      effective = EOM_X18_STRATEGY_CUSTOM;
    else if (legacy_available())
      effective = EOM_X18_STRATEGY_LEGACY;
    else if (rewrite_available())
      effective = EOM_X18_STRATEGY_REWRITE;
    else
      effective = EOM_X18_STRATEGY_OFF;
  } else if ((requested == EOM_X18_STRATEGY_CUSTOM && !custom_available()) ||
             (requested == EOM_X18_STRATEGY_LEGACY && !legacy_available()) ||
             (requested == EOM_X18_STRATEGY_REWRITE && !rewrite_available())) {
    return -1;
  }
  x18_strategy = effective;
  x18_requested = choice;
  /* Apple's custom x18 ABI preserves the guest x18 across host
   * transitions, so the per-thread shadow trampolines are redundant there
   * (and their slot walk is a known source of stale x18 values). Keep an
   * explicit EOM_X18_SHADOW choice; otherwise default the shadow off.
   * Other strategies still rely on the shadow. */
  if (!getenv("EOM_X18_SHADOW") &&
      (effective == EOM_X18_STRATEGY_CUSTOM || effective == EOM_X18_STRATEGY_LEGACY))
    setenv("EOM_X18_SHADOW", "0", 0);
  if (getenv("ELFONMAC_VERBOSE") || strcmp(choice, "auto"))
    fprintf(stderr, "[X18] requested=%s effective=%s\n", choice,
            eom_x18_strategy_name(effective));
  return 0;
}

/* Diagnostic switches (cached on first use, never in a signal context). */
static int x18_env_off(const char *name) {
  const char *v = getenv(name);
  return v && *v == '1';
}

void eom_x18_guest_enter(void) {
  if (eom_x18_strategy() != EOM_X18_STRATEGY_CUSTOM || x18_env_off("EOM_NO_X18_ENTER"))
    return;
  x18_depth++;
  if (x18_depth == 1 && !x18_enabled())
    x18_set(1);
}

void eom_x18_guest_leave(void) {
  if (eom_x18_strategy() != EOM_X18_STRATEGY_CUSTOM || x18_env_off("EOM_NO_X18_LEAVE"))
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

int eom_x18_configure(const char *choice) {
  (void)choice;
  return 0;
}
int eom_x18_strategy(void) { return EOM_X18_STRATEGY_OFF; }
const char *eom_x18_strategy_name(int strategy) {
  (void)strategy;
  return "off";
}
int eom_x18_native_abi(void) { return 0; }
int eom_x18_rewrite_active(void) { return 0; }
void eom_x18_guest_enter(void) {}
void eom_x18_guest_leave(void) {}
unsigned eom_x18_suspend(void) { return 0; }

#endif
