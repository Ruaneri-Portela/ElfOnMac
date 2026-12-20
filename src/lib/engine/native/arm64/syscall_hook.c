#include "elf.h"
#include "elfonmac.h"
#include "opencl_bridge.h"
#include "openal_bridge.h"
#include "vulkan_bridge.h"
#include "video_bridge.h"
#include "x18_abi.h"
#include "src/lib/bind/graphics/vulkan_native_bridge.h"
#include "src/lib/bind/libc/libc_stub.h"
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/arm/thread_status.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#if __has_include(<os/arch/arm64.h>)
#include <os/arch/arm64.h>
#define EOM_HAS_CUSTOM_X18 1
#endif
#include <capstone/capstone.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>
extern void *jit_stack_top;
extern void *g_guest_stack_top;
static void *jit_stack_base;
extern uintptr_t g_host_tp;
extern uintptr_t g_guest_tp_good;
extern uintptr_t g_guest_tp;

/* Per-host-thread JIT stack slices.
 *
 * On Darwin, the offset of a __thread variable relative to TPIDRRO_EL0 is
 * DIFFERENT on the main thread and on pthread_create threads (verified
 * empirically), so a trampoline cannot locate per-thread state with a
 * patched TLS offset computed on the main thread. Instead the trampoline
 * calls eom_jit_stack_top(), which returns the calling host thread's slice
 * from pthread-specific storage (libsystem uses TPIDRRO_EL0, which guest
 * code never touches). Each slice is 1 MiB; the word at top-16 is a
 * cursor (next free frame top) so nested trampoline entries descend
 * instead of overwriting the outer save frame. */
#define EOM_JIT_SLICE_SIZE (1ULL << 20)
__thread uintptr_t g_thread_guest_tp_good;
static pthread_key_t eom_jit_key;
static pthread_once_t eom_jit_once = PTHREAD_ONCE_INIT;
static void eom_jit_make_key(void) {
  /* No destructor: the slice is the stack the thread is running on when
   * pthread_exit unwinds it (guest thread exit via os_exit), so unmapping
   * it from a key destructor would destroy the active stack. Slices leak
   * 1 MiB of VM per host thread ever created (untouched pages stay lazy),
   * which is bounded by the thread count of a single guest process. */
  pthread_key_create(&eom_jit_key, NULL);
}
void *eom_jit_stack_top(void) {
  pthread_once(&eom_jit_once, eom_jit_make_key);
  void *top = pthread_getspecific(eom_jit_key);
  if (top)
    return top;
  void *base =
      mmap(NULL, EOM_JIT_SLICE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (base == MAP_FAILED)
    abort();
  top = (char *)base + EOM_JIT_SLICE_SIZE;
  *(void **)((char *)top - 16) = (char *)top - 16; /* cursor = free top */
  pthread_setspecific(eom_jit_key, top);
  return top;
}
/* Host-call entry used by the trampoline: the guest x18 is already saved in
 * the frame, so switch this thread back to the Darwin ABI before touching
 * libSystem (pthread-specific storage included). */
void *eom_jit_stack_top_from_guest(void) {
  eom_x18_guest_leave();
  return eom_jit_stack_top();
}

/* Base of the innermost live save frame on this host thread, or NULL when
 * no trampoline frame is active. */
void *eom_cur_frame(void) {
  pthread_once(&eom_jit_once, eom_jit_make_key);
  void *top = pthread_getspecific(eom_jit_key);
  if (!top)
    return NULL;
  void *fr = *(void **)((char *)top - 16);
  if (fr >= (char *)top - 16)
    return NULL;
  return fr;
}
uint64_t eom_guest_tp_fallback(void) {
  if (g_thread_guest_tp_good > 0x10000)
    return g_thread_guest_tp_good;
  if (g_guest_tp_good > 0x10000)
    return g_guest_tp_good;
  return g_guest_tp;
}

// ============================================================
//  JIT REGION GLOBAL (Hardened Runtime safe)
// ============================================================
static void *jit_region = NULL;
static size_t jit_region_size = 0;
static int jit_region_plain;
static pthread_mutex_t jit_patch_lock = PTHREAD_MUTEX_INITIALIZER;

/* A fork child inherits jit_patch_lock but not the thread holding it: the
 * guest's execve in the child then deadlocks in patch_module (observed with
 * Parole's posix_spawn children). Re-establish a consistent lock across
 * fork, like the registry lock does. */
static void jit_atfork_prepare(void) { pthread_mutex_lock(&jit_patch_lock); }
static void jit_atfork_parent(void) { pthread_mutex_unlock(&jit_patch_lock); }
static void jit_atfork_child(void) { pthread_mutex_unlock(&jit_patch_lock); }
__attribute__((constructor)) static void jit_atfork_register(void) {
  pthread_atfork(jit_atfork_prepare, jit_atfork_parent, jit_atfork_child);
}
extern int g_runtime_syscalls;
static uint64_t img_vmin, img_vmax;
static int64_t img_bias;
/* Whole-segment scans (DSOs) can walk embedded data; section-scoped scans
 * (main image, interpreter) cannot, and must keep patching hand-written asm
 * that lacks usable unwind info. */
static int scan_require_fde;

int64_t guest_bias(void) { return img_bias; }
void arch_image_range(uint64_t *lo, uint64_t *hi) {
  if (lo)
    *lo = img_vmin;
  if (hi)
    *hi = img_vmax;
}
uint64_t guest_to_host(uint64_t a) {
  if (!img_bias)
    return a;
  uint64_t lo = img_vmin + (uint64_t)img_bias;
  uint64_t hi = img_vmax + (uint64_t)img_bias + 0x10000;
  if (a >= lo && a < hi)
    return a;
  uint64_t b = a + (uint64_t)img_bias;
  if (b >= lo && b < hi)
    return b;
  return a;
}

static size_t jit_region_used = 0;

extern void *jit_region_external;
extern size_t jit_region_external_size;

#define JIT_REGION_SIZE (16ULL * 1024 * 1024)
#define EOM_JIT_MAX_BYTES (64ULL * 1024 * 1024)
static size_t jit_total_bytes;
static struct {
  uintptr_t start, end;
  size_t left;
} arena_pool[16];
static unsigned pool_count;
void arch_reserve_pool(uintptr_t start, size_t bytes) {
  if (pool_count < sizeof(arena_pool) / sizeof(arena_pool[0]))
    arena_pool[pool_count++] = (typeof(arena_pool[0])){start, start + bytes, bytes};
}

/* The loader's own arena is a PROT_NONE reservation we own; once the free
 * address space around a site is exhausted, near JIT pools are carved from
 * its upper part (keeping the lower part for image and interpreter). */
static uint64_t g_arena_base, g_arena_size;
static uintptr_t g_arena_carve;
static uintptr_t g_arena_floor;
void arch_set_arena_range(uint64_t base, uint64_t size) {
  g_arena_base = base;
  g_arena_size = size;
  {
    int eom_jit_owns_range(uintptr_t, uintptr_t);
    extern int (*eom_jit_range_check)(uintptr_t, uintptr_t);
    eom_jit_range_check = eom_jit_owns_range;
  }
}
/* Everything below @floor belongs to the guest image: carve only above it. */
void arch_set_arena_floor(uintptr_t floor) {
  g_arena_floor = floor;
}
static void *carve_from_arena(uintptr_t anchor, size_t size, int *plain) {
  if (!g_arena_base || !g_arena_size)
    return NULL;
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  uintptr_t top = (uintptr_t)(g_arena_base + g_arena_size);
  uintptr_t floor = g_arena_floor
                        ? g_arena_floor
                        : (uintptr_t)(g_arena_base + g_arena_size / 4 * 3);
  if (floor < (uintptr_t)g_arena_base + 0x100000)
    floor = (uintptr_t)g_arena_base + 0x100000;
  /* Bump upward from the guest image: the sites live just above it, so the
   * first pools stay in branch range instead of starting at the arena top. */
  if (!g_arena_carve)
    g_arena_carve = floor;
  if (anchor > g_arena_carve + 0x7000000)
    g_arena_carve = anchor - 0x7000000;
  if (g_arena_carve < floor)
    g_arena_carve = floor;
  size = (size + page - 1) & ~(page - 1);
  for (int tries = 0; tries < 4096; tries++) {
    uintptr_t cand = (g_arena_carve + page - 1) & ~(uintptr_t)(page - 1);
    if (cand + size > top)
      break;
    int64_t dist = (int64_t)cand - (int64_t)anchor;
    if (dist <= -0x7e00000) {
      g_arena_carve = cand + size;
      continue;
    }
    if (dist >= 0x7e00000)
      break;
    for (unsigned i = 0; i < pool_count; i++)
      if (cand < arena_pool[i].end && cand + size > arena_pool[i].start)
        g_arena_carve = arena_pool[i].end;
    if (g_arena_carve > cand)
      continue;
    if (mprotect((void *)cand, size, PROT_READ | PROT_WRITE) != 0 ||
        mprotect((void *)cand, page, PROT_READ | PROT_EXEC) != 0) {
      g_arena_carve = cand + size;
      continue;
    }
    g_arena_carve = cand + size;
    *plain = 1; /* Subrange uses per-page RW/RX transitions. */
    jit_total_bytes += size;
    return (void *)cand;
  }
  return NULL;
}

/* MAP_JIT placement hints may be ignored by Darwin. In a non-hardened
 * executable, allocate an unused virtual range without overwrite and
 * switch ordinary pages RW -> RX. Never write to a live guest JIT page. */
static void *allocate_near_jit(uintptr_t anchor, size_t size, int *plain) {
  if (size > EOM_JIT_MAX_BYTES - jit_total_bytes) {
    errno = ENOMEM;
    return NULL;
  }
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  for (unsigned i = 0; i < pool_count; i++) {
    if (arena_pool[i].left < size)
      continue;
    uintptr_t p = arena_pool[i].start + arena_pool[i].left - size;
    uintptr_t dist = p > anchor ? p - anchor : anchor - p;
    if (dist < 0x7e00000 && !mprotect((void *)p, size, PROT_READ | PROT_WRITE) &&
        !mprotect((void *)p, page, PROT_READ | PROT_EXEC)) {
      arena_pool[i].left -= size;
      jit_total_bytes += size;
      *plain = 1;
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[NEAR] arena %p size=%zu\n", (void *)p, size);
      return (void *)p;
    }
  }
  int dbg = getenv("ELFONMAC_DEBUG") != NULL;
  int mm_far = 0, mv_fail = 0, mv_far = 0, mprot_fail = 0;
  uintptr_t origin = anchor & ~(uintptr_t)(page - 1);
  /* Duas passadas: primeiro a janela de 16 MiB (mmap e mach_vm), depois uma
   * varredura fina de 256 KiB so com mach_vm para achar buracos pequenos
   * quando o espaco ao redor do site esta fragmentado. */
  for (int pass = 0; pass < 2; pass++) {
    uintptr_t step = pass ? (uintptr_t)0x40000 : (uintptr_t)JIT_REGION_SIZE;
    for (uintptr_t delta = step; delta < 0x7e00000; delta += step) {
      if (pass && !(delta % JIT_REGION_SIZE))
        continue; /* ja tentado */
      for (int dir = 0; dir < 2; dir++) {
        if ((!dir && origin > UINTPTR_MAX - delta) || (dir && origin < delta))
          continue;
        uintptr_t hint = dir ? origin - delta : origin + delta;
        if (!pass) {
          void *p = mmap((void *)hint, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
          if (p != MAP_FAILED) {
            uintptr_t addr = (uintptr_t)p;
            uintptr_t dist = addr > anchor ? addr - anchor : anchor - addr;
            if (dist < 0x7e00000) {
              *plain = 0;
              jit_total_bytes += size;
              if (getenv("ELFONMAC_DEBUG"))
                fprintf(stderr, "[NEAR] mmap %p size=%zu\n", p, size);
              return p;
            }
            mm_far++;
            munmap(p, size);
          }
        }
        mach_vm_address_t addr = hint;
        if (mach_vm_allocate(mach_task_self(), &addr, size, VM_FLAGS_FIXED) != KERN_SUCCESS) {
          mv_fail++;
          continue;
        }
        int64_t dist = (int64_t)addr - (int64_t)anchor;
        if (dist <= -0x7e00000 || dist >= 0x7e00000) {
          mv_far++;
          mach_vm_deallocate(mach_task_self(), addr, size);
          continue;
        }
        if (mprotect((void *)(uintptr_t)addr, page, PROT_READ | PROT_EXEC) == 0) {
          *plain = 1;
          jit_total_bytes += size;
          if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[NEAR] mach %p size=%zu\n", (void *)(uintptr_t)addr, size);
          return (void *)(uintptr_t)addr;
        }
        mprot_fail++;
        mach_vm_deallocate(mach_task_self(), addr, size);
      }
    }
  }
  /* Fixed-stride probes miss gaps that are smaller than the stride or
   * start between probes. Walk the VM regions to find those gaps. */
  const uintptr_t reach = 0x7e00000;
  mach_vm_address_t cursor = origin > reach ? origin - reach + page : page;
  mach_vm_address_t limit = origin + reach;
  while (cursor < limit && size <= limit - cursor) {
    mach_vm_address_t next = cursor;
    mach_vm_size_t span = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    kern_return_t kr = mach_vm_region(mach_task_self(), &next, &span, VM_REGION_BASIC_INFO_64,
                                      (vm_region_info_t)&info, &count, &object);
    if (object != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), object);
    if (kr == KERN_INVALID_ADDRESS ||
        (kr == KERN_SUCCESS && next > cursor && size <= next - cursor)) {
      mach_vm_address_t addr = cursor;
      if (mach_vm_allocate(mach_task_self(), &addr, size, VM_FLAGS_FIXED) == KERN_SUCCESS) {
        if (mprotect((void *)(uintptr_t)addr, page, PROT_READ | PROT_EXEC) == 0) {
          *plain = 1;
          jit_total_bytes += size;
          return (void *)(uintptr_t)addr;
        }
        mach_vm_deallocate(mach_task_self(), addr, size);
      }
    }
    if (kr != KERN_SUCCESS || next + span <= cursor)
      break;
    cursor = next + span;
  }
  void *carved = carve_from_arena(anchor, size, plain);
  if (dbg)
    fprintf(stderr,
            "[NEAR] anchor=%#lx size=%zu mm_far=%d mv_fail=%d mv_far=%d "
            "mprot_fail=%d arena=%p+%zu carved=%p\n",
            (unsigned long)anchor, size, mm_far, mv_fail, mv_far, mprot_fail, (void *)g_arena_base,
            g_arena_size, carved);
  return carved;
}

static void init_jit_region(size_t size) {
  if (jit_region)
    return;
  if (jit_region_external && jit_region_external_size >= size) {
    jit_region = jit_region_external;
    jit_region_size = jit_region_external_size;
    jit_region_plain = jit_region_external_plain;
    jit_total_bytes += jit_region_size;
  } else {
    if (size < JIT_REGION_SIZE)
      size = JIT_REGION_SIZE;
    jit_region =
        allocate_near_jit((uintptr_t)(img_vmin + (uint64_t)img_bias), size, &jit_region_plain);
    if (!jit_region) {
      fprintf(stderr, "[-] cannot allocate ARM64 JIT in branch range\n");
      abort();
    }
    jit_region_size = size;
  }
  jit_region_used = 0;
  EOM_LOG("[+] JIT region @ %p (%zu KB, %s)\n", jit_region, jit_region_size >> 10,
          jit_region_plain ? "RW/RX" : "MAP_JIT");
}

// ============================================================
//  ARM64 helpers – MOVZ / MOVK
// ============================================================
static uint32_t movz(int reg, uint16_t imm, int shift) {
  return 0xD2800000 | ((shift / 16) << 21) | (imm << 5) | reg;
}

static uint32_t movk(int reg, uint16_t imm, int shift) {
  return 0xF2800000 | ((shift / 16) << 21) | (imm << 5) | reg;
}

static void patch_load_imm64(void *ptr, int reg, uint64_t value) {
  uint32_t *p = (uint32_t *)ptr;
  p[0] = movz(reg, (value >> 0) & 0xFFFF, 0);
  p[1] = movk(reg, (value >> 16) & 0xFFFF, 16);
  p[2] = movk(reg, (value >> 32) & 0xFFFF, 32);
  p[3] = movk(reg, (value >> 48) & 0xFFFF, 48);

  __builtin___clear_cache((char *)p, (char *)(p + 4));
}

static int encode_branch(uintptr_t from, uintptr_t to, uint32_t *instruction) {
  int64_t delta = (int64_t)to - (int64_t)from;
  if ((delta & 3) || delta < -(1LL << 27) || delta >= (1LL << 27))
    return -1;
  *instruction = 0x14000000u | ((uint32_t)(delta / 4) & 0x03ffffffu); /* B imm26 */
  return 0;
}

// ============================================================
//  JIT CALLBACK (allowlist)
// ============================================================
struct jit_code {
  void *instructions;
  size_t length;
  size_t offset; // slot独占 da trampolinae dentro da região JIT
  uintptr_t patch_handler;
  uintptr_t patch_retaddr;
  uintptr_t patch_jit_top_fn;
  uintptr_t patch_fallback_fn;
  uintptr_t patch_retaddr_arg;
  uintptr_t patch_x18_enter;
  size_t patch_offset_handler;
  size_t patch_offset_retaddr;
  size_t patch_offset_jit_top_fn;
  size_t patch_offset_fallback_fn;
  size_t patch_offset_retaddr_arg;
  size_t patch_offset_x18_enter;
};

// Callback seguro: copia instruções + patch para o slot desta trampoline
static int jit_write_callback(void *context) {
  struct jit_code *code = (struct jit_code *)context;
  if (!code || !code->instructions)
    return -1;
  if (code->length > jit_region_size - code->offset) {
    if (getenv("EOM_JITDBG"))
      fprintf(stderr, "[JITDBG] region overflow len=%#zx off=%#zx size=%#zx\n", code->length,
              code->offset, jit_region_size);
    return -1;
  }

  uint8_t *dst = (uint8_t *)jit_region + code->offset;
  uint32_t return_branch = 0;
  if (code->patch_offset_retaddr && encode_branch((uintptr_t)(dst + code->patch_offset_retaddr),
                                                  code->patch_retaddr, &return_branch)) {
    if (getenv("EOM_JITDBG"))
      fprintf(stderr, "[JITDBG] branch out of range from=%p to=%p delta=%lld\n",
              (void *)(dst + code->patch_offset_retaddr), (void *)code->patch_retaddr,
              (long long)((int64_t)code->patch_retaddr -
                          (int64_t)(uintptr_t)(dst + code->patch_offset_retaddr)));
    return -1;
  }
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  uintptr_t begin = (uintptr_t)dst & ~(uintptr_t)(page - 1);
  uintptr_t end = ((uintptr_t)dst + code->length + page - 1) & ~(uintptr_t)(page - 1);
  if (jit_region_plain) {
    if (mprotect((void *)begin, end - begin, PROT_READ | PROT_WRITE)) {
      if (getenv("EOM_JITDBG"))
        fprintf(stderr, "[JITDBG] mprotect RW failed @%p errno=%d\n", (void *)begin, errno);
      return -1;
    }
  } else if (pthread_jit_write_protect_supported_np()) {
    eom_jit_protect(0);
  }
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[JIT] slot off=%#zx len=%#zx @%p handler=%p ret=%p\n", code->offset,
            code->length, dst, (void *)code->patch_handler, (void *)code->patch_retaddr);

  // Copia código para o slot JIT
  memcpy(dst, code->instructions, code->length);

  // patch x16 = eom_jit_stack_top / eom_guest_tp_fallback
  if (code->patch_offset_jit_top_fn)
    patch_load_imm64(dst + code->patch_offset_jit_top_fn, 16, code->patch_jit_top_fn);
  if (code->patch_offset_fallback_fn)
    patch_load_imm64(dst + code->patch_offset_fallback_fn, 16, code->patch_fallback_fn);
  if (code->patch_offset_retaddr_arg)
    patch_load_imm64(dst + code->patch_offset_retaddr_arg, 6, code->patch_retaddr_arg);

  // patch x27 = handler
  if (code->patch_offset_handler)
    patch_load_imm64(dst + code->patch_offset_handler, 16, code->patch_handler);
  if (code->patch_offset_x18_enter) {
    if (code->patch_x18_enter) {
      patch_load_imm64(dst + code->patch_offset_x18_enter, 16, code->patch_x18_enter);
    } else {
      /* Integration disabled: neutralise the load-and-branch, keeping the
       * surrounding str/ldr x0 pair (free frame slot) harmless. */
      uint32_t *p = (uint32_t *)(dst + code->patch_offset_x18_enter);
      for (int i = 1; i <= 5; i++)
        p[i] = 0xd503201f; /* NOP */
    }
  }
  // Return with a direct branch so restoring x16 does not consume a scratch reg.
  if (code->patch_offset_retaddr) {
    uint32_t *ret = (uint32_t *)(dst + code->patch_offset_retaddr);
    ret[0] = return_branch;
    for (unsigned i = 1; i < 5; i++)
      ret[i] = 0xd503201f; /* NOP */
  }

  if (jit_region_plain) {
    if (mprotect((void *)begin, end - begin, PROT_READ | PROT_EXEC))
      return -1;
  } else if (pthread_jit_write_protect_supported_np()) {
    eom_jit_protect(1);
  }
  return 0;
}

