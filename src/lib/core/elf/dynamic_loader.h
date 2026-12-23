#ifndef ELFONMAC_DYNLOAD_H
#define ELFONMAC_DYNLOAD_H

#include <stddef.h>
#include <stdint.h>

/* Carrega um ELF compartilhado (ET_DYN) e aplica relacoes RELATIVE. */
int elf_dyn_load(const char *path);
/* Preferred address for subsequently mapped guest modules. */
void elf_dyn_set_map_hint(uintptr_t hint);
int elf_dyn_needed_count(const char *path);
const char *elf_dyn_needed_name(const char *path, int index);
/* Resolve um simbolo nos objetos carregados. */
uint64_t elf_dyn_resolve(const char *name);
/* dlsym-visible variants: STT_GNU_IFUNC symbols resolve to their selected
 * implementation through elf_ifunc_resolve. */
uint64_t elf_dyn_resolve_ifunc(const char *name);
uint64_t elf_dyn_resolve_ifunc_in(int idx, const char *name);
/* Base/size of a loaded object (for diagnostics and dlopen bookkeeping). */
uintptr_t elf_dyn_object_base(int index);
size_t elf_dyn_object_size(int index);
/* Optional resolver installed by the libc stub so guest runtime libraries
 * loaded through the VFS can bind the stub's symbols. */
extern uint64_t (*elf_dyn_extra_resolve)(const char *name);
/* Optional IFUNC resolver: receives the resolver address (load bias plus the
 * relocation addend) and stores the implementation address. */
extern int (*elf_ifunc_resolve)(uint64_t resolver, uint64_t *value);

#endif
