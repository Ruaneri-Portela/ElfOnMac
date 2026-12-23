#ifndef EOM_HVF_IMAGE_H
#define EOM_HVF_IMAGE_H
#include "eom/engine/hvf/arm64/memory.h"
struct hvf_image {
    uint64_t entry, phdr, phnum, bias, end;
    char interpreter[4096];
};
/* Main ET_EXEC/ET_DYN may request an interpreter; the runtime resolves it. */
int hvf_image_load(struct hvf_memory *memory, const char *path,
                   struct hvf_image *image);
/* Same main-image validation using an already opened descriptor. */
int hvf_image_load_fd(struct hvf_memory *memory, int fd, struct hvf_image *image);
/* Interpreter must be ET_DYN, without a nested PT_INTERP. Caller owns fd. */
int hvf_interpreter_load(struct hvf_memory *memory, int fd, uint64_t minimum,
                         struct hvf_image *image);
#endif