struct jit_relay_write {
  uint8_t *destination;
  uint64_t target;
};

static int jit_relay_write_callback(void *context) {
  struct jit_relay_write *write = context;
  if (!write || !write->destination)
    return -1;
  uint32_t ldr_x16 = 0x58000050; /* LDR x16, [pc+8] */
  uint32_t br_x16 = 0xD61F0200;  /* BR x16 */
  memcpy(write->destination, &ldr_x16, sizeof(ldr_x16));
  memcpy(write->destination + 4, &br_x16, sizeof(br_x16));
  memcpy(write->destination + 8, &write->target, sizeof(write->target));
  __builtin___clear_cache((char *)write->destination, (char *)write->destination + 16);
  return 0;
}

// Reserva um slot alinhado na região JIT. Cada SVC recebe o seu próprio slot:
// assim o endereço de retorno (patchado) não é partilhado entre chamadas.
static size_t alloc_jit_slot(size_t length) {
  size_t slot = jit_region_used;
  size_t next = (slot + length + 15) & ~((size_t)15);
  if (next > jit_region_size) {
    fprintf(stderr, "[-] JIT region exhausted (%zu bytes)\n", jit_region_size);
    abort();
  }
  jit_region_used = next;
  return slot;
}

// Adiciona callback à allowlist Hardened Runtime
PTHREAD_JIT_WRITE_ALLOW_CALLBACKS_NP(jit_write_callback, jit_relay_write_callback);

// ============================================================
//  CLONE TRAMPOLINE TEMPORÁRIO
// ============================================================
static void *clone_trampoline(const uint8_t *start, const uint8_t *end, size_t *size) {
  *size = (size_t)(end - start);
  void *tmp = malloc(*size);
  memcpy(tmp, start, *size);
  return tmp;
}

// ============================================================
//  BUILD TRAMPOLINES (JIT-SAFE)
// ============================================================
static void *build_defined_trampoline(void *handler, void *return_addr, void *stack) {
  size_t tramp_size;
  uint8_t *tr =
      clone_trampoline(trampoline_defined_syscall, trampoline_defined_syscall_end, &tramp_size);

  struct jit_code code = {
      .instructions = tr,
      .length = tramp_size,
      .offset = alloc_jit_slot(tramp_size),
      .patch_handler = (uintptr_t)handler,
      .patch_retaddr = (uintptr_t)return_addr,
      .patch_retaddr_arg = (uintptr_t)return_addr,
      .patch_jit_top_fn = (uintptr_t)eom_jit_stack_top_from_guest,
      .patch_fallback_fn = (uintptr_t)eom_guest_tp_fallback,
      .patch_x18_enter = (uintptr_t)eom_x18_guest_enter,
      .patch_offset_retaddr_arg =
          trampoline_defined_syscall_patch_retaddr_arg - trampoline_defined_syscall,
      .patch_offset_jit_top_fn =
          trampoline_defined_syscall_patch_jit_top_fn - trampoline_defined_syscall,
      .patch_offset_fallback_fn =
          trampoline_defined_syscall_patch_fallback_fn - trampoline_defined_syscall,
      .patch_offset_handler =
          trampoline_defined_syscall_patch_point_handler - trampoline_defined_syscall,
      .patch_offset_x18_enter =
          trampoline_defined_syscall_patch_x18_enter - trampoline_defined_syscall,
      .patch_offset_retaddr =
          trampoline_defined_syscall_patch_point_retaddr - trampoline_defined_syscall,
  };

  /* mapeamento RW comum: escrita direta (sem JIT callback do macOS) */
  if (jit_write_callback(&code)) {
    free(tr);
    return NULL; /* caller retries with a fresh near region */
  }
  sys_icache_invalidate((uint8_t *)jit_region + code.offset, tramp_size);
  free(tr);
  return (uint8_t *)jit_region + code.offset;
}

static void *build_undefined_trampoline(void *return_addr, void *stack) {
  size_t tramp_size;
  uint8_t *tr =
      clone_trampoline(trampoline_undefined_syscall, trampoline_undefined_syscall_end, &tramp_size);

  struct jit_code code = {
      .instructions = tr,
      .length = tramp_size,
      .offset = alloc_jit_slot(tramp_size),
      .patch_handler = (uintptr_t)hook_syscall_dispatch,
      .patch_retaddr = (uintptr_t)return_addr,
      .patch_retaddr_arg = (uintptr_t)return_addr,
      .patch_jit_top_fn = (uintptr_t)eom_jit_stack_top,
      .patch_fallback_fn = (uintptr_t)eom_guest_tp_fallback,
      /* The trampoline-exit call is disabled: it deterministically
       * crashes dynamic guests at ld-linux+0x294a4 (root cause open). */
      .patch_x18_enter = 0,
      .patch_offset_retaddr_arg =
          trampoline_undefined_syscall_patch_retaddr_arg - trampoline_undefined_syscall,
      .patch_offset_jit_top_fn =
          trampoline_undefined_syscall_patch_jit_top_fn - trampoline_undefined_syscall,
      .patch_offset_fallback_fn =
          trampoline_undefined_syscall_patch_fallback_fn - trampoline_undefined_syscall,
      .patch_offset_handler =
          trampoline_undefined_syscall_patch_function - trampoline_undefined_syscall,
      .patch_offset_x18_enter =
          trampoline_undefined_syscall_patch_x18_enter - trampoline_undefined_syscall,
      .patch_offset_retaddr =
          trampoline_undefined_syscall_patch_point - trampoline_undefined_syscall,
  };

  /* mapeamento RW comum: escrita direta (sem JIT callback do macOS) */
  if (jit_write_callback(&code)) {
    free(tr);
    return NULL; /* caller retries with a fresh near region */
  }
  sys_icache_invalidate((uint8_t *)jit_region + code.offset, tramp_size);
  free(tr);
  return (uint8_t *)jit_region + code.offset;
}

