#ifndef ELFONMAC_DYNLOAD_H
#define ELFONMAC_DYNLOAD_H

#include <stdint.h>

/* Carrega um ELF compartilhado (ET_DYN) e aplica relacoes RELATIVE. */
int elf_dyn_load(const char *path);
/* Resolve um simbolo nos objetos carregados. */
uint64_t elf_dyn_resolve(const char *name);

#endif
