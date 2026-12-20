#ifndef EOM_X18_ABI_H
#define EOM_X18_ABI_H

/* ARM64 x18 compatibility strategies, in priority order:
 *   custom  - Apple's per-thread custom x18 ABI (macOS 26.4+, needs the
 *             com.apple.security.custom-x18-abi-toggle entitlement)
 *   legacy  - historical SDK/linker ABI variant (separate launcher)
 *   rewrite - instruction rewriting of every x18 access
 *   off     - no x18 handling
 * The strategies are selected once per process (--x18=MODE or
 * EOM_X18_MODE) and each one can be compiled out (EOM_X18_SUPPORT=OFF or an
 * SDK without the custom ABI header). */
enum eom_x18_strategy {
  EOM_X18_STRATEGY_AUTO = 0,
  EOM_X18_STRATEGY_CUSTOM,
  EOM_X18_STRATEGY_LEGACY,
  EOM_X18_STRATEGY_REWRITE,
  EOM_X18_STRATEGY_OFF,
};

#if defined(__aarch64__) || defined(__arm64__)

/* Resolve the strategy. choice may be NULL to use the environment/default.
 * Returns 0 on success, -1 for an unknown mode or an unavailable forced
 * strategy. */
int eom_x18_configure(const char *choice);
/* Effective strategy (resolves the default on first use). */
int eom_x18_strategy(void);
const char *eom_x18_strategy_name(int strategy);

/* Layer predicates: the strategies are mutually exclusive implementations.
 *
 * native_abi(): macOS owns x18 for this process (custom or legacy Apple ABI).
 *               ElfOnMac must not also rewrite/shadow x18 instructions.
 * rewrite_active(): the ElfOnMac instruction-rewrite implementation is the
 *               effective strategy (static image rewrite plus JIT shadows).
 */
int eom_x18_native_abi(void);
int eom_x18_rewrite_active(void);

/* Guest/host transitions for the custom x18 ABI.
 *
 * enter(): about to execute guest code; enables the custom ABI on this
 *          thread when it is the effective strategy.
 * leave(): about to execute host code; disables it. leave() may destroy the
 *          live x18 by contract, so callers must save the guest value first.
 *
 * Both are nestable and no-ops when the strategy is not custom.
 * Only guest-executing threads may call them; host threads (for example the
 * Mach exception server) stay in the standard Darwin ABI. */
void eom_x18_guest_enter(void);
void eom_x18_guest_leave(void);

/* Signal-handler entry: force the host ABI and return the suspended nesting
 * so the interrupted guest state can be tracked. Never re-enable from a
 * signal handler that is about to call macOS code (sigreturn included). */
unsigned eom_x18_suspend(void);

#else /* x18 is an ARM64 register: other architectures are inert. */

static inline int eom_x18_configure(const char *choice) { (void)choice; return 0; }
static inline int eom_x18_strategy(void) { return EOM_X18_STRATEGY_OFF; }
static inline const char *eom_x18_strategy_name(int strategy) {
  (void)strategy;
  return "off";
}
static inline int eom_x18_native_abi(void) { return 0; }
static inline int eom_x18_rewrite_active(void) { return 0; }
static inline void eom_x18_guest_enter(void) {}
static inline void eom_x18_guest_leave(void) {}
static inline unsigned eom_x18_suspend(void) { return 0; }

#endif

#endif
