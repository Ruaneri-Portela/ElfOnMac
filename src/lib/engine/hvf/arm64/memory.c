#define _POSIX_C_SOURCE 200809L
#include "memory.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

#define PAGE HVF_PAGE
#define LIMIT (HVF_STACK_BASE - PAGE)
#define HEAP_RESERVE (8ULL * 1024 * 1024)

static uint64_t up(uint64_t n) { return (n + PAGE - 1) & ~(PAGE - 1); }

int hvf_access(const struct hvf_memory *m, uint64_t a, uint64_t n,
               unsigned permission)
{
    if (!n) return 1;
    if (a < HVF_USER_BASE || a >= HVF_RAM || n > HVF_RAM - a)
        return 0;
    for (uint64_t p = a / PAGE; p <= (a + n - 1) / PAGE; p++)
        if ((m->flags[p] & permission) != permission) return 0;
    return 1;
}

void *hvf_span(const struct hvf_memory *m, uint64_t address, uint64_t size,
               unsigned permission)
{
    if (!hvf_access(m, address, size, permission)) return NULL;
    return m->ram + (size ? address : 0);
}

int hvf_string(const struct hvf_memory *m, uint64_t address,
               char *out, uint64_t capacity)
{
    if (!out || !capacity) return -22;
    for (uint64_t i = 0; i < capacity; i++) {
        if (address >= HVF_RAM || i >= HVF_RAM - address ||
            !hvf_access(m, address + i, 1, HVF_PAGE_R)) return -14;
        out[i] = (char)m->ram[address + i];
        if (!out[i]) return 0;
    }
    return -36;
}

uint64_t hvf_user_descriptor(uint64_t address, unsigned f)
{
    if (!(f & (HVF_PAGE_R | HVF_PAGE_W | HVF_PAGE_X))) return 0;
    return address | 3 | (1ULL << 10) | (3ULL << 8) | (1ULL << 53)
           | ((f & HVF_PAGE_W) ? (1ULL << 6) : (3ULL << 6))
           | ((f & HVF_PAGE_X) ? 0 : (1ULL << 54));
}

static void set_page(struct hvf_memory *m, uint64_t a, unsigned f)
{
    uint64_t *entries = (uint64_t *)(m->ram + HVF_L3);
    m->flags[a / PAGE] = (unsigned char)f;
    entries[a / PAGE] = hvf_user_descriptor(a, f);
    m->dirty = 1;
}

void hvf_memory_init(struct hvf_memory *m, uint64_t image_end)
{
    m->heap_base = m->heap_end = image_end > LIMIT ? LIMIT : up(image_end);
    if (m->heap_base > LIMIT) m->heap_base = m->heap_end = LIMIT;
    uint64_t available = LIMIT - m->heap_base;
    m->heap_limit = m->heap_base +
        (available < HEAP_RESERVE ? available : HEAP_RESERVE);
}

static int page_range(uint64_t a, uint64_t len, uint64_t lo, uint64_t hi,
                      uint64_t *end)
{
    if ((a & (PAGE - 1)) || !len || len > LIMIT || a < lo || a >= hi)
        return 0;
    uint64_t n = up(len);
    if (n > hi - a) return 0;
    *end = a + n;
    return 1;
}

/* Data-only mappings: private file snapshots or anonymous pages.
 * No executable mappings or destructive MAP_FIXED. */
static int data_prot(uint64_t prot)
{
    if (prot > 3) return -1;
    return (prot & 1 ? HVF_PAGE_R : 0) |
           (prot & 2 ? HVF_PAGE_R | HVF_PAGE_W : 0);
}

/* Mapeamentos com PROT_EXEC: apenas respaldados por arquivo, nunca W+X.
 * Mapeamentos anonimos continuam somente dados (sem JIT). */
static int exec_prot(uint64_t prot)
{
    if (prot & ~7ULL) return -1;
    int f = 0;
    if (prot & 1) f |= HVF_PAGE_R;
    if (prot & 2) f |= HVF_PAGE_W;
    if (prot & 4) f |= HVF_PAGE_X;
    if ((f & (HVF_PAGE_W | HVF_PAGE_X)) == (HVF_PAGE_W | HVF_PAGE_X)) return -1;
    if ((f & HVF_PAGE_X) && !(f & HVF_PAGE_R)) f |= HVF_PAGE_R;
    return f;
}

