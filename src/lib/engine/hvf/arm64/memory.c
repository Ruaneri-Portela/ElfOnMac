#include "memory.h"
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
    m->heap_base = m->heap_end = up(image_end);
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

/* Data-only mappings in this first implementation: no executable mmap,
 * no file backing, no replacement of ELF/stack/shim/heap mappings.
 * ARM page tables cannot express write-only user memory. */
static int data_prot(uint64_t prot)
{
    if (prot > 3) return -1;
    return (prot & 1 ? HVF_PAGE_R : 0) |
           (prot & 2 ? HVF_PAGE_R | HVF_PAGE_W : 0);
}

int64_t hvf_mmap(struct hvf_memory *m, uint64_t hint, uint64_t len,
                 uint64_t prot, uint64_t flags, uint64_t fd, uint64_t offset)
{
    (void)fd; /* Linux ignores fd for MAP_ANONYMOUS. */
    if (flags != 0x22 || offset || data_prot(prot) < 0) return -22;
    if (!len || len > LIMIT) return -22;
    uint64_t n = up(len), start = m->heap_limit;
    if (start >= LIMIT || n > LIMIT - start) return -12;
    /* Treat hint as a hint: try it if the entire range is available. */
    uint64_t end;
    if (page_range(hint, len, start, LIMIT, &end)) {
        uint64_t a;
        for (a = hint; a < end && !m->flags[a / PAGE]; a += PAGE) {}
        if (a == end) start = hint;
    }
    uint64_t run = 0, base = 0;
    for (uint64_t a = start; a < LIMIT; a += PAGE) {
        if (m->flags[a / PAGE]) { run = 0; continue; }
        if (!run) base = a;
        run += PAGE;
        if (run == n) {
            memset(m->ram + base, 0, (size_t)n);
            for (uint64_t p = base; p < base + n; p += PAGE)
                set_page(m, p, HVF_PAGE_DYNAMIC | (unsigned)data_prot(prot));
            return (int64_t)base;
        }
    }
    return -12;
}

int64_t hvf_mprotect(struct hvf_memory *m, uint64_t a, uint64_t len,
                     uint64_t prot)
{
    int f = data_prot(prot);
    uint64_t end;
    if (f < 0 || (a & (PAGE - 1))) return -22;
    if (!len) return 0;
    if (!page_range(a, len, m->heap_limit, LIMIT, &end)) return -22;
    for (uint64_t p = a; p < end; p += PAGE)
        if (!(m->flags[p / PAGE] & HVF_PAGE_DYNAMIC)) return -12;
    for (uint64_t p = a; p < end; p += PAGE)
        set_page(m, p, HVF_PAGE_DYNAMIC | (unsigned)f);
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