// ============================================================
//  PATCH B (simples branch ARM64)
// ============================================================
// Quando o trampoline esta a >128MB do site (mmap do Darwin ignora hints
// de endereco com frequencia), escreve-se um relay de 16 bytes numa pagina
// "ilha" alocada perto do site: LDR x16,=alvo; BR x16. Alcance ilimitado.
static uint8_t *g_island;
static size_t g_island_used;
static void *alloc_relay(void *site, void *target) {
  if (!g_island || g_island_used + 16 > 4096) {
    g_island = NULL;
    uintptr_t base = (uintptr_t)site;
    for (int64_t off = 0x10000; off < 0x7000000 && !g_island; off += 0x1000) {
      void *cand = (void *)(base + (uintptr_t)off);
      void *m = mmap(cand, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
      if (m == MAP_FAILED)
        continue;
      int64_t dd = (int64_t)(uintptr_t)m - (int64_t)base;
      if (dd > -0x7f00000 && dd < 0x7f00000)
        g_island = m;
      else
        munmap(m, 4096);
      if (!g_island && off > 0x400000)
        break; /* hints ignorados nao melhoram com distancia */
    }
    if (!g_island) {
      /* ultima tentativa: paginas abaixo do site */
      for (int64_t off = -0x11000; off > -0x7000000 && !g_island; off -= 0x1000) {
        void *cand = (void *)(base + (uintptr_t)off);
        void *m = mmap(cand, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        if (m == MAP_FAILED)
          continue;
        int64_t dd = (int64_t)(uintptr_t)m - (int64_t)base;
        if (dd > -0x7f00000 && dd < 0x7f00000)
          g_island = m;
        else
          munmap(m, 4096);
        if (!g_island && off < -0x401000)
          break;
      }
    }
    if (!g_island) {
      fprintf(stderr, "[-] relay island alloc failed near %p\n", site);
      abort();
    }
    g_island_used = 0;
  } else {
    /* ilha atual pode estar longe deste site: verifica alcance antes */
    int64_t dd = (int64_t)(uintptr_t)g_island - (int64_t)(uintptr_t)site;
    if (dd < -0x7f00000 || dd > 0x7f00000) {
      g_island = NULL;
      return alloc_relay(site, target);
    }
  }
  uint8_t *slot = g_island + g_island_used;
  g_island_used += 16;
  struct jit_relay_write write = {
      .destination = slot,
      .target = (uint64_t)(uintptr_t)target,
  };
  if (pthread_jit_write_with_callback_np(jit_relay_write_callback, &write) != 0) {
    fprintf(stderr, "[-] relay JIT write failed at %p\n", (void *)slot);
    abort();
  }
  return slot;
}

static void patch_to_b(void *from, void *to) {
  uint64_t pc = (uint64_t)from;
  int64_t delta = (int64_t)to - pc;
  void *dst = to;
  if (delta > 0x7ffffff || delta < -0x8000000)
    dst = alloc_relay(from, to);
  delta = (int64_t)(uintptr_t)dst - (int64_t)pc;
  if (delta > 0x7ffffff || delta < -0x8000000) {
    fprintf(stderr, "[-] branch out of range: %p -> %p (delta=%lld)\n", from, dst,
            (long long)delta);
    abort();
  }
  int32_t imm26 = (int32_t)((delta >> 2) & 0x03FFFFFF);
  uint32_t b = 0x14000000 | imm26;
  int jit_write = pthread_jit_write_protect_supported_np();
  if (jit_write)
    eom_jit_protect(0);
  memcpy(from, &b, 4);
  __builtin___clear_cache((char *)from, (char *)from + 4);
  if (jit_write)
    eom_jit_protect(1);
}

// ============================================================
//  SYS CALL TABLE
// ============================================================
int g_runtime_syscalls = 0;
extern int64_t elf_x11_call(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern int64_t elf_gl_regcall(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
/* The GL shim encodes the operation in the syscall number, but the
 * trampoline only passes x0-x5 to the returned function. Keep the pending
 * operation per thread between the lookup and the call. */
static __thread uint32_t g_gl_op;
static int64_t arm64_gl_call(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4,
                             uint64_t a5) {
  return elf_gl_regcall(g_gl_op, a0, a1, a2, a3, a4, a5);
}

/* Per-thread ring of the last syscall entries: recorded in-process (no
 * debugger) so a crash handler can show the state right before a fault. */
#define EOM_SYSCALL_RING_N 64
typedef struct {
  uint64_t nr, pc, x1, x18;
} eom_syscall_ring_entry;
static __thread eom_syscall_ring_entry g_syscall_ring[EOM_SYSCALL_RING_N];
static __thread unsigned g_syscall_ring_pos;
static __thread unsigned g_syscall_ring_count;

static int syscall_ring_on(void) {
  static int v = -1;
  if (v < 0)
    v = getenv("EOM_SYSCALL_RING") != NULL;
  return v;
}
static void syscall_ring_record(int nr) {
  if (!syscall_ring_on())
    return;
  void *fr = eom_cur_frame();
  if (!fr)
    return;
  const uint64_t *f = fr;
  eom_syscall_ring_entry *e = &g_syscall_ring[g_syscall_ring_pos];
  e->nr = (uint64_t)(unsigned)nr;
  e->pc = f[496 / 8] ? f[496 / 8] - 4 : 0; /* svc site from the saved LR */
  e->x1 = f[256 / 8];
  e->x18 = f[400 / 8];
  g_syscall_ring_pos = (g_syscall_ring_pos + 1) % EOM_SYSCALL_RING_N;
  if (g_syscall_ring_count < EOM_SYSCALL_RING_N)
    g_syscall_ring_count++;
}
void eom_syscall_ring_dump(void) {
  if (!g_syscall_ring_count)
    return;
  fprintf(stderr, "[RING] last %u syscalls, oldest first\n", g_syscall_ring_count);
  unsigned start = (g_syscall_ring_pos + EOM_SYSCALL_RING_N - g_syscall_ring_count) % EOM_SYSCALL_RING_N;
  for (unsigned i = 0; i < g_syscall_ring_count; i++) {
    eom_syscall_ring_entry *e = &g_syscall_ring[(start + i) % EOM_SYSCALL_RING_N];
    uintptr_t off = 0;
    const char *mod = e->pc ? eom_module_name(e->pc, &off) : NULL;
    fprintf(stderr, "[RING] nr=%llu %s+%#llx x1=%#llx x18=%#llx\n",
            (unsigned long long)e->nr, mod ? mod : "?", (unsigned long long)off,
            (unsigned long long)e->x1, (unsigned long long)e->x18);
  }
}

void *get_syscall_function(int nr) {
  g_eom_syscalls++;
  syscall_ring_record(nr);
  if (nr >= 0x1001 && nr <= 0x1100) {
    g_gl_op = (uint32_t)(nr - 0x1000);
    return (void *)arm64_gl_call;
  }
  if (nr == 0x2000)
    return (void *)elf_x11_call;
  if (nr == EOM_OPENAL_SYSCALL)
    return (void *)eom_openal_syscall;
  if (nr == EOM_OPENCL_SYSCALL) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[OPENCL-SYSCALL] nr=%d\n", nr);
    return (void *)eom_opencl_syscall;
  }
  if (nr == EOM_VULKAN_SYSCALL)
    return (void *)eom_vulkan_syscall;
  if (nr == EOM_VIDEO_SYSCALL)
    return (void *)eom_video_dispatch;
  if (nr == EOM_VK_SYSCALL) return (void *)eom_vk_dispatch;
  eom_libc_fn libc = eom_libc_hook(nr);
  if (libc)
    return (void *)libc;
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] dispatch pid=%d nr=%d\n", getpid(), nr);
  if (getenv("ELFONMAC_DEBUG")) {
    uintptr_t tp = 0;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
    void *fr = eom_cur_frame();
    uint64_t cs = fr ? (uint64_t)*(void **)((char *)fr + 496) - 4 : 0;
    fprintf(stderr, "[DBG] syscall %d pid=%d tp=%#llx @ %p gv=0x%llx\n", nr, getpid(),
            (unsigned long long)tp, (void *)cs, (unsigned long long)(cs - (uint64_t)guest_bias()));
  }
  switch (nr) {
  /* I/O */
  case 63:
    return hook_read_g;
  case 64:
    return hook_write_g;
  case 67:
    return hook_pread64;
  case 68:
    return hook_pwrite64;
  case 65:
    return hook_readv;
  case 66:
    return hook_writev;
  case 69:
    return hook_preadv;
  case 70:
    return hook_pwritev;
  case 56:
    return hook_openat;
  case 57:
    return hook_close_fd;
  case 61:
    return hook_getdents64;
  case 62:
    return hook_lseek;
  case 25:
    return hook_fcntl_cmd;
  case 29:
    return hook_ioctl;
  case 17:
    return hook_getcwd;
  case 48:
    return hook_faccessat;
  case 49:
    return hook_chdir;
  case 50:
    return hook_fchdir;
  case 51:
    return hook_chroot;
  case 34:
    return hook_mkdirat;
  case 35:
    return hook_unlinkat;
  case 36:
    return hook_symlinkat;
  case 37:
    return hook_linkat;
  case 38:
    return hook_renameat;
  case 52:
    return hook_fchmod;
  case 53:
    return hook_fchmodat;
  case 54:
    return hook_fchownat;
  case 55:
    return hook_fchown;
  case 43:
    return hook_statfs;
  case 44:
    return hook_fstatfs;
  case 78:
    return hook_readlinkat;
  case 79:
    return hook_newfstatat;
  case 80:
    return hook_fstat;
  case 82:
    return hook_fsync;
  case 83:
    return hook_fdatasync;
  case 88:
    return hook_utimensat;
  case 166:
    return hook_umask;
  case 216:
    return hook_mremap;

  /* process */
  case 93:
    return hook_exit;
  case 94:
    return hook_exit_group;
  case 96:
    return hook_set_tid_address;
  case 99:
    return hook_set_robust_list;
  case 100:
    return hook_get_robust_list;
  case 172:
    return hook_getpid;
  case 173:
    return hook_getppid;
  case 174:
    return hook_getuid;
  case 175:
    return hook_geteuid;
  case 176:
    return hook_getgid;
  case 177:
    return hook_getegid;
  case 178:
    return hook_gettid;
  case 32:
    return hook_flock;
  case 143:
    return hook_setregid;
  case 144:
    return hook_setgid;
  case 145:
    return hook_setreuid;
  case 146:
    return hook_setuid;
  case 147:
    return hook_setresuid;
  case 148:
    return hook_getresuid;
  case 149:
    return hook_setresgid;
  case 150:
    return hook_getresgid;
  case 151:
    return hook_setfsuid;
  case 152:
    return hook_setfsgid;
  case 159:
    return hook_setgroups;
  case 156:
    return hook_getsid;
  case 157:
    return hook_setsid;
  case 154:
    return hook_setpgid;
  case 155:
    return hook_getpgid;
  case 160:
    return hook_uname;
  case 158:
    return hook_getgroups;
  case 167:
    return hook_prctl;
  case 129:
    return hook_kill;
  case 130:
    return hook_tkill;
  case 131:
    return hook_tgkill;

  /* signals */
  case 132:
    return hook_sigaltstack;
  case 134:
    return hook_rt_sigaction;
  case 135:
    return hook_rt_sigprocmask;
  case 139:
    return hook_rt_sigreturn;

  /* scheduling */
  case 124:
    return hook_sched_yield;
  case 119:
    return hook_sched_setscheduler;
  case 120:
    return hook_sched_getscheduler;
  case 121:
    return hook_sched_getparam;
  case 125:
    return hook_sched_get_priority_max;
  case 126:
    return hook_sched_get_priority_min;
  case 123:
    return hook_sched_getaffinity;

  /* time / random */
  case 101:
    return hook_nanosleep;
  case 113:
    return hook_clock_gettime;
  case 114:
    return hook_clock_getres;
  case 115:
    return hook_clock_nanosleep;
  case 169:
    return hook_gettimeofday;
  case 278:
    return hook_getrandom;
  case 153:
    return hook_times;
  case 179:
    return hook_sysinfo;
  case 71:
    return hook_sendfile;
  case 165:
    return hook_getrusage;
  case 260:
    return hook_wait4;
  case 90:
    return hook_capget;
  case 91:
    return hook_capset;
  case 141:
    return hook_getpriority;
  case 140:
    return hook_setpriority;
  case 97:
    return hook_unshare;
  case 142:
    return hook_reboot;
  case 161:
    return hook_sethostname;
  case 168:
    return hook_getcpu;
  case 47:
    return hook_fallocate;
  case 33:
    return hook_mknodat;
  case 279:
    return hook_memfd_create;
  case 72:
    return hook_pselect6;
  case 73:
    return hook_ppoll;
  case 133:
    return hook_rt_sigsuspend;
  case 136:
    return hook_rt_sigpending;
  case 221:
    return hook_execve;
  case 220:
    return hook_clone;
  case 198:
    return hook_socket;
  case 199:
    return hook_socketpair;
  case 200:
    return hook_bind;
  case 201:
    return hook_listen;
  case 202:
    return hook_accept;
  case 203:
    return hook_connect;
  case 204:
    return hook_getsockname;
  case 205:
    return hook_getpeername;
  case 206:
    return hook_sendto;
  case 207:
    return hook_recvfrom;
  case 208:
    return hook_setsockopt;
  case 209:
    return hook_getsockopt;
  case 210:
    return hook_shutdown;
  case 211:
    return hook_sendmsg;
  case 212:
    return hook_recvmsg;
  case 269:
    return hook_sendmmsg;

  /* memory */
  case 222:
    return hook_mmap2;
  case 226:
    return hook_mprotect_g;
  case 215:
    return hook_munmap_g;
  case 214:
    return hook_brk_g;
  case 233:
    return hook_madvise;
  case 227:
    return hook_msync;
  case 232:
    return hook_mincore;
  case 261:
    return hook_prlimit64;
  case 163:
    return hook_getrlimit;
  case 164:
    return hook_setrlimit;

  /* other */
  case 98:
    return hook_futex;
  case 102:
    return hook_getitimer;
  case 103:
    return hook_setitimer;
  case 59:
    return hook_pipe2;
  case 23:
    return hook_dup;
  case 24:
    return hook_dup3;
  case 81:
    return hook_sync;
  case 291:
    return hook_statx;

  /* Linux ABI calls without a safe Darwin equivalent: deliberate ENOSYS. */
  case 0: /* io_setup */
    return hook_io_setup;
  case 1: /* io_destroy */
    return hook_io_destroy;
  case 2:
    return hook_io_submit;
  case 3:
    return hook_io_cancel;
  case 4:
    return hook_io_getevents;
  case 5:
    return hook_setxattr;
  case 6:
    return hook_lsetxattr;
  case 7:
    return hook_fsetxattr;
  case 8:
    return hook_getxattr;
  case 9:
    return hook_lgetxattr;
  case 10:
    return hook_fgetxattr;
  case 11:
    return hook_listxattr;
  case 12:
    return hook_llistxattr;
  case 13:
    return hook_flistxattr;
  case 14:
    return hook_removexattr;
  case 15:
    return hook_lremovexattr;
  case 16:
    return hook_fremovexattr;
  case 18: /* lookup_dcookie */
    return hook_syscall_enosys;
  case 19: /* eventfd2 */
    return hook_eventfd2;
  case 20: /* epoll_create1 */
    return hook_epoll_create1;
  case 21: /* epoll_ctl */
    return hook_epoll_ctl;
  case 22: /* epoll_pwait */
    return hook_epoll_pwait;
  case 26:
    return hook_inotify_init1;
  case 27:
    return hook_inotify_add_watch;
  case 28:
    return hook_inotify_rm_watch;
  case 30: /* ioprio_set */
    return hook_ioprio_set;
  case 31: /* ioprio_get */
    return hook_ioprio_get;
  case 39:
    return hook_eperm;
  case 40:
    return hook_eperm;
  case 41: /* pivot_root */
    return hook_syscall_enosys;
  case 42: /* nfsservctl */
    return hook_syscall_enosys;
  case 45:
    return hook_truncate;
  case 46:
    return hook_ftruncate;
  case 58:
    return hook_vhangup;
  case 60: /* quotactl */
    return hook_syscall_enosys;
  case 74:
    return hook_signalfd4;
  case 75:
    return hook_vmsplice;
  case 76:
    return hook_splice;
  case 77:
    return hook_tee;
  case 84:
    return hook_sync_file_range;
  case 85:
    return hook_timerfd_create;
  case 86:
    return hook_timerfd_settime;
  case 87:
    return hook_timerfd_gettime;
  case 89:
    return hook_eperm;
  case 92: /* personality */
    return hook_personality;
  case 95:
    return hook_waitid;
  case 104:
    return hook_eperm;
  case 105:
    return hook_eperm;
  case 106:
    return hook_eperm;
  case 107: /* timer_create */
    return hook_syscall_enosys;
  case 108: /* timer_gettime */
    return hook_syscall_enosys;
  case 109: /* timer_getoverrun */
    return hook_syscall_enosys;
  case 110: /* timer_settime */
    return hook_syscall_enosys;
  case 111: /* timer_delete */
    return hook_syscall_enosys;
  case 112:
    return hook_eperm;
  case 116: /* syslog */
    return hook_syscall_enosys;
  case 117:
    return hook_ptrace;
  case 118:
    return hook_sched_setparam;
  case 122:
    return hook_noop;
  case 127:
    return hook_sched_rr_get_interval;
  case 128:
    return hook_restart_syscall;
  case 137:
    return hook_rt_sigtimedwait;
  case 138:
    return hook_rt_sigqueueinfo;
  case 162:
    return hook_noop;
  case 170:
    return hook_eperm;
  case 171: /* adjtimex */
    return hook_syscall_enosys;
  case 180:
    return hook_mq_open;
  case 181:
    return hook_mq_unlink;
  case 182:
    return hook_mq_timedsend;
  case 183:
    return hook_mq_timedreceive;
  case 184:
    return hook_mq_notify;
  case 185:
    return hook_mq_getsetattr;
  case 186:
    return hook_msgget;
  case 187:
    return hook_msgctl;
  case 188:
    return hook_msgrcv;
  case 189:
    return hook_msgsnd;
  case 190:
    return hook_semget;
  case 191:
    return hook_semctl;
  case 192:
    return hook_semtimedop;
  case 193:
    return hook_semop;
  case 194:
    return hook_shmget;
  case 195:
    return hook_shmctl;
  case 196:
    return hook_shmat;
  case 197:
    return hook_shmdt;
  case 213: /* readahead */
    return hook_readahead;
  case 217:
    return hook_add_key;
  case 218:
    return hook_request_key;
  case 219:
    return hook_keyctl;
  case 223:
    return hook_fadvise64;
  case 224:
    return hook_eperm;
  case 225:
    return hook_eperm;
  case 228:
    return hook_mlock;
  case 229:
    return hook_munlock;
  case 230:
    return hook_mlockall;
  case 231:
    return hook_munlockall;
  case 234:
    return hook_remap_file_pages;
  case 235:
    return hook_mbind;
  case 236:
    return hook_get_mempolicy;
  case 237:
    return hook_set_mempolicy;
  case 238:
    return hook_noop;
  case 239: /* move_pages */
    return hook_syscall_enosys;
  case 240:
    return hook_rt_tgsigqueueinfo;
  case 241:
    return hook_perf_event_open;
  case 242:
    return hook_accept4;
  case 243:
    return hook_recvmmsg;
  case 262: /* fanotify_init */
    return hook_syscall_enosys;
  case 263: /* fanotify_mark */
    return hook_syscall_enosys;
  case 264:
    return hook_name_to_handle_at;
  case 265:
    return hook_open_by_handle_at;
  case 266: /* clock_adjtime */
    return hook_syscall_enosys;
  case 267:
    return hook_syncfs;
  case 268: /* setns */
    return hook_syscall_enosys;
  case 270:
    return hook_process_vm_readv;
  case 271:
    return hook_process_vm_writev;
  case 272:
    return hook_kcmp;
  case 273:
    return hook_eperm;
  case 274:
    return hook_sched_setattr;
  case 275:
    return hook_sched_getattr;
  case 276:
    return hook_renameat2;
  case 277:
    return hook_seccomp;
  case 280:
    return hook_bpf;
  case 281:
    return hook_execveat;
  case 282: /* userfaultfd */
    return hook_syscall_enosys;
  case 283:
    return hook_membarrier;
  case 284:
    return hook_mlock2;
  case 285:
    return hook_copy_file_range;
  case 286:
    return hook_preadv2;
  case 287:
    return hook_pwritev2;
  case 288:
    return hook_pkey_mprotect;
  case 289:
    return hook_pkey_alloc;
  case 290:
    return hook_pkey_free;
  case 292:
    return hook_io_pgetevents;
  case 293:
    return hook_rseq;
  case 294: /* kexec_file_load */
    return hook_syscall_enosys;
  case 424:
    return hook_pidfd_send_signal;
  case 425:
    return hook_io_uring_setup;
  case 426:
    return hook_io_uring_enter;
  case 427:
    return hook_io_uring_register;
  case 428: /* open_tree */
    return hook_syscall_enosys;
  case 429: /* move_mount */
    return hook_syscall_enosys;
  case 430: /* fsopen */
    return hook_syscall_enosys;
  case 431: /* fsconfig */
    return hook_syscall_enosys;
  case 432: /* fsmount */
    return hook_syscall_enosys;
  case 433: /* fspick */
    return hook_syscall_enosys;
  case 434:
    return hook_pidfd_open;
  case 435:
    return hook_clone3;
  case 436:
    return hook_close_range;
  case 437:
    return hook_openat2;
  case 438:
    return hook_pidfd_getfd;
  case 439:
    return hook_faccessat2;
  case 440:
    return hook_process_madvise;
  case 441: /* epoll_pwait2 */
    return hook_epoll_pwait2;
  case 442: /* mount_setattr */
    return hook_syscall_enosys;
  case 443: /* quotactl_fd */
    return hook_syscall_enosys;
  case 444: /* landlock_create_ruleset */
    return hook_syscall_enosys;
  case 445: /* landlock_add_rule */
    return hook_syscall_enosys;
  case 446: /* landlock_restrict_self */
    return hook_syscall_enosys;
  case 448: /* process_mrelease */
    return hook_syscall_enosys;
  case 449:
    return hook_futex_waitv;
  case 450:
    return hook_noop;
  case 451:
    return hook_cachestat;
  case 452:
    return hook_fchmodat2;
  case 453: /* map_shadow_stack */
    return hook_syscall_enosys;
  case 454:
    return hook_futex_wake;
  case 455:
    return hook_futex_wait;
  case 456:
    return hook_futex_requeue;
  case 457: /* statmount */
    return hook_syscall_enosys;
  case 458: /* listmount */
    return hook_syscall_enosys;
  case 459: /* lsm_get_self_attr */
    return hook_syscall_enosys;
  case 460: /* lsm_set_self_attr */
    return hook_syscall_enosys;
  case 461: /* lsm_list_modules */
    return hook_syscall_enosys;
  case 462:
    return hook_mseal;
  case 463: /* setxattrat */
    return hook_syscall_enosys;
  case 464: /* getxattrat */
    return hook_syscall_enosys;
  case 465: /* listxattrat */
    return hook_syscall_enosys;
  case 466: /* removexattrat */
    return hook_syscall_enosys;
  case 467: /* open_tree_attr */
    return hook_syscall_enosys;
  case 468: /* file_getattr */
    return hook_syscall_enosys;
  case 469: /* file_setattr */
    return hook_syscall_enosys;
  case 470: /* listns */
    return hook_syscall_enosys;
  case 471:
    return hook_noop;
  case 472: /* fchroot */
    return hook_syscall_enosys;
  default:
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DBG] syscall %d -> ENOSYS\n", nr);
    /*
     * Resolve newer/unimplemented Linux ABI calls explicitly to ENOSYS.
     * The guest receives the same Linux error as it would on a kernel that
     * does not implement the syscall, without relying on a null handler.
     */
    return hook_syscall_enosys;
  }
}

// ============================================================
//  SCAN + HOOK
// ============================================================
/* Intervalos de codigo (SHF_EXECINSTR) do modulo corrente: o scan de svc
 * so patcheia dentro deles, para nunca corromper dados que coincidam com a
 * codificacao de svc (constantes, tabelas, strings). */
#define MAX_EXEC_RANGES 512
static struct {
  uint64_t addr, size;
} exec_ranges[MAX_EXEC_RANGES];
static int n_exec_ranges;

void arch_add_exec_range(uint64_t addr, size_t size) {
  if (n_exec_ranges < MAX_EXEC_RANGES) {
    exec_ranges[n_exec_ranges].addr = addr;
    exec_ranges[n_exec_ranges].size = size;
    n_exec_ranges++;
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[EXEC-RANGE] tid=%p add %#llx+%#zx n=%d\n", (void *)pthread_self(),
              (unsigned long long)addr, size, n_exec_ranges);
  }
}

