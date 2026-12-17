#define _POSIX_C_SOURCE 200809L
#include "src/lib/engine/hvf/arm64/image.h"
#include "elf.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void fixture(int fd, unsigned type, unsigned extra)
{
    unsigned char data[4096] = {0};
    Elf64_Ehdr eh = {0};
    Elf64_Phdr ph[2] = {{0}};
    memcpy(eh.e_ident, "\177ELF", 4);
    eh.e_ident[EI_CLASS] = ELFCLASS64;
    eh.e_ident[EI_DATA] = ELFDATA2LSB;
    eh.e_ident[EI_VERSION] = EV_CURRENT;
    eh.e_type = type;
    eh.e_machine = EM_AARCH64;
    eh.e_version = EV_CURRENT;
    uint64_t base = type == ET_DYN ? 0 : 0x400000;
    eh.e_entry = base + 0x200;
    eh.e_ehsize = sizeof(eh);
    eh.e_phoff = sizeof(eh);
    eh.e_phentsize = sizeof(ph[0]);
    eh.e_phnum = extra ? 2 : 1;
    ph[0].p_type = PT_LOAD;
    ph[0].p_flags = PF_R | PF_X;
    ph[0].p_vaddr = base;
    ph[0].p_filesz = sizeof(data);
    ph[0].p_memsz = 8192;
    ph[0].p_align = 4096;
    ph[1].p_type = extra;
    if (extra == PT_INTERP) {
        ph[1].p_offset = 0x300;
        ph[1].p_filesz = sizeof("/lib/ld.so");
        memcpy(data + 0x300, "/lib/ld.so", sizeof("/lib/ld.so"));
    }
    memcpy(data, &eh, sizeof(eh));
    memcpy(data + sizeof(eh), ph, sizeof(ph));
    data[0x200] = 0x42;
    assert(pwrite(fd, data, sizeof(data), 0) == sizeof(data));
}
int main(void)
{
    char path[] = "/tmp/eom-hvf-image-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    struct hvf_memory *m = calloc(1, sizeof(*m));
    assert(m);
    m->ram = calloc(1, HVF_RAM);
    assert(m->ram);
    struct hvf_image im;
    fixture(fd, ET_EXEC, 0);
    assert(!hvf_image_load(m, path, &im));
    assert(im.entry == 0x400200 && im.phdr == 0x400040 && im.bias == 0);
    assert(m->ram[im.entry] == 0x42 && !m->ram[0x401000]);
    memset(m->flags, 0, sizeof(m->flags));
    fixture(fd, ET_DYN, PT_DYNAMIC);
    assert(!hvf_image_load(m, path, &im));
    assert(im.bias == 0x400000 && im.entry == 0x400200 && im.phnum == 2);
    memset(m->flags, 0, sizeof(m->flags));
    fixture(fd, ET_DYN, PT_INTERP);
    assert(!hvf_image_load(m, path, &im));
    assert(!strcmp(im.interpreter, "/lib/ld.so"));
    struct hvf_image interp;
    assert(hvf_interpreter_load(m, fd, im.end, &interp) == -1);
    fixture(fd, ET_DYN, PT_DYNAMIC);
    assert(!hvf_interpreter_load(m, fd, im.end, &interp));
    assert(interp.bias >= im.end && interp.entry == interp.bias + 0x200);
    assert(!interp.interpreter[0]);
    assert(hvf_interpreter_load(m, fd, im.end, &interp) == -1);
    fixture(fd, ET_EXEC, 0);
    assert(hvf_interpreter_load(m, fd, 0x800000, &interp) == -1);
    close(fd);
    unlink(path);
    free(m->ram);
    free(m);
    return 0;
}
