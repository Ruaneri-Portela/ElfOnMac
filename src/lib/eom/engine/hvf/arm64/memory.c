#define _POSIX_C_SOURCE 200809L
#include "eom/engine/hvf/arm64/memory.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>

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
    if (f & HVF_PAGE_X) {
        __builtin___clear_cache((char *)m->ram + a, (char *)m->ram + a + PAGE);
        m->icache_dirty = 1;
    }
    /* Wine-style W^X emulation: a page that wants both is mapped with one
     * side at a time; hvf_wx_flip() switches it on write/execute faults. */
    unsigned effective = f;
    if (f & HVF_PAGE_WX)
        effective = (f & HVF_PAGE_WX_EXEC) ? (f & ~HVF_PAGE_W) : (f & ~HVF_PAGE_X);
    m->flags[a / PAGE] = (unsigned short)f;
    entries[a / PAGE] = hvf_user_descriptor(a, effective);
    m->dirty = 1;
}

/* Flip a W+X page between its writable and executable alias. Returns 1 when
 * the page was switched (the caller must retry the faulting instruction). */
int64_t hvf_wx_flip(struct hvf_memory *m, uint64_t addr, int want_exec)
{
    if (addr >= LIMIT) return 0;
    uint64_t p = addr & ~(PAGE - 1);
    unsigned f = m->flags[p / PAGE];
    if (!(f & HVF_PAGE_WX)) return 0;
    int is_exec = (f & HVF_PAGE_WX_EXEC) != 0;
    if (!!want_exec == is_exec) return 0;
    unsigned nf = want_exec ? (f | HVF_PAGE_WX_EXEC) : (f & ~HVF_PAGE_WX_EXEC);
    set_page(m, p, nf);
    return 1;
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

/* Linux prot flags; W^X is emulated: a W+X request is stored in the flags
 * (both W and X) and mapped as one side at a time (see hvf_wx_flip). */
static int encode_prot(uint64_t prot)
{
    return (prot & 1 ? HVF_PAGE_R : 0) |
           (prot & 2 ? HVF_PAGE_R | HVF_PAGE_W : 0) |
           (prot & 4 ? HVF_PAGE_R | HVF_PAGE_X : 0);
}

static int guest_prot(uint64_t prot)
{
    if (prot > 7 || (prot & 6) == 6) return -1;
    return encode_prot(prot);
}

#define MAP_FIXED_L 0x10ULL
#define MAP_NOREPLACE_L 0x100000ULL

static int64_t allocate(struct hvf_memory *m, uint64_t hint, uint64_t len,
                        uint64_t prot, uint64_t flags, int fd, uint64_t offset,
                        uint64_t file_size)
{
    int f = guest_prot(prot);
    if (f < 0 || !len || len > LIMIT) return -22;
    uint64_t n = up(len), start = m->heap_limit, base = 0, end;
    if (start >= LIMIT || n > LIMIT - start) return -12;
    int fixed = !!(flags & MAP_FIXED_L), noreplace = !!(flags & MAP_NOREPLACE_L);
    if (fixed || noreplace) {
        if (!page_range(hint, len, start, LIMIT, &end)) return -22;
        for (uint64_t p = hint; p < end; p += PAGE) {
            unsigned old = m->flags[p / PAGE];
            if (old && noreplace) return -17;
            if (old && !(old & HVF_PAGE_DYNAMIC)) return -22;
        }
        base = hint;
    } else {
        if (page_range(hint, len, start, LIMIT, &end)) {
            uint64_t p;
            for (p = hint; p < end && !m->flags[p / PAGE]; p += PAGE) {}
            if (p == end) base = hint;
        }
        if (!base) {
            uint64_t run = 0;
            for (uint64_t p = start; p < LIMIT; p += PAGE) {
                if (m->flags[p / PAGE]) { run = 0; continue; }
                run += PAGE;
                if (run == n) { base = p + PAGE - n; break; }
            }
        }
        if (!base) return -12;
    }

    /* Read file contents before replacing any existing mapping. On failure
     * leave the original bytes and page permissions untouched. */
    unsigned char *snapshot = NULL;
    if (fd >= 0) {
        snapshot = calloc(1, (size_t)n);
        if (!snapshot) return -12;
        uint64_t available = file_size - offset;
        uint64_t count = available < n ? available : n;
        uint64_t done = 0;
        while (done < count) {
            ssize_t r = pread(fd, snapshot + done, (size_t)(count - done),
                              (off_t)(offset + done));
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) { free(snapshot); return -5; }
            done += (uint64_t)r;
        }
    }
    if (snapshot) {
        memcpy(m->ram + base, snapshot, (size_t)n);
        free(snapshot);
    } else memset(m->ram + base, 0, (size_t)n);
    for (uint64_t p = base; p < base + n; p += PAGE)
        set_page(m, p, HVF_PAGE_DYNAMIC | (unsigned)f);
    return (int64_t)base;
}