void arch_reset_exec_ranges(void) {
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[EXEC-RANGE] tid=%p reset (n=%d)\n", (void *)pthread_self(), n_exec_ranges);
  n_exec_ranges = 0;
}

static int is_exec_addr(uint64_t vaddr) {
  if (!n_exec_ranges)
    return 1; /* sem informacao: comportamento antigo */
  for (int i = 0; i < n_exec_ranges; i++)
    if (vaddr >= exec_ranges[i].addr && vaddr < exec_ranges[i].addr + exec_ranges[i].size)
      return 1;
  return 0;
}

int arch_is_exec_addr(uint64_t vaddr) { return is_exec_addr(vaddr); }

/* Regioes JIT proximas custam 4MB cada e o total tem teto: reusa a
 * mesma regiao para sites dentro do alcance em vez de alocar outra a
 * cada patch de modulo (o jit_region e restaurado ao fim do patch). */
#define EOM_NEAR_MAX 256
/* Cada trampoline tem ~0x264 bytes; 1MB por regiao proxima da ~4000 slots
 * e multiplica por 4 o numero de regioes dentro do teto de 64MB. */
#define EOM_NEAR_REGION_SIZE (1ULL << 20)
static struct {
  void *region;
  size_t size, used;
  int plain;
} near_pool[EOM_NEAR_MAX];
static int near_pool_n = -1;
/* Set while patching one module: its first pool allocation is dedicated to
 * that module so images at distant addresses do not compete for pools. */
static int near_force_new;
/* Reentrada de exec em processo: a regiao JIT da imagem anterior nao serve
 * para a nova (o loader ja reservou jit_region_external perto dela). */
void arch_reset_jit_region(void) {
  jit_region = NULL;
  jit_region_size = 0;
  jit_region_used = 0;
  jit_region_plain = 0;
  jit_total_bytes = 0;
  near_pool_n = -1;
  near_force_new = 0;
  g_arena_carve = 0;
  pool_count = 0;
}
/* Per-module trampoline region reserved adjacent to the image being patched. */
static void *module_jit_region;
static size_t module_jit_size;
void arch_set_module_jit(void *region, size_t size) {
  module_jit_region = region;
  module_jit_size = size;
}

static int near_pool_get(uintptr_t site, size_t need, int *plain, int force_new) {
  for (int i = 0; i <= near_pool_n; i++) {
    if (force_new || near_force_new)
      break;
    int64_t d = (int64_t)site - (int64_t)(uintptr_t)near_pool[i].region;
    if (d > -0x7e00000 && d < 0x7e00000 && near_pool[i].size - near_pool[i].used >= need) {
      *plain = near_pool[i].plain;
      return i;
    }
  }
  if (near_pool_n + 1 >= EOM_NEAR_MAX)
    return -1;
  int p = 0;
  void *m = NULL;
  size_t got = 0;
  /* A full region is 1 MiB but a trampoline is a few hundred bytes: shrink
   * the reservation until the address space accepts one. */
  static const size_t tries[] = {EOM_NEAR_REGION_SIZE, 256 * 1024, 64 * 1024,
                                 16 * 1024, 8 * 1024, 4 * 1024};
  for (size_t t = 0; t < sizeof(tries) / sizeof(tries[0]) && !m; t++) {
    if (tries[t] < need)
      continue;
    m = allocate_near_jit(site, tries[t], &p);
    got = tries[t];
  }
  if (!m)
    return -1;
  near_pool[++near_pool_n] = (typeof(near_pool[0])){m, got, 0, p};
  near_force_new = 0;
  *plain = p;
  return near_pool_n;
}

/* TPIDR_EL0 is not stable across Darwin kernel entries. Key the guest
 * shadow by the opaque host thread identity, never by a TLS offset. */
typedef struct {
  uintptr_t id, tp, x18, reserved;
} guest_tp_slot;
static guest_tp_slot guest_tp_slots[1025];
/* Base address of the TP shadow table (diagnostics). */
uintptr_t eom_tp_slots_base(void) { return (uintptr_t)guest_tp_slots; }
/* True when [lo,hi) overlaps any JIT pool. Diagnostics only. */
int eom_jit_owns_range(uintptr_t lo, uintptr_t hi) {
  if (jit_region && lo < (uintptr_t)jit_region + jit_region_size &&
      hi > (uintptr_t)jit_region)
    return 1;
  if (jit_region_external && lo < (uintptr_t)jit_region_external + jit_region_external_size &&
      hi > (uintptr_t)jit_region_external)
    return 1;
  for (int i = 0; i <= near_pool_n; i++) {
    uintptr_t a = (uintptr_t)near_pool[i].region;
    if (lo < a + near_pool[i].size && hi > a)
      return 1;
  }
  return 0;
}
/* Installed into virtual_memory.c so guest mappings that would replace JIT
 * pages are reported. */
int (*eom_jit_range_check)(uintptr_t, uintptr_t);
/* Dump the JIT pool layout and where @addr falls. Diagnostics only. */
void eom_jit_pool_dump(uintptr_t addr) {
  extern const char *eom_module_name(uintptr_t, uintptr_t *);
  uintptr_t off = 0;
  const char *mod = eom_module_name(addr, &off);
  fprintf(stderr, "[SCAN] jit cur=%p+%zu ext=%p+%zu near_n=%d plain=%d ext_plain=%d\n",
          jit_region, jit_region_size, jit_region_external,
          jit_region_external_size, near_pool_n, jit_region_plain,
          jit_region_external_plain);
  fprintf(stderr, "[SCAN] addr=%#lx in module %s+%#lx\n", (unsigned long)addr,
          mod ? mod : "?", (unsigned long)off);
  for (int i = 0; i <= near_pool_n; i++) {
    uintptr_t lo = (uintptr_t)near_pool[i].region;
    uintptr_t hi = lo + near_pool[i].size;
    uintptr_t moff = 0;
    const char *mn = eom_module_name(lo, &moff);
    fprintf(stderr,
            "[SCAN] near[%d]=%#lx-%#lx used=%zu contains=%d start_mod=%s+%#lx\n",
            i, (unsigned long)lo, (unsigned long)hi, near_pool[i].used,
            addr >= lo && addr < hi, mn ? mn : "?", (unsigned long)moff);
  }
}
uintptr_t eom_shadow_tp(uint64_t *last_msr_lr) {
  uintptr_t id;
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(id));
  for (size_t i = 0; i < 1025; i++)
    if (guest_tp_slots[i].id == id) {
      if (last_msr_lr)
        *last_msr_lr = guest_tp_slots[i].reserved;
      return guest_tp_slots[i].tp;
    }
  if (last_msr_lr)
    *last_msr_lr = 0;
  return 0;
}

