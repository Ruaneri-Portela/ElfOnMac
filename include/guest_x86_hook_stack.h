#ifndef EOM_GUEST_X86_HOOK_STACK_H
#define EOM_GUEST_X86_HOOK_STACK_H
#include <stdint.h>
/* Publish the current host hook stack. The leaf lookup uses only GPRs and
 * the native thread identity, and never enters the Darwin TLV resolver. */
int eom_x86_hook_stack_supported(void);
void eom_x86_hook_stack_set(uintptr_t top);
uintptr_t eom_x86_hook_stack_current(void);
uintptr_t eom_x86_hook_stack_leaf(void);
void eom_x86_hook_stack_unregister(void);
void eom_x86_hook_stack_after_fork(void);
#endif
