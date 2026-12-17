#ifndef EOM_HVF_IMAGE_H
#define EOM_HVF_IMAGE_H
#include "memory.h"
struct hvf_image {
    uint64_t entry, phdr, phnum, bias, end;
};
/* Static ET_EXEC and self-relocating ET_DYN without PT_INTERP. */
int hvf_image_load(struct hvf_memory *memory, const char *path,
                   struct hvf_image *image);
#endif
