/* ARM64 x18 strategy selection and Darwin/guest ABI transitions. */
#include "x18_abi.h"

#if defined(__aarch64__) || defined(__arm64__)

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>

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
static int x18_skip_enter;
static int x18_skip_leave;
static uintptr_t host_x18_reference;
static uintptr_t host_tp_reference;

void eom_x18_capture_host(void) {
  host_x18_reference = eom_read_x18();
  host_tp_reference = eom_read_tpidr();
}
uintptr_t eom_x18_host_reference(void) { return host_x18_reference; }
uintptr_t eom_x18_current(void) { return eom_read_x18(); }
uintptr_t eom_tp_host_reference(void) { return host_tp_reference; }
uintptr_t eom_tp_current(void) { return eom_read_tpidr(); }

static int custom_api(void) {
#ifdef EOM_X18_ABI_API
  return os_set_custom_x18_abi_enabled != NULL && os_custom_x18_abi_enabled != NULL;
#else
  return 0;
#endif
}

static int rewrite_available(void) { return EOM_X18_ENABLE_REWRITE; }

static int x18_enabled(void) {
#ifdef EOM_X18_ABI_API
  return custom_api() && os_custom_x18_abi_enabled();
#else
  return 0;
#endif
}

static void x18_set(int enable) {
#ifdef EOM_X18_ABI_API
  /* Toggling to the state the thread already has traps (brk #1) inside the
   * API, so only call it on an actual transition. */
  if (!custom_api())
    return;
  if (getenv("EOM_X18_TRACE"))
    fprintf(stderr, "[X18DBG] pid=%d want=%d now=%d tp=%#lx depth=%u\n", (int)getpid(), enable,
            (int)os_custom_x18_abi_enabled(), (unsigned long)eom_read_tpidr(), x18_depth);
  /* EOM_X18_DIRECT_TP: the mode is the high bit of TPIDR_EL0; flip it without
   * entering the kernel, which removes the racy brk of the public API. */
  if (getenv("EOM_X18_DIRECT_TP")) {
    uintptr_t tp = eom_read_tpidr();
    uintptr_t mode = (uintptr_t)1 << 48;
    uintptr_t want = enable ? tp | mode : tp & ~mode;
    if (want != tp)
      __asm__ volatile("msr tpidr_el0, %0" ::"r"(want) : "memory");
    return;
  }
  if (os_custom_x18_abi_enabled() != (enable != 0))
    os_set_custom_x18_abi_enabled(enable != 0);
#else
  (void)enable;
#endif
}

/* Test actual kernel preservation, not merely the SDK or API symbols.
 * Run in an isolated startup child: an unavailable entitlement can abort
 * inside the public toggle API. A blocking Mach thread_switch forces a
 * scheduling boundary; a getpid trap checks ordinary BSD syscall return.
 * No host function is called with a live test value in the platform register. */
static int probe_register(void) {
  const uint64_t sentinel = UINT64_C(0x5a18c0de12345678);
  unsigned ok_syscall, ok_switch;
  __asm__ volatile(
      "mov x9, x18\n"
      "mov x18, %x[value]\n"
      "mov x16, #20\n"       /* Darwin SYS_getpid */
      "svc #0x80\n"
      "cmp x18, %x[value]\n"
      "cset %w[sys], eq\n"
      "mov x0, #0\n"
      "mov x1, #2\n"        /* SWITCH_OPTION_WAIT */
      "mov x2, #10\n"       /* milliseconds */
      "mov x16, #-61\n"     /* Mach thread_switch */
      "svc #0x80\n"
      "cbnz x0, 1f\n"
      "cmp x18, %x[value]\n"
      "cset %w[sw], eq\n"
      "b 2f\n"
      "1: mov %w[sw], #0\n"
      "2: mov x18, x9\n"
      : [sys] "=&r"(ok_syscall), [sw] "=&r"(ok_switch)
      : [value] "r"(sentinel)
      : "x0", "x1", "x2", "x9", "x16", "cc", "memory");
  if (getenv("EOM_X18_PROBE_DEBUG"))
    fprintf(stderr, "[X18-PROBE] register syscall=%u switch=%u enabled=%d\n", ok_syscall,
            ok_switch, x18_enabled());
  return (ok_syscall ? 1 : 0) | (ok_switch ? 2 : 0);
}

static int probe_abi(int custom) {
  pid_t pid = fork();
  if (pid < 0)
    return 0;
  if (pid == 0) {
    signal(SIGALRM, SIG_DFL);
    sigset_t unblocked;
    sigemptyset(&unblocked);
    sigaddset(&unblocked, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &unblocked, NULL);
    alarm(3);
    if (custom) {
      if (!x18_enabled())
        x18_set(1);
      if (!x18_enabled())
        _exit(1);
    }
    int ok = 3;
    for (unsigned i = 0; i < 3 && ok; ++i)
      ok &= probe_register();
    if (custom && x18_enabled())
      x18_set(0);
    _exit(ok ? 0 : 1);
  }
  int status;
  pid_t waited;
  do {
    waited = waitpid(pid, &status, 0);
  } while (waited < 0 && errno == EINTR);
  int ok = waited == pid && WIFEXITED(status) ? WEXITSTATUS(status) : 0;
  if (getenv("EOM_X18_PROBE_DEBUG"))
    fprintf(stderr, "[X18-PROBE] custom=%d wait=%d status=%#x ok=%d\n", custom,
            (int)waited, status, ok);
  return ok;
}