static int64_t allocate(struct hvf_memory *m, uint64_t hint, uint64_t len,
                        uint64_t prot, int fd, uint64_t offset, uint64_t file_size,
                        int fixed)
{
    int perm = fd >= 0 ? exec_prot(prot) : data_prot(prot);
    if (perm < 0 || !len || len > LIMIT) return -22;
    uint64_t n = up(len), base = 0;
    if (fixed) {
        /* MAP_FIXED nao destrutivo: so substitui paginas livres ou
         * reservas inacessiveis (PROT_NONE) do proprio convidado. */
        uint64_t end;
        if (!page_range(hint, len, HVF_USER_BASE, LIMIT, &end)) return -22;
        /* Pode substituir apenas mapeamentos dinamicos do proprio
         * convidado (o ld.so remapeia segmentos do mesmo arquivo);
         * imagem e stack nunca sao sobrescritas. */
        for (uint64_t a = hint; a < end; a += PAGE) {
            unsigned f = m->flags[a / PAGE];
            if ((f & (HVF_PAGE_R | HVF_PAGE_W | HVF_PAGE_X)) &&
                !(f & HVF_PAGE_DYNAMIC)) {
                if (getenv("ELFONMAC_DEBUG"))
                    fprintf(stderr, "[HVF] fixed conflict at %#llx flags=%#x\n",
                            (unsigned long long)a, f);
                return -22;
            }
        }
        for (uint64_t a = hint; a < end; a += PAGE) set_page(m, a, 0);
        base = hint;
    } else {
    /* Topo para baixo dentro da faixa do heap: o brk cresce para cima a
     * partir da imagem e mmap desce do topo, sem disputar a mesma area. */
    uint64_t lower = m->heap_limit;
    if (lower >= LIMIT || n > LIMIT - lower) return -12;
    uint64_t end;
    int found = 0;
    if (page_range(hint, len, lower, LIMIT, &end)) {
        uint64_t a;
        for (a = hint; a < end && !m->flags[a / PAGE]; a += PAGE) {}
        if (a == end) { base = hint; found = 1; }
    }
    for (uint64_t start = LIMIT - n; !found; start -= PAGE) {
        uint64_t a;
        for (a = start; a < start + n && !m->flags[a / PAGE]; a += PAGE) {}
        if (a == start + n) { base = start; found = 1; break; }
        if (start <= lower) break;
    }
    if (!found) return -12;
    }
    {
        memset(m->ram + base, 0, (size_t)n);
        if (fd >= 0) {
            uint64_t available = file_size > offset ? file_size - offset : 0;
            uint64_t count = available < n ? available : n;
            uint64_t done = 0;
            while (done < count) {
                ssize_t r = pread(fd, m->ram + base + done,
                                  (size_t)(count - done), (off_t)(offset + done));
                if (r < 0 && errno == EINTR) continue;
                if (r <= 0) {
                    memset(m->ram + base, 0, (size_t)n);
                    return -5;
                }
                done += (uint64_t)r;
            }
        }
        for (uint64_t p = base; p < base + n; p += PAGE)
            set_page(m, p, HVF_PAGE_DYNAMIC | (unsigned)perm);
        return (int64_t)base;
    }
}

int64_t hvf_mmap(struct hvf_memory *m, uint64_t hint, uint64_t len,
                 uint64_t prot, uint64_t flags, uint64_t fd, uint64_t offset)
{
    (void)fd;
    if ((flags != 0x22 && flags != 0x32) || offset) return -22;
    return allocate(m, hint, len, prot, -1, 0, 0, flags == 0x32);
}

int64_t hvf_mmap_file(struct hvf_memory *m, uint64_t hint, uint64_t len,
                     uint64_t prot, uint64_t flags, int fd, uint64_t offset)
{
    if ((flags != 2 && flags != 0x12) || (offset & (PAGE - 1)) ||
        offset > INT64_MAX || !len || len > LIMIT || exec_prot(prot) < 0)
        return -22;
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) return -9;
    if (!S_ISREG(st.st_mode) || st.st_size < 0) return -19;
    uint64_t size = (uint64_t)st.st_size;
    /* Mapeia ate o fim do arquivo: paginas alem do EOF ficam zeradas (o
     * ld.so mapeia a extensao .bss junto com a biblioteca). Sem SIGBUS. */
    if (offset >= size) return -22;
    return allocate(m, hint, len, prot, fd, offset, size, flags == 0x12);
}

int64_t hvf_mprotect(struct hvf_memory *m, uint64_t a, uint64_t len,
                     uint64_t prot)
{
    int f = exec_prot(prot);
    uint64_t end;
    if (f < 0 || (a & (PAGE - 1))) return -22;
    if ((f & (HVF_PAGE_W | HVF_PAGE_X)) == (HVF_PAGE_W | HVF_PAGE_X))
        return -22; /* nunca W+X */
    if (!len) return 0;
    /* Paginas de imagem tambem podem mudar de permissao (RELRO do ld.so);
     * so paginas realmente mapeadas sao aceitas. */
    if (!page_range(a, len, HVF_USER_BASE, LIMIT, &end)) return -22;
    for (uint64_t p = a; p < end; p += PAGE)
        if (!m->flags[p / PAGE]) return -12;
    for (uint64_t p = a; p < end; p += PAGE)
        set_page(m, p, (m->flags[p / PAGE] & HVF_PAGE_DYNAMIC) | (unsigned)f);
    return 0;
}

int64_t hvf_munmap(struct hvf_memory *m, uint64_t a, uint64_t len)
{
    uint64_t end;
    if (!page_range(a, len, m->heap_limit, LIMIT, &end)) return -22;
    for (uint64_t p = a; p < end; p += PAGE)
        if (m->flags[p / PAGE] & HVF_PAGE_DYNAMIC) {
            set_page(m, p, 0);
            memset(m->ram + p, 0, PAGE);
        }
    return 0;
}

uint64_t hvf_brk(struct hvf_memory *m, uint64_t a)
{
    if (a < m->heap_base || a > m->heap_limit) return m->heap_end;
    uint64_t old = up(m->heap_end), next = up(a);
    for (uint64_t p = old; p < next; p += PAGE) {
        memset(m->ram + p, 0, PAGE);
        set_page(m, p, HVF_PAGE_R | HVF_PAGE_W);
    }
    for (uint64_t p = next; p < old; p += PAGE) {
        set_page(m, p, 0);
        memset(m->ram + p, 0, PAGE);
    }
    return m->heap_end = a;
}