/* Guest x18 shadow of the calling thread, for fault recovery. */
uintptr_t eom_shadow_x18(void) {
  uintptr_t id;
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(id));
  for (size_t i = 0; i < 1025; i++)
    if (guest_tp_slots[i].id == id)
      return guest_tp_slots[i].x18;
  return 0;
}

/* Release the slot of an exiting thread: the table is fixed-size and
 * Chromium creates far more threads than it has slots, so without reuse a
 * shadow lookup on a new thread would never find an entry. */
void arch_unregister_tp(void) {
  uintptr_t id;
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(id));
  for (size_t i = 0; i < 1024; i++)
    if (guest_tp_slots[i].id == id) {
      guest_tp_slots[i].tp = 0;
      guest_tp_slots[i].x18 = 0;
      guest_tp_slots[i].reserved = 0;
      __atomic_store_n(&guest_tp_slots[i].id, 0, __ATOMIC_RELEASE);
      return;
    }
}

/* Opt-in: hand x18 to the guest through Apple's per-thread custom ABI.
 * The probe validated that the OS then preserves x18 across scheduling. */
void eom_x18_custom_enable(int enable) {
#ifdef EOM_HAS_CUSTOM_X18
  if (os_custom_x18_abi_enabled() == (bool)enable)
    return;
  os_set_custom_x18_abi_enabled((bool)enable);
#else
  (void)enable;
#endif
}
int eom_x18_custom_supported(void) {
#ifdef EOM_HAS_CUSTOM_X18
  return 1;
#else
  return 0;
#endif
}

void arch_register_tp(uintptr_t tp) {
  uintptr_t id;
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(id));
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[TP] register tpidrro=%#llx tp=%#llx\n", (unsigned long long)id,
            (unsigned long long)tp);
  for (size_t i = 0; i < 1025; i++) {
    uintptr_t empty = 0;
    if (__atomic_compare_exchange_n(&guest_tp_slots[i].id, &empty, id, 0, __ATOMIC_RELAXED,
                                    __ATOMIC_RELAXED) ||
        empty == id) {
      guest_tp_slots[i].tp = tp;
      guest_tp_slots[i].x18 = 0;
      return;
    }
  }
  /* Table full (leaked entries from threads that exited): recycle one.
   * The shadow walk then always finds an entry for the current thread. */
  static unsigned evict;
  unsigned i = __atomic_fetch_add(&evict, 1, __ATOMIC_RELAXED) % 1025;
  __atomic_store_n(&guest_tp_slots[i].id, id, __ATOMIC_RELEASE);
  guest_tp_slots[i].tp = tp;
  guest_tp_slots[i].x18 = 0;
  guest_tp_slots[i].reserved = 0;
}

/* Release the calling thread's shadow slot (thread exit). */
void eom_unregister_tp(void) {
  uintptr_t id;
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(id));
  for (size_t i = 0; i < 1025; i++)
    if (__atomic_load_n(&guest_tp_slots[i].id, __ATOMIC_ACQUIRE) == id) {
      guest_tp_slots[i].tp = 0;
      guest_tp_slots[i].x18 = 0;
      guest_tp_slots[i].reserved = 0;
      __atomic_store_n(&guest_tp_slots[i].id, 0, __ATOMIC_RELEASE);
      return;
    }
}

/* TP MRS/MSR sites that are out of branch range of every JIT pool: replace
 * the instruction with BRK and emulate it from the SIGTRAP handler. The BRK
 * immediate indexes this table, so dispatch needs no search. */
#define EOM_BRK_TRAP_BASE 0xE000u
#define EOM_BRK_TRAP_MAX 4096
typedef struct {
  uintptr_t site;
  uint32_t rt;
  uint32_t read;
} tp_trap_entry;
static tp_trap_entry tp_traps[EOM_BRK_TRAP_MAX];
static unsigned tp_trap_count;

static void tp_trap_install(uint8_t *site, uint32_t ins) {
  unsigned idx = __atomic_load_n(&tp_trap_count, __ATOMIC_RELAXED);
  if (idx >= EOM_BRK_TRAP_MAX) {
    fprintf(stderr, "[-] TP trap table full at %p\n", (void *)site);
    abort();
  }
  tp_traps[idx].site = (uintptr_t)site;
  tp_traps[idx].rt = ins & 31;
  tp_traps[idx].read = (ins >> 21) & 1;
  __atomic_store_n(&tp_trap_count, idx + 1, __ATOMIC_RELEASE);
  uint32_t brk = 0xd4200000u | ((EOM_BRK_TRAP_BASE + idx) & 0xffff) << 5;
  int jit_write = pthread_jit_write_protect_supported_np();
  if (jit_write)
    eom_jit_protect(0);
  memcpy(site, &brk, 4);
  __builtin___clear_cache((char *)site, (char *)site + 4);
  if (jit_write)
    eom_jit_protect(1);
}

static guest_tp_slot *tp_slot_for_thread(int create, uintptr_t init) {
  uintptr_t id;
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(id));
  for (size_t i = 0; i < 1025; i++)
    if (guest_tp_slots[i].id == id)
      return &guest_tp_slots[i];
  if (!create)
    return NULL;
  for (size_t i = 0; i < 1024; i++) {
    uintptr_t empty = 0;
    if (__atomic_compare_exchange_n(&guest_tp_slots[i].id, &empty, id, 0, __ATOMIC_RELAXED,
                                    __ATOMIC_RELAXED) ||
        empty == id) {
      guest_tp_slots[i].tp = init;
      guest_tp_slots[i].x18 = 0;
      guest_tp_slots[i].reserved = 0;
      return &guest_tp_slots[i];
    }
  }
  return NULL;
}

/* Restore the x18 shadow after a signal handler: trampolines in the handler
 * update the slot, but Linux semantics restore the interrupted registers. */
void eom_shadow_x18_set(uintptr_t v) {
  guest_tp_slot *s = tp_slot_for_thread(0, 0);
  if (s)
    s->x18 = v;
}

/* Called from the crash handler for SIGTRAP. Returns 1 when the trap was one
 * of ours (and the ucontext has been advanced past it). */
int eom_arm64_tp_trap(uint64_t pc, void *ctx) {
  ucontext_t *uc = ctx;
  uint32_t ins = 0;
  memcpy(&ins, (const void *)(uintptr_t)pc, sizeof(ins));
  if ((ins & 0xffe0001f) != 0xd4200000)
    return 0;
  unsigned imm = (ins >> 5) & 0xffff;
  if (imm < EOM_BRK_TRAP_BASE)
    return 0;
  unsigned idx = imm - EOM_BRK_TRAP_BASE;
  if (idx >= __atomic_load_n(&tp_trap_count, __ATOMIC_ACQUIRE))
    return 0;
  tp_trap_entry *e = &tp_traps[idx];
  if (e->site != pc)
    return 0;
  unsigned rt = e->rt;
  uint64_t *reg = NULL;
  if (rt < 29)
    reg = (uint64_t *)&uc->uc_mcontext->__ss.__x[rt];
  else if (rt == 29)
    reg = (uint64_t *)&uc->uc_mcontext->__ss.__fp;
  else if (rt == 30)
    reg = (uint64_t *)&uc->uc_mcontext->__ss.__lr;
  guest_tp_slot *slot = tp_slot_for_thread(!e->read, 0);
  if (!slot)
    return 0;
  if (e->read) {
    uint64_t v = slot->tp;
    if (rt == 18) {
      /* x18 is shadowed: the slot is authoritative for patched code. */
      uc->uc_mcontext->__ss.__x[18] = v;
      slot->x18 = v;
    } else if (reg)
      *reg = v;
  } else {
    uint64_t v = rt == 31 ? 0 : (rt == 18 ? slot->x18 : (reg ? *reg : 0));
    slot->tp = v;
    slot->reserved = (uintptr_t)uc->uc_mcontext->__ss.__lr;
  }
  uc->uc_mcontext->__ss.__pc = pc + 4;
  return 1;
}

/* Return the bit positions of integer operands, excluding immediates,
 * vector registers and PC-relative forms. */
static unsigned x18_fields(uint32_t w) {
  const unsigned d = 1, n = 1 << 5, m = 1 << 16, t = 1 << 10;
  if ((w & 0x3a000000) == 0x38000000)
    return n | ((w & (1 << 26)) ? 0 : d) | ((w & 0x01200c00) == 0x00200800 ? m : 0);
  if ((w & 0x3a000000) == 0x28000000)
    return n | ((w & (1 << 26)) ? 0 : d | t);
  if ((w & 0x1f000000) == 0x10000000 || (w & 0x1f800000) == 0x12800000 ||
      (w & 0x7c000000) == 0x34000000)
    return d;
  if ((w & 0x1f800000) == 0x11000000 || (w & 0x1f800000) == 0x12000000 ||
      (w & 0x1f800000) == 0x13000000 || (w & 0x7fe00000) == 0x5ac00000)
    return d | n;
  if ((w & 0x1e000000) == 0x0a000000 || (w & 0x1f800000) == 0x13800000 ||
      (w & 0x7fe00000) == 0x1ac00000 || (w & 0x3fe00000) == 0x1a800000 ||
      (w & 0x1fe00000) == 0x1a000000)
    return d | n | m;
  if ((w & 0x1f000000) == 0x1b000000)
    return d | n | m | t;
  if ((w & 0x3fe00000) == 0x3a400000)
    return n | ((w & 0x800) ? 0 : m);
  return 0;
}

static uint32_t branch_word(uintptr_t src, uintptr_t dst) {
  intptr_t delta = dst - src;
  if ((delta & 3) || delta < -0x8000000 || delta >= 0x8000000)
    abort();
  return 0x14000000 | ((delta >> 2) & 0x03ffffff);
}

/* Every GPR the instruction touches, not just the x18 operand slots: the
 * trampoline rewrites x18 into a scratch register, which must not be an
 * unrelated operand (e.g. the base register of ldr x18,[x11]). */
static unsigned insn_gpr_mask(uint32_t ins) {
  static csh h;
  static int tried;
  if (!tried) {
    tried = 1;
    if (cs_open(CS_ARCH_ARM64, CS_MODE_ARM, &h) != CS_ERR_OK)
      h = 0;
    else
      cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
  }
  if (!h)
    return 0;
  const uint8_t *p = (const uint8_t *)&ins;
  size_t len = 4;
  uint64_t addr = 0;
  cs_insn *ci = NULL;
  size_t n = cs_disasm(h, p, len, addr, 1, &ci);
  if (!n)
    return 0;
  cs_regs rr, ww;
  uint8_t nr = 0, nw = 0;
  unsigned mask = 0;
  if (!cs_regs_access(h, ci, rr, &nr, ww, &nw)) {
    for (unsigned i = 0; i < nr + nw; i++) {
      unsigned r = i < nr ? rr[i] : ww[i - nr];
      if (r >= ARM64_REG_W0 && r <= ARM64_REG_W30)
        mask |= 1u << (r - ARM64_REG_W0);
      else if (r >= ARM64_REG_X0 && r <= ARM64_REG_X28)
        mask |= 1u << (r - ARM64_REG_X0);
      else if (r == ARM64_REG_X29)
        mask |= 1u << 29;
      else if (r == ARM64_REG_X30)
        mask |= 1u << 30;
    }
  }
  cs_free(ci, n);
  return mask;
}

