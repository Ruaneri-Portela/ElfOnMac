#ifndef EOM_LOADER_IFUNC_RESOLVER_H
#define EOM_LOADER_IFUNC_RESOLVER_H

/* Installs elf_ifunc_resolve: runs an IFUNC resolver in the guest's x18
 * context, temporarily making its mapping executable (the minimal linker
 * applies relocations while segments are still RW). */

void eom_ifunc_resolver_install(void);

#endif
