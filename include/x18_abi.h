#ifndef EOM_X18_ABI_H
#define EOM_X18_ABI_H

/* Guest/host transitions for the Apple custom x18 ABI (macOS 26.4+).
 *
 * enter(): about to execute guest code; enables the custom ABI on this
 *          thread when the OS supports it.
 * leave(): about to execute host code; disables it. leave() may destroy the
 *          live x18 by contract, so callers must save the guest value first.
 *
 * Both are nestable and no-ops when the OS does not provide the API.
 * Only guest-executing threads may call them; host threads (for example the
 * Mach exception server) stay in the standard Darwin ABI. */
void eom_x18_guest_enter(void);
void eom_x18_guest_leave(void);

/* Signal-handler entry: force the host ABI and return the suspended nesting
 * so the interrupted guest state can be tracked. Never re-enable from a
 * signal handler that is about to call macOS code (sigreturn included). */
unsigned eom_x18_suspend(void);

#endif