static void *shadow_trampoline(uint32_t ins, uintptr_t resume, unsigned fields) {
  unsigned rt = ins & 31, used = 1u << rt;
  for (unsigned bits = fields; bits; bits &= bits - 1)
    used |= 1u << ((ins >> __builtin_ctz(bits)) & 31);
  used |= insn_gpr_mask(ins);
  unsigned pool = 0x1fe00; /* x9..x16 */
  if (__builtin_popcount(~used & pool) < 3)
    pool = 0x3fffe; /* x0..x17: still saved/restored, just wider */
  unsigned a = __builtin_ctz(~used & pool);
  unsigned b = __builtin_ctz(~(used | (1u << a)) & pool);
  unsigned c = __builtin_ctz(~(used | (1u << a) | (1u << b)) & pool);
  int read_tp = !!(ins & 0x200000);
  uint32_t words[22] = {
      0xa9be03e0 | b << 10 | a,          /* stp a,b,[sp,#-32]! */
      0xf9000be0 | c,                    /* str c,[sp,#16] */
      0xd53bd060 | a,                    /* mrs a,tpidrro_el0 */
      0x580001e0 | b,                    /* ldr b, literal @18 */
      0xf8420400 | b << 5 | c,           /* ldr c,[b],#32 */
      0xca000000 | a << 16 | c << 5 | c, /* eor c,c,a */
      0xb5ffffc0 | c,                    /* cbnz c, -2 */
      (read_tp ? 0xf85e8000 : 0xf81e8000) | b << 5 | rt,
      0xd503201f,
      0xd503201f,
      0xd503201f,
      0xf9400be0 | c,
      0xa8c203e0 | b << 10 | a,
  };
  uintptr_t dst = (uintptr_t)jit_region + jit_region_used;
  if (!fields) {
    /* Bounded walk over guest_tp_slots: an unregistered thread must not run
     * past the table (32-byte entries, 1025 slots). e is the counter, so it
     * is saved at [sp+24] and restored with c by one ldp. */
    unsigned emask = ~(used | (1u << a) | (1u << b) | (1u << c));
    unsigned epool = 0x1fe00;
    if (!(emask & epool))
      epool = 0x3fffe;
    unsigned e = __builtin_ctz(emask & epool);
    uint32_t bounded[22] = {
        0xa9be03e0 | b << 10 | a,          /* stp a,b,[sp,#-32]! */
        0xf9000be0 | c,                    /* str c,[sp,#16] */
        0xf9000fe0 | e,                    /* 2: str e,[sp,#24] */
        0xd53bd060 | a,                    /* mrs a,tpidrro_el0 */
        0x580001c0 | b,                    /* ldr b, literal @18 */
        0xd2808020 | e,                    /* movz e,#0x401 */
        0xf8420400 | b << 5 | c,           /* 6: ldr c,[b],#32 */
        0xca000000 | a << 16 | c << 5 | c, /* eor c,c,a */
        0xb40000a0 | c,                    /* 8: cbz c, 13f */
        0xd1000400 | e << 5 | e,            /* 9: sub e,e,#1; preserve NZCV */
        0xb5ffff80 | e,                    /* 10: cbnz e, 6b */
        0xd2800000 | rt,                   /* 11: movz rt,#0 (not found) */
        0x14000003,                        /* 12: b 15f */
        (read_tp ? 0xf85e8000 : 0xf81e8000) | b << 5 | rt, /* 13: match */
        0xd503201f,                        /* 14 */
        0xa94103e0 | e << 10 | c,          /* 15: ldp c,e,[sp,#16] */
        0xa8c203e0 | b << 10 | a,          /* 16: ldp a,b,[sp],#32 */
        0, 0, 0, 0, 0};
    if (!read_tp)
      bounded[14] = 0xf81f8000u | b << 5 | 30u; /* stur x30,[slot+24] */
    if (read_tp && rt == 18) {
      /* mrs x18,tpidr_el0: keep the x18 shadow coherent with TP. */
      bounded[13] = 0xf85e8000 | b << 5 | c; /* ldr c,[slot+8] tp */
      bounded[14] = 0xf81f0000 | b << 5 | c; /* stur c,[slot+16] x18 */
    }
    bounded[17] = branch_word(dst + 68, resume);
    uintptr_t slots_bounded = (uintptr_t)guest_tp_slots;
    memcpy(bounded + 18, &slots_bounded, sizeof(slots_bounded));
    const size_t blen = 20 * sizeof(uint32_t);
    struct jit_code code_bounded = {
        .instructions = bounded, .length = blen, .offset = jit_region_used};
    if (jit_write_callback(&code_bounded))
      abort();
    sys_icache_invalidate((void *)dst, blen);
    jit_region_used += blen;
    return (void *)dst;
  }
  /* ADR/ADRP are PC-relative: they must run in the template that recomputes
   * the target from the original site, not in the bounded walk. */
  if (fields && (ins & 0x7c000000) != 0x34000000 &&
      (ins & 0x1f000000) != 0x10000000) {
    /* Same bounded walk as above, but the original instruction uses x18:
     * reorder the loop so the raw id is checked for zero before hashing.
     * Branch-form instructions keep the original layout below. */
    uint32_t op = ins;
    for (unsigned bits = fields; bits; bits &= bits - 1) {
      unsigned sh = __builtin_ctz(bits);
      if (((ins >> sh) & 31) == 18)
        op ^= (c ^ 18) << sh;
    }
    /* Spare register saved alongside c (not otherwise touched). */
    unsigned emask = ~(used | (1u << a) | (1u << b) | (1u << c));
    unsigned epool = 0x1fe00;
    if (!(emask & epool))
      epool = 0x3fffe;
    unsigned e = __builtin_ctz(emask & epool);
    /* Slots base via adrp+add. The JIT pool can be more than 4 GiB from the
     * slots, so callers fall back to the literal template when adrp cannot
     * encode the page delta. */
    uintptr_t sl = (uintptr_t)guest_tp_slots;
    uintptr_t apc = dst + 16;
    int64_t apages = ((int64_t)(sl & ~(uintptr_t)0xfff) - (int64_t)(apc & ~(uintptr_t)0xfff)) >> 12;
    int spfix = ((ins >> 5) & 31) == 31 && (fields & 32) &&
                ((ins & 0x0a000000) == 0x08000000 || (ins & 0x1f800000) == 0x11000000 ||
                 (ins & 0x1fe00000) == 0x0b200000);
    if (apages < -(INT64_C(1) << 20) || apages >= (INT64_C(1) << 20)) {
      /* adrp cannot encode this page delta (JIT pool and slots more than
       * 4 GiB apart): same trampoline with the slots address in a literal. */
      uint32_t lit[22] = {
          0xa9be03e0 | b << 10 | a, 0xf9000be0 | c, 0xf9000fe0 | e, 0xd53bd060 | a,
          0x58000200 | b, 0xd2808020 | e, 0xf8420400 | b << 5 | c,
          0xca000000 | a << 16 | c << 5 | c, 0xb4000060 | c,
          0xd1000400 | e << 5 | e, 0xb5ffff80 | e, 0xf85f0000 | b << 5 | c, 0xd503201f,
          op, 0xf81f0000 | b << 5 | c, 0xaa0003f2 | c << 16,
          0xa94103e0 | e << 10 | c, 0xa8c203e0 | b << 10 | a, 0, 0, 0, 0};
      if (spfix) {
        lit[12] = 0x910083e0 | a;
        lit[13] = op ^ ((31 ^ a) << 5);
      }
      lit[18] = branch_word(dst + 72, resume);
      uintptr_t s2 = sl;
      memcpy(lit + 20, &s2, sizeof(s2));
      struct jit_code lc = {
          .instructions = lit, .length = 22 * sizeof(uint32_t), .offset = jit_region_used};
      if (jit_write_callback(&lc))
        abort();
      sys_icache_invalidate((void *)dst, 22 * sizeof(uint32_t));
      jit_region_used += 22 * sizeof(uint32_t);
      return (void *)dst;
    }
    uint32_t adrp = 0x90000000 | ((uint32_t)(apages & 3) << 29) |
                    (((uint32_t)(apages >> 2) & 0x7ffff) << 5) | b;
    uint32_t adrl = 0x91000000 | ((uint32_t)(sl & 0xfff) << 10) | (b << 5) | b;
    uint32_t bounded[22] = {
        0xa9be03e0 | b << 10 | a,          /* stp a,b,[sp,#-32]! */
        0xf9000be0 | c,                    /* str c,[sp,#16] */
        0xf9000fe0 | e,                    /* 2: str e,[sp,#24] */
        0xd53bd060 | a,                    /* mrs a,tpidrro_el0 */
        adrp,                              /* 4: adrp b, slots page */
        adrl,                              /* 5: add b, b, #slot offset */
        0xd2808020 | e,                    /* 6: movz e,#0x401 */
        0xf8420400 | b << 5 | c,           /* 7: ldr c,[b],#32 */
        0xca000000 | a << 16 | c << 5 | c, /* eor c,c,a */
        0xb4000060 | c,                    /* 9: cbz c, 12f (match) */
        0xd1000400 | e << 5 | e,            /* 10: sub e,e,#1; preserve NZCV */
        0xb5ffff80 | e,                    /* 11: cbnz e, 7b */
        0xf85f0000 | b << 5 | c,           /* 12: ldur c,[b,#-16] x18 shadow */
        0xd503201f,                        /* 13: SP fixup slot */
        op,                                /* 14: original instruction */
        0xf81f0000 | b << 5 | c,           /* 15: stur c,[b,#...] */
        0xaa0003f2 | c << 16,              /* 16: mov x18, c */
        0xa94103e0 | e << 10 | c,          /* 17: ldp c,e,[sp,#16] */
        0xa8c203e0 | b << 10 | a,          /* 18: ldp a,b,[sp],#32 */
        0, 0, 0};
    if (((ins >> 5) & 31) == 31 && (fields & 32) &&
        ((ins & 0x0a000000) == 0x08000000 || (ins & 0x1f800000) == 0x11000000 ||
         (ins & 0x1fe00000) == 0x0b200000)) {
      bounded[13] = 0x910083e0 | a; /* original SP */
      bounded[14] = op ^ ((31 ^ a) << 5);
    }
    bounded[19] = branch_word(dst + 76, resume);
    const size_t blen = 20 * sizeof(uint32_t);
    struct jit_code code_bf = {
        .instructions = bounded, .length = blen, .offset = jit_region_used};
    if (jit_write_callback(&code_bf))
      abort();
    sys_icache_invalidate((void *)dst, blen);
    jit_region_used += blen;
    return (void *)dst;
  }
  uint32_t op = ins;
  int adr_literal = 0, tail_done = 0;
  if (fields) {
    for (unsigned bits = fields; bits; bits &= bits - 1) {
      unsigned s = __builtin_ctz(bits);
      if (((ins >> s) & 31) == 18)
        op ^= (c ^ 18) << s;
    }
    words[7] = 0xf85f0000 | b << 5 | c; /* ldur c,[b,#-16] */
    if ((ins & 0x7c000000) == 0x34000000) {
      unsigned width = (ins & (1 << 25)) ? 14 : 19;
      unsigned mask = ((1u << width) - 1) << 5;
      int32_t offset = (int32_t)((ins & mask) << (27 - width)) >> (30 - width);
      /* Taken: op (word 9) -> 15; fallthrough restores and returns.
       * Both paths must restore a, b and c: the trampoline runs on the
       * guest stack and a leaked push corrupts it. */
      /* Stop the slot walk at the first unused entry: bics sets Z for
       * id==a (match) and for id==0 (end of the used entries). The subset
       * false-positive is confined to these rare branch-form instructions
       * and yields a zeroed x18 shadow instead of running off the table. */
      words[5] = 0xea200000 | a << 16 | c << 5 | 31;
      words[6] = 0x54ffffc1; /* b.ne 4b */
      words[9] = (op & ~mask) | (6 << 5);
      /* Fallthrough path: words 11-12 already restore c and a,b. A second
       * ldp here would reload a,b from beyond the save frame (corrupting
       * e.g. x10) and leave SP 32 bytes high. */
      words[13] = 0xd503201f;
      words[14] = branch_word(dst + 56, resume);
      words[15] = words[11];
      words[16] = words[12];
      words[17] = branch_word(dst + 68, resume - 4 + offset);
      tail_done = 1;
    } else {
      if (((ins >> 5) & 31) == 31 && (fields & 32) &&
          ((ins & 0x0a000000) == 0x08000000 || (ins & 0x1f800000) == 0x11000000 ||
           (ins & 0x1fe00000) == 0x0b200000)) {
        words[8] = 0x910083e0 | a; /* original SP */
        op ^= (31 ^ a) << 5;
      }
      if ((ins & 0x1f000000) == 0x10000000) {
        unsigned imm = ((ins >> 5) & 0x7ffff) << 2 | ((ins >> 29) & 3);
        int64_t delta = (int32_t)(imm << 11) >> 11;
        uintptr_t pc = resume - 4;
        uintptr_t target = ins >> 31 ? (pc & ~(uintptr_t)4095) + delta * 4096 : pc + delta;
        if (getenv("EOM_ADRDBG"))
          fprintf(stderr, "[ADR] site=%p target=%p\n", (void *)(resume - 4), (void *)target);
        /* ADRP writes x18, so the shadow must be updated for the *right*
         * thread slot. The generic BICS walk also stops on any id that is a
         * bit subset of the thread pointer (or on a freed slot), updating a
         * neighbour while a later instruction reads this thread's stale
         * value. This dedicated layout matches exactly and skips holes with
         * a 1025-entry counter; on a miss it executes the ADRP natively. */
        unsigned emask = ~(used | (1u << a) | (1u << b) | (1u << c));
        unsigned epool = 0x1fe00;
        if (!(emask & epool))
          epool = 0x3fffe;
        unsigned e = __builtin_ctz(emask & epool);
        uintptr_t slots = (uintptr_t)guest_tp_slots;
        uint32_t w[22] = {
            0xa9be03e0 | b << 10 | a,           /* 0: stp a,b,[sp,#-32]! */
            0xa90103e0 | e << 10 | c,           /* 1: stp c,e,[sp,#16] */
            0xd53bd060 | a,                    /* 2: mrs a,tpidrro_el0 */
            0x580001e0 | b,                    /* 3: ldr b,slots @18 */
            0xd2808020 | e,                    /* 4: movz e,#0x401 */
            0xf8420400 | b << 5 | c,            /* 5: ldr c,[b],#32 */
            0xeb000000 | a << 16 | c << 5 | 31, /* 6: subs xzr,c,a */
            0x540000a0,                        /* 7: b.eq 12f */
            0xf1000400 | e << 5 | e,            /* 8: subs e,e,#1 */
            0x54ffff81,                        /* 9: b.ne 5b */
            0x58000140 | c,                    /* 10: miss: ldr c,target */
            0x14000003,                        /* 11: b 14f */
            0x58000100 | c,                    /* 12: match: ldr c,target */
            0xf81f0000 | b << 5 | c,            /* 13: stur c,[b,#-16] */
            0xaa0003f2 | c << 16,               /* 14: mov x18,c */
            0xa94103e0 | e << 10 | c,           /* 15: ldp c,e,[sp,#16] */
            0xa8c203e0 | b << 10 | a,           /* 16: ldp a,b,[sp],#32 */
            0,                                  /* 17: b resume */
            0, 0, 0, 0};
        memcpy(w + 18, &slots, sizeof(slots));
        memcpy(w + 20, &target, sizeof(target));
        w[17] = branch_word(dst + 68, resume);
        struct jit_code code_adrp = {
            .instructions = w, .length = sizeof(w), .offset = jit_region_used};
        if (jit_write_callback(&code_adrp))
          abort();
        sys_icache_invalidate((void *)dst, sizeof(w));
        jit_region_used += sizeof(w);
        return (void *)dst;
      }
      words[9] = op;
      words[10] = 0xf81f0000 | b << 5 | c;
      words[11] = 0xaa0003f2 | c << 16;
      words[12] = 0xf9400be0 | c;
      words[13] = 0xa8c203e0 | b << 10 | a;
    }
  }
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[SHADOW] base template site=%#lx ins=%08x fields=%#x rt=%u\n",
            (unsigned long)resume - 4, ins, fields, rt);
  if (!tail_done) {
    unsigned back = fields && (ins & 0x7c000000) != 0x34000000 ? 14 : 13;
    words[back] = branch_word(dst + 4 * back, resume);
  }
  uintptr_t slots = (uintptr_t)guest_tp_slots;
  memcpy(words + 18, &slots, sizeof(slots));
  /* A literal is only emitted at 20-21 for the ADR/ADRP translation. */
  const size_t wlen = (adr_literal ? 22 : 20) * sizeof(uint32_t);
  struct jit_code code = {
      .instructions = words, .length = wlen, .offset = jit_region_used};
  if (jit_write_callback(&code))
    abort();
  sys_icache_invalidate((void *)dst, wlen);
  jit_region_used += wlen;
  return (void *)dst;
}

/* A .text section can include lookup tables (notably digest constants).
 * For a mapped ELF with a GNU sdata4 unwind index, require a matching
 * PC-relative FDE before translating an apparent x18 instruction. */