static int custom_available(void) {
  static int result = -1;
  if (result < 0) {
    /* The raw thread_switch probe is not representative of ordinary
     * preemption; a preserved BSD syscall return is the practical gate.
     * EOM_X18_STRICT_PROBE=1 restores the strict scheduling check.
     * Rejecting custom by default was measured to be harmful: on macOS 27
     * auto then falls back to rewrite and VLC 3.0 crashes during shutdown
     * (tests/vlc_shutdown_guest.py), while custom passes. */
    int mask = EOM_X18_ENABLE_CUSTOM && custom_api() ? probe_abi(1) : 0;
    int strict = getenv("EOM_X18_STRICT_PROBE") != NULL;
    result = (mask & 1) && (!strict || (mask & 2));
    if (result && !(mask & 2) && getenv("ELFONMAC_VERBOSE"))
      fprintf(stderr,
              "[X18] warning: x18 not preserved across a context switch; "
              "the custom ABI is accepted on the syscall probe only\n");
  }
  return result;
}

static int legacy_available(void) {
  static int result = -1;
  if (result < 0)
    result = EOM_X18_ENABLE_LEGACY && (probe_abi(0) & 3) == 3;
  return result;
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
  const char *skip_enter = getenv("EOM_NO_X18_ENTER");
  const char *skip_leave = getenv("EOM_NO_X18_LEAVE");
  x18_skip_enter = skip_enter && *skip_enter == '1';
  x18_skip_leave = skip_leave && *skip_leave == '1';
  if (getenv("ELFONMAC_VERBOSE") || strcmp(choice, "auto"))
    fprintf(stderr, "[X18] requested=%s effective=%s\n", choice,
            eom_x18_strategy_name(effective));
  return 0;
}

void eom_x18_guest_enter(void) {
  if (x18_strategy != EOM_X18_STRATEGY_CUSTOM || x18_skip_enter)
    return;
  x18_depth++;
  if (x18_depth == 1 && !x18_enabled())
    x18_set(1);
}

void eom_x18_guest_leave(void) {
  if (x18_strategy != EOM_X18_STRATEGY_CUSTOM || x18_skip_leave)
    return;
  if (!x18_depth)
    return;
  if (--x18_depth == 0 && x18_enabled())
    x18_set(0);
}

struct eom_x18_signal_state eom_x18_signal_enter(void) {
  if (x18_strategy != EOM_X18_STRATEGY_CUSTOM)
    return (struct eom_x18_signal_state){0};
  struct eom_x18_signal_state state = {x18_depth, x18_enabled()};
  x18_depth = 0;
  if (state.enabled)
    x18_set(0);
  return state;
}

void eom_x18_signal_leave(struct eom_x18_signal_state state) {
  if (x18_strategy != EOM_X18_STRATEGY_CUSTOM)
    return;
  x18_depth = state.depth;
  x18_set(state.enabled);
}

void eom_x18_fork_child(void) {
  if (x18_strategy != EOM_X18_STRATEGY_CUSTOM)
    return;
  /* The child inherits the forking thread's nesting counter but continues on
   * the host TP installed by hook_clone, so the counter no longer describes
   * the kernel ABI state. Start from the disabled state the host TP implies. */
  x18_depth = 0;
  if (os_custom_x18_abi_enabled())
    os_set_custom_x18_abi_enabled(false);
}

/* os_set_custom_x18_abi_enabled() aborts with brk when the thread is already
 * in the requested state. A signal delivered between x18_set's check and the
 * call can flip the state, so treat that trap as success: the state the
 * caller wanted already holds and execution resumes after the call. */
int eom_x18_brk_recover(uint64_t pc, uint64_t lr) {
#ifdef EOM_X18_ABI_API
  uint32_t ins = 0;
  if (!pc || !custom_api())
    return 0;
  memcpy(&ins, (const void *)(uintptr_t)pc, sizeof(ins));
  if (ins != 0xd4200020u) /* brk #1 */
    return 0;
  uintptr_t base = (uintptr_t)&x18_set;
  uintptr_t off = (uintptr_t)lr - base;
  /* Bound is a window, not the exact function size: x18_set has grown past
   * the old 0x140 constant and the optimizer is free to inline helpers.
   * Only x18_set calls the toggle API, but also require the faulting brk to
   * be inside the API itself, so an unrelated trap that happens to return
   * near x18_set is not mistaken for a recoverable toggle race. */
  uintptr_t api = (uintptr_t)&os_set_custom_x18_abi_enabled;
  if (lr < base || off >= 0x1000 || pc < api || pc - api >= 0x1000)
    return 0;
  return 1;
#else
  (void)pc;
  (void)lr;
  return 0;
#endif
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
void eom_x18_capture_host(void) {}
uintptr_t eom_x18_host_reference(void) { return 0; }
uintptr_t eom_x18_current(void) { return 0; }
uintptr_t eom_tp_host_reference(void) { return 0; }
uintptr_t eom_tp_current(void) { return 0; }
void eom_x18_guest_enter(void) {}
void eom_x18_guest_leave(void) {}
struct eom_x18_signal_state eom_x18_signal_enter(void) { return (struct eom_x18_signal_state){0}; }
void eom_x18_signal_leave(struct eom_x18_signal_state state) { (void)state; }
void eom_x18_fork_child(void) {}
int eom_x18_brk_recover(uint64_t pc, uint64_t lr) { (void)pc; (void)lr; return 0; }

#endif