int64_t hvf_mmap(struct hvf_memory *m, uint64_t hint, uint64_t len,
                 uint64_t prot, uint64_t flags, uint64_t fd, uint64_t offset)
{
    (void)fd;
    if ((flags & ~(MAP_FIXED_L | MAP_NOREPLACE_L)) != 0x22 ||
        ((flags & MAP_FIXED_L) && (flags & MAP_NOREPLACE_L)) || offset) return -22;
    return allocate(m, hint, len, prot, flags, -1, 0, 0);
}

int64_t hvf_mmap_file(struct hvf_memory *m, uint64_t hint, uint64_t len,
                     uint64_t prot, uint64_t flags, int fd, uint64_t offset)
{
    if ((flags & ~(MAP_FIXED_L | MAP_NOREPLACE_L)) != 2 ||
        ((flags & MAP_FIXED_L) && (flags & MAP_NOREPLACE_L)) ||
        (offset & (PAGE - 1)) || offset > INT64_MAX ||
        !len || len > LIMIT || guest_prot(prot) < 0) return -22;
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) return -9;
    int status = fcntl(fd, F_GETFL);
    if (status < 0) return -9;
    if ((status & O_ACCMODE) == O_WRONLY) return -13;
    if (!S_ISREG(st.st_mode) || st.st_size < 0) return -19;
    uint64_t size = (uint64_t)st.st_size;
    /* Mapeia ate o fim do arquivo: paginas alem do EOF ficam zeradas (o
     * ld.so mapeia a extensao .bss junto com a biblioteca). Sem SIGBUS. */
    if (offset >= size) return -22;
    return allocate(m, hint, len, prot, flags, fd, offset, size);
}

int64_t hvf_mprotect(struct hvf_memory *m, uint64_t a, uint64_t len,
                     uint64_t prot)
{
    /* W+X is emulated like Wine does on ARM64 macOS: keep the intent in the
     * flags, map one side (RW initially) and flip on faults. */
    int f = prot > 7 ? -1 : encode_prot(prot);
    if (f > 0 && (f & (HVF_PAGE_W | HVF_PAGE_X)) == (HVF_PAGE_W | HVF_PAGE_X))
        f |= HVF_PAGE_WX; /* both wanted: start on the writable side */
    uint64_t end;
    if (f < 0 || (a & (PAGE - 1))) return -22;
    if (!len) return 0;
    if (!page_range(a, len, HVF_USER_BASE, LIMIT, &end)) return -22;
    for (uint64_t p = a; p < end; p += PAGE) {
        unsigned old = m->flags[p / PAGE];
        if (old & HVF_PAGE_DYNAMIC) continue;
        if (!(old & HVF_PAGE_IMAGE)) return -12;
        /* Initial image pages may only lose permissions (RELRO). */
        if (((unsigned)f & old) != (unsigned)f) return -13;
    }
    for (uint64_t p = a; p < end; p += PAGE)
        set_page(m, p, (m->flags[p / PAGE] & (HVF_PAGE_DYNAMIC | HVF_PAGE_IMAGE)) |
                         (unsigned)f);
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