static const int32_t *unwind_index(const uint8_t *seg, size_t size) {
  if (size < sizeof(Elf64_Ehdr))
    return NULL;
  const Elf64_Ehdr *eh = (const void *)seg;
  if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_phentsize != sizeof(Elf64_Phdr) ||
      eh->e_phoff % 8 || eh->e_phoff > size ||
      eh->e_phnum > (size - eh->e_phoff) / sizeof(Elf64_Phdr))
    return NULL;
  const Elf64_Phdr *ph = (const void *)(seg + eh->e_phoff);
  for (unsigned i = 0; i < eh->e_phnum; i++) {
    size_t off = ph[i].p_offset;
    if (ph[i].p_type != PT_GNU_EH_FRAME || off % 4 || off > size - 12)
      continue;
    const int32_t *h = (const void *)(seg + off);
    if (h[0] == 0x3b031b01 && h[2] > 0 && (size_t)h[2] <= (size - off - 12) / 8)
      return h;
  }
  return NULL;
}

static int in_function(const uint8_t *seg, size_t size, const int32_t *h, size_t off) {
  int64_t base = (const uint8_t *)h - seg;
  size_t lo = 0, hi = h[2];
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (base + h[3 + 2 * mid] <= (int64_t)off)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (!lo)
    return 0;
  int64_t start = base + h[1 + 2 * lo], fr = base + h[2 + 2 * lo];
  if (fr < 0 || (fr & 3) || (size_t)fr > size - 16)
    return 0;
  const int32_t *fde = (const void *)(seg + fr);
  return start >= 0 && fr + 8 + fde[2] == start && fde[3] > 0 &&
         off - (size_t)start < (size_t)fde[3];
}

void scan_for_syscalls(void *seg, size_t size, void *stack) {
  init_jit_region(0x1000 * 16); // 64KB JIT region

  uint8_t *p = seg;
  uint8_t *end = p + size;
  const int32_t *index = unwind_index(seg, size);

  for (; p + 4 <= end; p += 4) {
    uint32_t instr;
    memcpy(&instr, p, 4);

    int tp_op = (instr & 0xffdfffe0) == 0xd51bd040;
    unsigned fields = x18_fields(instr), shadow = 0;
    for (unsigned bits = fields; bits; bits &= bits - 1)
      if (((instr >> __builtin_ctz(bits)) & 31) == 18)
        shadow = fields;
    /* Shadow trampolines belong to the rewrite implementation: with a
     * native macOS x18 ABI the OS owns x18 and these instructions must run
     * unmodified. EOM_X18_SHADOW=0 is the sub-switch inside rewrite.
     * TPIDR_EL0 emulation (tp_op) is not x18-specific: the host owns the
     * real TP in every strategy, so those trampolines always stay. */
    int rewrite = eom_x18_rewrite_active();
    if (!rewrite || (shadow && getenv("EOM_X18_SHADOW") &&
                     !strcmp(getenv("EOM_X18_SHADOW"), "0")))
      shadow = 0;
    if (!tp_op && !shadow && (instr & 0xFFE0001F) != 0xD4000001)
      continue; // não SVC
    if (!is_exec_addr((uint64_t)((int64_t)(uintptr_t)p - img_bias)))
      continue;
    if (shadow && index && !in_function(seg, size, index, p - (uint8_t *)seg)) {
      if (getenv("EOM_DEBUG_X18"))
        fprintf(stderr, "[X18-SCAN] skip-fde %p ins=%08x\n", (void *)p, instr);
      continue;
    }
    /* Executable segments also hold read-only data (frozen marshal blobs,
     * digest tables) whose bytes can look like svc. Patching those corrupts
     * the data. When the module has unwind info, only patch svc words
     * covered by an FDE, i.e. real functions. TP accesses are exempt: the
     * dynamic linker's hand-written asm may lack usable FDEs. */
    if (!shadow && !tp_op && scan_require_fde &&
        (instr & 0xFFE0001F) == 0xD4000001 && index &&
        !in_function(seg, size, index, p - (uint8_t *)seg)) {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[SCAN] skip-data %p ins=%08x\n", (void *)p, instr);
      continue;
    }

    int nr = -1;
    if (p != (uint8_t *)seg) {
      uint32_t prev;
      memcpy(&prev, p - 4, 4);
      if ((prev & 0xFFC00000) == 0xD2800000 && (prev & 0x1F) == 8)
        nr = (prev >> 5) & 0xFFFF;
    }

    /* A detecção estática do nr (olhando a instrução anterior) é falível:
     * um MOVZ x8 anterior pode pertencer a outro caminho. Usamos sempre
     * o dispatch dinâmico, que lê x8 no momento da syscall. */
    void *trampoline;
    void *return_addr = p + 4;

    /* Use the actual next slot, and allocate a fresh region before the
     * branch displacement or region capacity can overflow. Prefer the main
     * region again once the site is back in range: a near pool picked for
     * one site must not capture every later site. */
    static size_t main_jit_used;
    uintptr_t site = (uintptr_t)p;
    size_t needed = (size_t)(trampoline_undefined_syscall_end - trampoline_undefined_syscall) + 16;
    if (jit_region_external && jit_region != jit_region_external) {
      uintptr_t mslot = (uintptr_t)jit_region_external + main_jit_used;
      uintptr_t mdist = site > mslot ? site - mslot : mslot - site;
      if (mdist < 0x7e00000 &&
          needed <= jit_region_external_size - main_jit_used) {
        jit_region = jit_region_external;
        jit_region_size = jit_region_external_size;
        jit_region_used = main_jit_used;
        jit_region_plain = jit_region_external_plain;
      }
    }
    uintptr_t next = (uintptr_t)jit_region + jit_region_used;
    uintptr_t distance = site > next ? site - next : next - site;
    if (distance >= 0x7e00000 || needed > jit_region_size - jit_region_used) {
      int plain = 0;
      int idx = near_pool_get(site, needed, &plain, 0);
      if (idx < 0 && tp_op) {
        /* No executable memory within branch range: trap and emulate the
         * TP shadow update instead. */
        tp_trap_install(p, instr);
        continue;
      }
      if (idx < 0) {
        fprintf(stderr,
                "[-] cannot allocate ARM64 JIT near syscall site %p "
                "(total=%zu errno=%d)\n"
                "    image span exceeds the AArch64 branch window; "
                "EOM_X18_REWRITE=1 EOM_X18_SHADOW=0 runs it without near "
                "x18 trampolines\n",
                p, jit_total_bytes, errno);
        if (getenv("ELFONMAC_DEBUG")) {
          fprintf(stderr,
                  "[JITDBG] need=%zu jit=%p+%zu/%zu arena=%p+%zu "
                  "img=[%#llx,%#llx) bias=%#llx near_n=%d\n",
                  needed, jit_region, jit_region_used, jit_region_size, (void *)g_arena_base,
                  g_arena_size, (unsigned long long)img_vmin, (unsigned long long)img_vmax,
                  (unsigned long long)img_bias, near_pool_n);
          for (int i = 0; i <= near_pool_n; i++)
            fprintf(stderr, "  near[%d]=%p size=%zu used=%zu plain=%d\n", i, near_pool[i].region,
                    near_pool[i].size, near_pool[i].used, near_pool[i].plain);
        }
        abort();
      }
      jit_region = near_pool[idx].region;
      jit_region_size = near_pool[idx].size;
      jit_region_used = near_pool[idx].used;
      jit_region_plain = plain;
    }
    if (getenv("ELFONMAC_DEBUG"))
      /* stderr: a daemonized child may have stdout connected to the
       * network socket, and debug text must never corrupt its protocol. */
      fprintf(stderr, "[HOOK] syscall %d @ %p (dispatch dinâmico)\n", nr, p);
    trampoline = (tp_op || shadow) ? shadow_trampoline(instr, (uintptr_t)return_addr, shadow)
                                   : build_undefined_trampoline(return_addr, stack);
    for (int attempt = 0; !trampoline && attempt < 4; attempt++) {
      /* Fresh near region: the previous placement may sit at the edge of the
       * branch range or on a page that cannot be written right now. */
      int plain = 0;
      int idx = near_pool_get(site, needed, &plain, 1);
      if (idx < 0)
        break;
      jit_region = near_pool[idx].region;
      jit_region_size = near_pool[idx].size;
      jit_region_used = near_pool[idx].used;
      jit_region_plain = plain;
      trampoline = (tp_op || shadow)
                       ? shadow_trampoline(instr, (uintptr_t)return_addr, shadow)
                       : build_undefined_trampoline(return_addr, stack);
    }
    if (!trampoline) {
      fprintf(stderr, "[-] cannot build ARM64 JIT trampoline for syscall site %p\n", p);
      abort();
    }

    patch_to_b(p, trampoline);
    if (jit_region == jit_region_external)
      main_jit_used = jit_region_used;
    for (int i = 0; i <= near_pool_n; i++)
      if (near_pool[i].region == jit_region) {
        near_pool[i].used = jit_region_used;
        break;
      }
  }
}

/* ============================================================
 *  Interface comum (chamada por main.c)
 * ============================================================ */
int arch_machine(void) { return EM_AARCH64; }

void arch_set_load_info(uint64_t vmin, uint64_t vmax, int64_t bias) {
  img_vmin = vmin;
  img_vmax = vmax;
  img_bias = bias;
}

static void patch_module(void *base, uint64_t vaddr_lo, size_t size, int use_section_ranges) {
  pthread_mutex_lock(&jit_patch_lock);
  uint64_t ovmin = img_vmin, ovmax = img_vmax;
  int64_t obias = img_bias;
  int saved_nranges = n_exec_ranges;
  unsigned char saved_ranges[sizeof(exec_ranges)];
  memcpy(saved_ranges, exec_ranges, sizeof(exec_ranges));
  void *saved_region = jit_region;
  size_t saved_size = jit_region_size, saved_used = jit_region_used;
  int saved_plain = jit_region_plain;
  /* A running guest may be executing a previous trampoline. Begin each
   * runtime module on a fresh plain page; only new pages are rewritten. */
  if (jit_region && jit_region_plain && g_runtime_syscalls) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    jit_region_used = (jit_region_used + page - 1) & ~(page - 1);
    if (jit_region_used > jit_region_size)
      jit_region_used = jit_region_size;
  }
  if (g_runtime_syscalls) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    for (int i = 0; i <= near_pool_n; i++)
      if (near_pool[i].plain)
        near_pool[i].used = (near_pool[i].used + page - 1) & ~(page - 1);
  }
  img_vmin = vaddr_lo;
  img_vmax = vaddr_lo + size;
  img_bias = (int64_t)(uintptr_t)base - (int64_t)vaddr_lo;
  if (module_jit_region && module_jit_size) {
    /* Dedicated region adjacent to this image: every site is in B range. */
    jit_region = module_jit_region;
    jit_region_size = module_jit_size;
    jit_region_used = 0;
    jit_region_plain = 0; /* MAP_JIT arena: W^X toggled around writes */
  }
  /* A file-backed executable segment can include ELF metadata and rodata. */
  if (!use_section_ranges || !n_exec_ranges)
    arch_add_exec_range(vaddr_lo, size);
  scan_require_fde = !use_section_ranges;
  arch_patch_segment(base, size);
  scan_require_fde = 0;
  n_exec_ranges = saved_nranges;
  memcpy(exec_ranges, saved_ranges, sizeof(exec_ranges));
  img_vmin = ovmin;
  img_vmax = ovmax;
  img_bias = obias;
  if (saved_region && saved_region != jit_region) {
    jit_region = saved_region;
    jit_region_size = saved_size;
    jit_region_used = saved_used;
    jit_region_plain = saved_plain;
  }
  pthread_mutex_unlock(&jit_patch_lock);
}

void arch_patch_module(void *base, uint64_t vaddr_lo, size_t size) {
  patch_module(base, vaddr_lo, size, 0);
}

void arch_patch_module_sections(void *base, uint64_t vaddr_lo, size_t size) {
  patch_module(base, vaddr_lo, size, 1);
}

void arch_add_imm_addr(uint64_t vaddr) { (void)vaddr; }
void arch_add_fs_addr(uint64_t vaddr) { (void)vaddr; }
void arch_reset_isa_lists(void) {}

void arch_get_guest_args(const char ***argv, int *argc) {
  if (argv)
    *argv = NULL;
  if (argc)
    *argc = 0;
}

void arch_set_auxv(uint64_t phdr, uint64_t phent, uint64_t phnum, uint64_t entry) {
  (void)phdr;
  (void)phent;
  (void)phnum;
  (void)entry;
}

