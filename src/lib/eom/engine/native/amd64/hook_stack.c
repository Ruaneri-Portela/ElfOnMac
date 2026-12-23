#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_x86_hook_stack.h"
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <unistd.h>

/* The leaf must not call C or touch SIMD state before the emitter has saved
 * it. Use the host thread pointer (GS:0 on Darwin, FS:0 on Linux) as a key.
 * 0 is empty and 1 is a tombstone; probe chains survive worker exit. */
#define EOM_STACK_SLOTS 4096u
struct hook_slot {
  _Atomic uintptr_t key;
  _Atomic uintptr_t top;
};
_Static_assert(sizeof(struct hook_slot) == 16 && offsetof(struct hook_slot, top) == 8,
               "assembly hook slot layout");
_Static_assert(ATOMIC_POINTER_LOCK_FREE == 2, "native hook slots require lock-free atomics");
struct hook_slot eom_x86_hook_slots[EOM_STACK_SLOTS];
static _Thread_local unsigned slot_plus_one;

static uintptr_t host_key(void) {
  uintptr_t key;
#ifdef __APPLE__
  __asm__ volatile("movq %%gs:0,%0" : "=r"(key));
#else
  __asm__ volatile("movq %%fs:0,%0" : "=r"(key));
#endif
  return key;
}

int eom_x86_hook_stack_supported(void) {
  uintptr_t key = host_key();
  return key > 1 && key == (uintptr_t)pthread_self();
}

static unsigned slot_hash(uintptr_t key) {
  return (unsigned)((key >> 4) ^ (key >> 16)) & (EOM_STACK_SLOTS - 1);
}

void eom_x86_hook_stack_set(uintptr_t top) {
  if (!top || (top & 15))
    _exit(127);
  uintptr_t key = host_key();
  /* A host with different segment semantics cannot use this registry. */
  if (key <= 1 || key != (uintptr_t)pthread_self())
    _exit(127);
  if (slot_plus_one) {
    struct hook_slot *s = &eom_x86_hook_slots[slot_plus_one - 1];
    if (atomic_load_explicit(&s->key, memory_order_acquire) != key)
      _exit(127);
    atomic_store_explicit(&s->top, top, memory_order_release);
    return;
  }
  unsigned i = slot_hash(key);
  for (unsigned n = 0; n < EOM_STACK_SLOTS; ++n, i = (i + 1) & (EOM_STACK_SLOTS - 1)) {
    struct hook_slot *s = &eom_x86_hook_slots[i];
    uintptr_t old = atomic_load_explicit(&s->key, memory_order_acquire);
    if (old == key)
      _exit(127); /* duplicate live identity */
    if (old <= 1 &&
        atomic_compare_exchange_strong_explicit(&s->key, &old, key,
                                                memory_order_acq_rel, memory_order_acquire)) {
      atomic_store_explicit(&s->top, top, memory_order_release);
      slot_plus_one = i + 1;
      return;
    }
  }
  _exit(127);
}

uintptr_t eom_x86_hook_stack_current(void) {
  return slot_plus_one ?
    atomic_load_explicit(&eom_x86_hook_slots[slot_plus_one - 1].top, memory_order_acquire) : 0;
}

void eom_x86_hook_stack_unregister(void) {
  if (!slot_plus_one)
    return;
  /* No new signal handler may enter guest code after publishing the
   * tombstone. The caller is about to exit this host worker. */
  sigset_t all;
  sigfillset(&all);
  if (pthread_sigmask(SIG_BLOCK, &all, NULL) != 0)
    _exit(127);
  struct hook_slot *s = &eom_x86_hook_slots[slot_plus_one - 1];
  atomic_store_explicit(&s->top, 0, memory_order_release);
  atomic_store_explicit(&s->key, 1, memory_order_release);
  slot_plus_one = 0;
}

void eom_x86_hook_stack_after_fork(void) {
  uintptr_t top = eom_x86_hook_stack_current();
  for (unsigned i = 0; i < EOM_STACK_SLOTS; ++i) {
    atomic_store_explicit(&eom_x86_hook_slots[i].top, 0, memory_order_relaxed);
    atomic_store_explicit(&eom_x86_hook_slots[i].key, 0, memory_order_relaxed);
  }
  slot_plus_one = 0;
  if (top)
    eom_x86_hook_stack_set(top);
}

#ifdef __APPLE__
#define EOM_LEAF "_eom_x86_hook_stack_leaf"
#define EOM_SLOTS "_eom_x86_hook_slots"
#define EOM_TP "%gs:0"
#else
#define EOM_LEAF "eom_x86_hook_stack_leaf"
#define EOM_SLOTS "eom_x86_hook_slots"
#define EOM_TP "%fs:0"
#endif

/* Clobber only caller-saved GPRs. A generated trampoline has already saved
 * every guest GPR/flag. There is no TLV call, stack local, SIMD or FP use. */
__asm__(".text\n.globl " EOM_LEAF "\n"
        EOM_LEAF ":\n"
        "movq " EOM_TP ", %rax\n"
        "movq %rax,%rcx\nshrq $4,%rcx\n"
        "movq %rax,%r8\nshrq $16,%r8\nxorq %r8,%rcx\n"
        "andl $4095,%ecx\n"
        "leaq " EOM_SLOTS "(%rip),%rdx\n"
        "movl $4096,%r8d\n"
        "1: movq %rcx,%r9\nshlq $4,%r9\n"
        "movq (%rdx,%r9),%r10\n"
        "cmpq %rax,%r10\nje 2f\ntestq %r10,%r10\njz 3f\n"
        "incl %ecx\nandl $4095,%ecx\ndecl %r8d\njnz 1b\n"
        "jmp 3f\n"
        "2: movq 8(%rdx,%r9),%rax\ntestq %rax,%rax\njz 3f\nret\n"
        "3: ud2\n");
