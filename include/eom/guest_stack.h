#ifndef EOM_GUEST_STACK_H
#define EOM_GUEST_STACK_H
#include <stddef.h>
#include <stdint.h>
/* Build an ELF64 entry stack. aux contains key/value pairs, including any
 * externally owned pointer values, but not AT_NULL, AT_RANDOM or AT_EXECFN. */
int eom_stack_build(void *mem,size_t size,int argc,const char *const *argv,
                    const char *const *envp,size_t envc,const uint64_t *aux,
                    size_t pairs,const unsigned char random[16],const char *execfn,
                    uintptr_t *sp);
/* Build at a distinct guest VA. Only owned strings and random data are
 * translated; caller-supplied aux values are already guest addresses. */
int eom_stack_build_at(void *mem,size_t size,uint64_t guest_base,int argc,
                       const char *const *argv,const char *const *envp,
                       size_t envc,const uint64_t *aux,size_t pairs,
                       const unsigned char random[16],const char *execfn,
                       uint64_t *guest_sp);
#endif