void arch_patch_segment(void *seg, size_t size) {
  if (!jit_stack_top) {
    const size_t alt_size = 32ULL * 1024 * 1024;
    void *base = mmap(NULL, alt_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (base == MAP_FAILED) {
      perror("mmap alt stack");
      abort();
    }
    uint64_t sp = (uint64_t)base + alt_size - 256;
    jit_stack_top = (void *)(sp & ~0xFULL);
    jit_stack_base = base;
  }
  scan_for_syscalls(seg, size, jit_stack_top);
}

void arch_enter(void *entry, int argc, const char **argv) {
  extern const char **g_guest_envp;
  extern int g_guest_envc;
  arch_register_tp(g_guest_tp);
  g_runtime_syscalls = 1;
  /* O kernel Linux copia argv/envp para a stack do novo processo e o
   * convidado pode escrever nesses buffers (bash normaliza variaveis, por
   * exemplo). Sem a copia, ponteiros para .rodata do ElfOnMac fariam o
   * convidado escrever no texto somente-leitura do host. */
  if (argc > 0 && argv) {
    const char **copy = calloc((size_t)argc, sizeof(*copy));
    if (copy) {
      for (int i = 0; i < argc; i++)
        copy[i] = argv[i] ? strdup(argv[i]) : "";
      argv = copy;
    }
  }
  if (g_guest_envp && g_guest_envc > 0) {
    const char **copy = calloc((size_t)g_guest_envc, sizeof(*copy));
    if (copy) {
      for (int i = 0; i < g_guest_envc; i++)
        copy[i] = g_guest_envp[i] ? strdup(g_guest_envp[i]) : "";
      g_guest_envp = copy;
    }
  }
  run_linux_entry((void (*)(void))entry, argc, argv, g_guest_stack_top);
}

/* Darwin nao restaura x18 (registrador reservado da plataforma) no
 * sigreturn, mas codigo Linux o usa como registrador callee-saved. Ao
 * retomar de um sinal, desviamos para um stub minusculo perto do PC
 * interrompido:
 *   ldr x18, [pc, #8]   ; recarrega o valor salvo no literal
 *   b   <pc original>  ; branch PC-relativo (por isso precisa estar a +-128MB)
 *   .quad x18
 * Se nao houver stub possivel, mantem o comportamento antigo (x18 perdido). */
#define EOM_X18_STUB_SIZE 16
static uint8_t *x18_stub_page;
static size_t x18_stub_used, x18_stub_len;

static uint8_t *x18_page_near(uintptr_t pc) {
  uint64_t page = (uint64_t)sysconf(_SC_PAGESIZE);
  if (!page || (page & (page - 1)))
    page = 16384;
  /* The address space around a guest PC is dominated by the loader's own
   * arena, so free-space scans fail. The JIT region is allocated next to the
   * guest image and already executable: carve the stub page from it. */
  if (!jit_region || jit_region_size < page * 2)
    return NULL;
  size_t off = alloc_jit_slot((size_t)page * 2);
  uint8_t *aligned = (uint8_t *)(((uintptr_t)jit_region + off + page - 1) & ~(uintptr_t)(page - 1));
  if ((uintptr_t)aligned + page > (uintptr_t)jit_region + jit_region_size)
    return NULL;
  if (mprotect(aligned, (size_t)page, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
    return NULL;
  int64_t d = (int64_t)(uintptr_t)aligned - (int64_t)pc;
  if (d <= -(120LL << 20) || d >= (120LL << 20))
    return NULL;
  x18_stub_len = (size_t)page;
  return aligned;
}

/* Write a stub near @pc that reloads @x18 and branches back to @pc.
 * Returns the stub address, or 0 when no nearby page is available. */
uintptr_t eom_x18_stub(uintptr_t pc, uint64_t x18) {
  int dbg = getenv("EOM_DEBUG_X18") != NULL;
  if (!pc || !x18) {
    if (dbg)
      fprintf(stderr, "[X18-STUB] bail pc=%#llx x18=%#llx\n",
              (unsigned long long)pc, (unsigned long long)x18);
    return 0;
  }
  int reusable = x18_stub_page && x18_stub_used + EOM_X18_STUB_SIZE <= x18_stub_len &&
                 (int64_t)(uintptr_t)x18_stub_page - (int64_t)pc > -(120LL << 20) &&
                 (int64_t)(uintptr_t)x18_stub_page - (int64_t)pc < (120LL << 20);
  if (!reusable) {
    /* Do not spend a JIT slot when the PC is outside the branch range:
     * host code in the dyld shared cache can be far beyond +/-128 MiB. */
    uintptr_t jit = (uintptr_t)jit_region;
    if (!jit || pc <= jit - (120ULL << 20) || pc >= jit + (120ULL << 20)) {
      if (dbg)
        fprintf(stderr, "[X18-STUB] out of range pc=%#llx jit=%#llx dist=%lld\n",
                (unsigned long long)pc, (unsigned long long)jit,
                (long long)((int64_t)pc - (int64_t)jit));
      return 0;
    }
    uint8_t *page = x18_page_near(pc);
    if (!page) {
      if (dbg)
        fprintf(stderr, "[X18-STUB] no page near pc=%#llx\n", (unsigned long long)pc);
      return 0;
    }
    x18_stub_page = page;
    x18_stub_used = 0;
  }
  uint32_t *s = (uint32_t *)(x18_stub_page + x18_stub_used);
  int64_t delta = (int64_t)pc - (int64_t)((uintptr_t)s + 4);
  if (delta < -(120LL << 20) || delta >= (120LL << 20)) {
    if (dbg)
      fprintf(stderr, "[X18-STUB] delta out of range pc=%#llx stub=%p delta=%lld\n",
              (unsigned long long)pc, (void *)s, (long long)delta);
    return 0;
  }
  if (getenv("EOM_DEBUG_X18"))
    fprintf(stderr, "[X18-STUB] pc=%#llx x18=%#llx stub=%p delta=%lld\n", (unsigned long long)pc,
            (unsigned long long)x18, (void *)s, (long long)delta);
  /* The stub page may live in a MAP_JIT arena: the writing thread must be in
   * "write" mode for the store to be allowed. */
  int toggle = pthread_jit_write_protect_supported_np();
  if (toggle)
    eom_jit_protect(0);
  s[0] = 0x58000052u; /* ldr x18, [pc, #8] */
  s[1] = 0x14000000u | ((uint32_t)(delta >> 2) & 0x3ffffffu);
  memcpy(&s[2], &x18, sizeof(x18));
  __builtin___clear_cache((char *)s, (char *)s + EOM_X18_STUB_SIZE);
  if (toggle)
    eom_jit_protect(1);
  x18_stub_used += EOM_X18_STUB_SIZE;
  return (uintptr_t)s;
}

/* Stub para um salto que perdeu o x18: recarrega o x18 do shadow desta
 * thread e salta para ele; sem valor, retorna ao chamador (x30). Usado pelo
 * servidor de demand paging quando o pc caiu num endereco nulo.
 * Layout: mrs x9,tpidrro; ldr x10,=slots; loop; br x11 / ret. */
uintptr_t eom_x18_lookup_stub(void) {
  static uintptr_t cached;
  if (cached)
    return cached;
  if (!jit_region || jit_region_size - jit_region_used < 128)
    return 0;
  uintptr_t dst = (uintptr_t)jit_region + jit_region_used;
  /* Bounded walk over guest_tp_slots: an unregistered thread must fall
   * through to `ret` instead of running past the table. */
  uint32_t words[14] = {
      0xd53bd069, /* mrs x9, tpidrro_el0 */
      0x5800016a, /* ldr x10, =slots (word 12) */
      0xd280802d, /* movz x13, #0x401 (1025 slots) */
      0xf842054b, /* 3: ldr x11, [x10], #32 */
      0xca09016c, /* eor x12, x11, x9 */
      0xb400008c, /* cbz x12, 9f */
      0xf10005ad, /* subs x13, x13, #1 */
      0x54ffff81, /* b.ne 3b */
      0xd65f03c0, /* 8: ret */
      0xf85f014b, /* 9: ldur x11, [x10, #-16] */
      0xb4ffff6b, /* cbz x11, 8b */
      0xd61f0160, /* br x11 */
      0xd503201f, /* nop */
  };
  uintptr_t slots = (uintptr_t)guest_tp_slots;
  memcpy(words + 12, &slots, sizeof(slots));
  int toggle = pthread_jit_write_protect_supported_np();
  if (toggle)
    pthread_jit_write_protect_np(0);
  memcpy((void *)dst, words, sizeof(words));
  __builtin___clear_cache((char *)dst, (char *)dst + sizeof(words));
  if (toggle)
    pthread_jit_write_protect_np(1);
  jit_region_used += sizeof(words);
  cached = dst;
  return cached;
}

/* Diagnostico da trampoline: o frame JIT que ia ser liberado nao bate com o
 * cursor/canary/valor de x18 registrados na entrada. So relata (o caminho de
 * restauracao continua); o dump mostra o que foi corrompido. */
void eom_frame_violation(uint64_t frame_top, uint64_t frame) {
  if (!getenv("ELFONMAC_DEBUG"))
    return;
  const uint64_t *f = (const uint64_t *)(uintptr_t)frame;
  fprintf(stderr,
          "[FRAME] violation: top=%#llx frame=%#llx expect_top=%#llx "
          "canary=%#llx entry_x18=%#llx restored_x18=%#llx slice=%#llx\n",
          (unsigned long long)frame_top, (unsigned long long)frame,
          (unsigned long long)(frame + 0x500),
          (unsigned long long)f[1232 / 8], (unsigned long long)f[1224 / 8],
          (unsigned long long)f[400 / 8], (unsigned long long)f[1248 / 8]);
}

/* Stub de retomada: devolve x10 do convidado e salta para pc.
 * Layout: ldr x10,[pc,#8]; b pc; .quad x10 */
uintptr_t eom_resume_stub(uintptr_t pc, uint64_t x10) {
  if (!pc)
    return 0;
  int reusable = x18_stub_page && x18_stub_used + 24 <= x18_stub_len &&
                 (int64_t)(uintptr_t)x18_stub_page - (int64_t)pc > -(120LL << 20) &&
                 (int64_t)(uintptr_t)x18_stub_page - (int64_t)pc < (120LL << 20);
  if (!reusable) {
    /* Never spend a JIT slot on a PC outside the branch range: host code
     * (dyld shared cache, libsystem) can be far beyond +/-128 MiB. */
    uintptr_t jit = (uintptr_t)jit_region;
    if (!jit || pc <= jit - (120ULL << 20) || pc >= jit + (120ULL << 20))
      return 0;
    uint8_t *page = x18_page_near(pc);
    if (!page)
      return 0;
    x18_stub_page = page;
    x18_stub_used = 0;
  }
  uint32_t *s = (uint32_t *)(x18_stub_page + x18_stub_used);
  int64_t delta = (int64_t)pc - (int64_t)((uintptr_t)s + 4);
  if (delta < -(120LL << 20) || delta >= (120LL << 20))
    return 0;
  int toggle = pthread_jit_write_protect_supported_np();
  if (toggle)
    eom_jit_protect(0);
  s[0] = 0x5800004au; /* ldr x10, [pc, #8] */
  s[1] = 0x14000000u | ((uint32_t)(delta >> 2) & 0x3ffffffu);
  memcpy(&s[2], &x10, sizeof(x10));
  __builtin___clear_cache((char *)s, (char *)s + 24);
  x18_stub_used += 24;
  return (uintptr_t)s;
}

/* Hardware write watchpoint on one 8-byte address via the ARM64 debug
 * registers (mprotect is page-granular and lldb cannot install breakpoints
 * in loader-mapped guest memory). Returns 0 on success. */
static int hw_watch_thread(thread_t th, uintptr_t addr) {
  arm_debug_state64_t ds;
  mach_msg_type_number_t cnt = ARM_DEBUG_STATE64_COUNT;
  if (thread_get_state(th, ARM_DEBUG_STATE64, (thread_state_t)&ds, &cnt) != KERN_SUCCESS)
    return -1;
  ds.__wvr[0] = addr & ~7ULL;
  /* E | PAC=EL0+EL1 | LSC (2=store only, 3=load+store) | BAS covering all 8 bytes */
  ds.__wcr[0] = 1ULL | (3ULL << 1) | ((unsigned)(getenv("EOM_HW_WATCH_RW") ? 3 : 2) << 3) |
                (0xffULL << 5);
  ds.__mdscr_el1 |= (1ULL << 15); /* KDE: also match EL1 (kernel) accesses */
  cnt = ARM_DEBUG_STATE64_COUNT;
  return thread_set_state(th, ARM_DEBUG_STATE64, (thread_state_t)&ds, cnt) == KERN_SUCCESS
             ? 0
             : -1;
}

int eom_hw_watch(uintptr_t addr) {
  thread_t th = mach_thread_self();
  int rc = hw_watch_thread(th, addr);
  mach_port_deallocate(mach_task_self(), th);
  return rc;
}

/* Arm the watchpoint on every thread of the task, including threads that
 * existed before the watched module was registered. */
int eom_hw_watch_all(uintptr_t addr) {
  thread_act_array_t list = NULL;
  mach_msg_type_number_t n = 0;
  if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS)
    return -1;
  int ok = 0;
  for (mach_msg_type_number_t i = 0; i < n; i++) {
    if (hw_watch_thread(list[i], addr) == 0)
      ok++;
    mach_port_deallocate(mach_task_self(), list[i]);
  }
  vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(*list));
  return ok ? 0 : -1;
}

int eom_hw_singlestep(int enable) {
  arm_debug_state64_t ds;
  mach_msg_type_number_t cnt = ARM_DEBUG_STATE64_COUNT;
  thread_t th = mach_thread_self();
  if (thread_get_state(th, ARM_DEBUG_STATE64, (thread_state_t)&ds, &cnt) != KERN_SUCCESS) {
    mach_port_deallocate(mach_task_self(), th);
    return -1;
  }
  if (enable)
    ds.__mdscr_el1 |= 1ULL; /* SS: hardware single step */
  else
    ds.__mdscr_el1 &= ~1ULL;
  cnt = ARM_DEBUG_STATE64_COUNT;
  int rc = thread_set_state(th, ARM_DEBUG_STATE64, (thread_state_t)&ds, cnt);
  mach_port_deallocate(mach_task_self(), th);
  return rc == KERN_SUCCESS ? 0 : -1;
}

int eom_hw_watch_clear(void) {
  arm_debug_state64_t ds;
  mach_msg_type_number_t cnt = ARM_DEBUG_STATE64_COUNT;
  thread_t th = mach_thread_self();
  if (thread_get_state(th, ARM_DEBUG_STATE64, (thread_state_t)&ds, &cnt) != KERN_SUCCESS) {
    mach_port_deallocate(mach_task_self(), th);
    return -1;
  }
  ds.__wvr[0] = 0;
  ds.__wcr[0] = 0;
  cnt = ARM_DEBUG_STATE64_COUNT;
  int rc = thread_set_state(th, ARM_DEBUG_STATE64, (thread_state_t)&ds, cnt);
  mach_port_deallocate(mach_task_self(), th);
  return rc == KERN_SUCCESS ? 0 : -1;
}

int arch_restore_x18_on_resume(void *uctx) {
  ucontext_t *uc = (ucontext_t *)uctx;
  if (!uc || !uc->uc_mcontext)
    return 0; /* corrupt frame: never dereference it (nested-fault loop) */
  if (getenv("EOM_NO_X18_STUB") && !strcmp(getenv("EOM_NO_X18_STUB"), "1"))
    return 0;
  /* Prefer Apple's custom x18 ABI over the near stub: with the ABI enabled the
   * OS preserves x18 across the sigreturn. The stub must fit in the AArch64
   * branch window around the resume PC; for a large guest image (Chromium) the
   * allocation often fails and x18 was silently lost after a signal. */
  if (eom_x18_strategy() == EOM_X18_STRATEGY_CUSTOM && eom_x18_custom_supported() &&
      !(getenv("EOM_NO_X18_ENTER") && !strcmp(getenv("EOM_NO_X18_ENTER"), "1"))) {
    eom_x18_guest_enter();
    return 0;
  }
  uintptr_t pc = (uintptr_t)uc->uc_mcontext->__ss.__pc;
  uint64_t x18 = (uint64_t)uc->uc_mcontext->__ss.__x[18];
  uintptr_t stub = eom_x18_stub(pc, x18);
  if (!stub) {
    if (getenv("EOM_DEBUG_X18"))
      fprintf(stderr, "[X18-STUB] skip pc=%#llx x18=%#llx\n", (unsigned long long)pc,
              (unsigned long long)x18);
    return 0;
  }
  uc->uc_mcontext->__ss.__pc = (uint64_t)stub;
  return 1;
}
