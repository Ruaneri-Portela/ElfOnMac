#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "eom/engine/hvf/arm64/image.h"
#include "eom/elf.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LIMIT (HVF_STACK_BASE - HVF_PAGE)
#define PIE_BASE 0x400000ULL

static int range(uint64_t a, uint64_t n, uint64_t limit)
{
    return a <= limit && n <= limit - a;
}
static int read_exact(int fd, void *out, size_t n, uint64_t offset)
{
    unsigned char *p = out;
    while (n) {
        ssize_t r = pread(fd, p, n, (off_t)offset);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
        offset += (uint64_t)r;
    }
    return 0;
}
static int load_fd(struct hvf_memory *m, int fd, uint64_t minimum,
                   int interpreter, struct hvf_image *out)
{
    if (!m || !m->ram || !out || fd < 0) return -1;
    struct stat st;
    Elf64_Ehdr eh;
    Elf64_Phdr *ph = NULL;
    unsigned char *pages = NULL;
    int rc = -1;
    struct hvf_image image = {0};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
        st.st_size < (off_t)sizeof(eh) || read_exact(fd, &eh, sizeof(eh), 0))
        goto done;
    uint64_t size = (uint64_t)st.st_size;
    if (memcmp(eh.e_ident, "\177ELF", 4) || eh.e_ident[EI_CLASS] != ELFCLASS64 ||
        eh.e_ident[EI_DATA] != ELFDATA2LSB || eh.e_ident[EI_VERSION] != EV_CURRENT ||
        eh.e_version != EV_CURRENT || eh.e_machine != EM_AARCH64 ||
        (eh.e_type != ET_EXEC && eh.e_type != ET_DYN) ||
        (interpreter && eh.e_type != ET_DYN) ||
        eh.e_ehsize != sizeof(eh) || eh.e_phentsize != sizeof(*ph) ||
        !eh.e_phnum || eh.e_phnum > 1024 ||
        !range(eh.e_phoff, (uint64_t)eh.e_phnum * sizeof(*ph), size))
        goto done;
    uint64_t phsize = (uint64_t)eh.e_phnum * sizeof(*ph);
    ph = malloc((size_t)phsize);
    pages = calloc(1, sizeof(m->flags));
    if (!ph || !pages || read_exact(fd, ph, (size_t)phsize, eh.e_phoff)) goto done;
    uint64_t alignment = HVF_PAGE;
    for (unsigned i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type == PT_INTERP) {
            uint64_t n = ph[i].p_filesz;
            if (interpreter || image.interpreter[0] || n < 2 ||
                n > sizeof(image.interpreter) ||
                !range(ph[i].p_offset, n, size) ||
                read_exact(fd, image.interpreter, (size_t)n, ph[i].p_offset) ||
                image.interpreter[0] != '/' || image.interpreter[n-1] ||
                memchr(image.interpreter, 0, (size_t)n-1)) goto done;
        }
        if (ph[i].p_type != PT_LOAD) continue;
        uint64_t a = ph[i].p_align;
        if (a > 1 && ((a & (a - 1)) ||
            (ph[i].p_vaddr & (a - 1)) != (ph[i].p_offset & (a - 1))))
            goto done;
        if (a > alignment) alignment = a;
    }
    if (eh.e_type == ET_DYN) {
        if (alignment > LIMIT) goto done;
        if (minimum > LIMIT) goto done;
        uint64_t base = minimum > PIE_BASE ? minimum : PIE_BASE;
        image.bias = (base + alignment - 1) & ~(alignment - 1);
    }
    if (!range(image.bias, eh.e_entry, LIMIT)) goto done;
    image.entry = image.bias + eh.e_entry;
    if (image.entry & 3) goto done;
    int executable = 0;
    for (unsigned i = 0; i < eh.e_phnum; i++) {
        const Elf64_Phdr *p = &ph[i];
        if (p->p_type != PT_LOAD) continue;
        if (p->p_filesz > p->p_memsz || !range(p->p_offset, p->p_filesz, size))
            goto done;
        if (!p->p_memsz) continue;
        if (!range(image.bias, p->p_vaddr, LIMIT)) goto done;
        uint64_t addr = image.bias + p->p_vaddr;
        if (addr < HVF_USER_BASE || !range(addr, p->p_memsz, LIMIT) ||
            (addr & (HVF_PAGE - 1)) != (p->p_offset & (HVF_PAGE - 1)))
            goto done;
        unsigned f = p->p_flags & 7;
        if (!(f & PF_R) || ((f & PF_W) && (f & PF_X))) goto done;
        uint64_t end = addr + p->p_memsz;
        if (end > image.end) image.end = end;
        if ((f & PF_X) && image.entry >= addr && image.entry < end &&
            end - image.entry >= 4) executable = 1;
        for (uint64_t page = addr / HVF_PAGE; page <= (end - 1) / HVF_PAGE; page++) {
            if (pages[page] || m->flags[page]) goto done;
            pages[page] = (unsigned char)(HVF_PAGE_IMAGE | f);
        }
        if (eh.e_phoff >= p->p_offset &&
            range(eh.e_phoff - p->p_offset, phsize, p->p_filesz))
            image.phdr = addr + eh.e_phoff - p->p_offset;
    }
    if (!executable || !image.phdr) goto done;
    /* No host relocations are applied: static PIE startup performs its own. */
    for (unsigned i = 0; i < eh.e_phnum; i++) {
        const Elf64_Phdr *p = &ph[i];
        if (p->p_type != PT_LOAD || !p->p_memsz) continue;
        uint64_t addr = image.bias + p->p_vaddr;
        memset(m->ram + addr, 0, (size_t)p->p_memsz);
        if (read_exact(fd, m->ram + addr, (size_t)p->p_filesz, p->p_offset))
            goto done;
    }
    for (size_t i = 0; i < sizeof(m->flags); i++)
        if (pages[i]) m->flags[i] = pages[i];
    image.phnum = eh.e_phnum;
    *out = image;
    rc = 0;
done:
    free(pages);
    free(ph);
    return rc;
}

int hvf_image_load(struct hvf_memory *m, const char *path, struct hvf_image *out)
{
    if (!path) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    int rc = load_fd(m, fd, PIE_BASE, 0, out);
    close(fd);
    return rc;
}

int hvf_image_load_fd(struct hvf_memory *m, int fd, struct hvf_image *out)
{
    return load_fd(m, fd, PIE_BASE, 0, out);
}

int hvf_interpreter_load(struct hvf_memory *m, int fd, uint64_t minimum,
                         struct hvf_image *out)
{
    return load_fd(m, fd, minimum, 1, out);
}
