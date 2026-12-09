#include "elf.h"
#include "elfonmac.h"
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
extern void *jit_stack_top;

// ============================================================
//  JIT REGION GLOBAL (Hardened Runtime safe)
// ============================================================
static void *jit_region = NULL;
static size_t jit_region_size = 0;
static uint64_t img_vmin, img_vmax;
static int64_t img_bias;

int64_t guest_bias(void) { return img_bias; }
uint64_t guest_to_host(uint64_t a) {
  if (!img_bias) return a;
  uint64_t lo = img_vmin + (uint64_t)img_bias;
  uint64_t hi = img_vmax + (uint64_t)img_bias + 0x10000;
  if (a >= lo && a < hi) return a;
  uint64_t b = a + (uint64_t)img_bias;
  if (b >= lo && b < hi) return b;
  return a;
}

static size_t jit_region_used = 0;

extern void *jit_region_external;
extern size_t jit_region_external_size;

#define JIT_REGION_SIZE (4ULL * 1024 * 1024)


static void init_jit_region(size_t size) {
  if (jit_region)
    return; // já inicializado

  if (jit_region_external && jit_region_external_size >= size) {
    jit_region = jit_region_external;
    jit_region_size = jit_region_external_size;
    jit_region_used = 0;
    EOM_LOG("[+] JIT trampolines @ %p (%zu KB)\n", jit_region,
           jit_region_size >> 10);
    return;
  }

  size_t pagesize = (size_t)sysconf(_SC_PAGESIZE);
  if (size < JIT_REGION_SIZE)
    size = JIT_REGION_SIZE;
  size = (size + pagesize - 1) & ~(pagesize - 1);

  // MAP_JIT obrigatório para Hardened Runtime
  jit_region = mmap(NULL, size, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (jit_region == MAP_FAILED) {
    perror("mmap jit");
    abort();
  }
  jit_region_size = size;
  jit_region_used = 0;
  EOM_LOG("[+] JIT region @ %p (%zu KB)\n", jit_region, size >> 10);

  mprotect(jit_region, size, PROT_READ | PROT_WRITE | PROT_EXEC);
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

// ============================================================
//  JIT CALLBACK (allowlist)
// ============================================================
struct jit_code {
  void *instructions;
  size_t length;
  size_t offset; // slot独占 da trampolinae dentro da região JIT
  uintptr_t patch_stack;
  uintptr_t patch_handler;
  uintptr_t patch_retaddr;
  size_t patch_offset_stack;
  size_t patch_offset_handler;
  size_t patch_offset_retaddr;
};

// Callback seguro: copia instruções + patch para o slot desta trampoline
static int jit_write_callback(void *context) {
  struct jit_code *code = (struct jit_code *)context;
  if (!code || !code->instructions)
    return -1;
  if (code->length > jit_region_size - code->offset)
    return -1;

  uint8_t *dst = (uint8_t *)jit_region + code->offset;

  // Copia código para o slot JIT
  memcpy(dst, code->instructions, code->length);

  // patch x27 = stack
  if (code->patch_offset_stack)
    patch_load_imm64(dst + code->patch_offset_stack, 16, code->patch_stack);

  // patch x27 = handler
  if (code->patch_offset_handler)
    patch_load_imm64(dst + code->patch_offset_handler, 16,
                     code->patch_handler);
  // patch x27 = return_addr
  if (code->patch_offset_retaddr)
    patch_load_imm64(dst + code->patch_offset_retaddr, 16,
                     code->patch_retaddr);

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
PTHREAD_JIT_WRITE_ALLOW_CALLBACKS_NP(jit_write_callback);

// ============================================================
//  CLONE TRAMPOLINE TEMPORÁRIO
// ============================================================
static void *clone_trampoline(const uint8_t *start, const uint8_t *end,
                              size_t *size) {
  *size = (size_t)(end - start);
  void *tmp = malloc(*size);
  memcpy(tmp, start, *size);
  return tmp;
}

// ============================================================
//  BUILD TRAMPOLINES (JIT-SAFE)
// ============================================================
static void *build_defined_trampoline(void *handler, void *return_addr,
                                      void *stack) {
  size_t tramp_size;
  uint8_t *tr = clone_trampoline(trampoline_defined_syscall,
                                 trampoline_defined_syscall_end, &tramp_size);

  struct jit_code code = {
      .instructions = tr,
      .length = tramp_size,
      .offset = alloc_jit_slot(tramp_size),
      .patch_handler = (uintptr_t)handler,
      .patch_retaddr = (uintptr_t)return_addr,
      .patch_stack = (uintptr_t)stack,
      .patch_offset_stack = trampoline_defined_syscall_patch_point_stack -
                            trampoline_defined_syscall,
      .patch_offset_handler = trampoline_defined_syscall_patch_point_handler -
                              trampoline_defined_syscall,
      .patch_offset_retaddr = trampoline_defined_syscall_patch_point_retaddr -
                              trampoline_defined_syscall};

  /* mapeamento RW comum: escrita direta (sem JIT callback do macOS) */
  jit_write_callback(&code);
  sys_icache_invalidate((uint8_t *)jit_region + code.offset, tramp_size);
  free(tr);
  return (uint8_t *)jit_region + code.offset;
}

static void *build_undefined_trampoline(void *return_addr, void *stack) {
  size_t tramp_size;
  uint8_t *tr = clone_trampoline(trampoline_undefined_syscall,
                                 trampoline_undefined_syscall_end, &tramp_size);

  struct jit_code code = {
      .instructions = tr,
      .length = tramp_size,
      .offset = alloc_jit_slot(tramp_size),
      .patch_handler = (uintptr_t)hook_syscall_dispatch,
      .patch_retaddr = (uintptr_t)return_addr,
      .patch_stack = (uintptr_t)stack,
      .patch_offset_stack = trampoline_undefined_syscall_patch_stack -
                            trampoline_undefined_syscall,
      .patch_offset_handler = trampoline_undefined_syscall_patch_function -
                              trampoline_undefined_syscall,
      .patch_offset_retaddr = trampoline_undefined_syscall_patch_point -
                              trampoline_undefined_syscall};

  /* mapeamento RW comum: escrita direta (sem JIT callback do macOS) */
  jit_write_callback(&code);
  sys_icache_invalidate((uint8_t *)jit_region + code.offset, tramp_size);
  free(tr);
  return (uint8_t *)jit_region + code.offset;
}

// ============================================================
//  PATCH B (simples branch ARM64)
// ============================================================
static void patch_to_b(void *from, void *to) {
  uint64_t pc = (uint64_t)from;
  int64_t delta = (int64_t)to - pc;
  if (delta > 0x7ffffff || delta < -0x8000000) {
    fprintf(stderr, "[-] branch out of range: %p -> %p (delta=%lld)\n",
            from, to, (long long)delta);
    abort();
  }
  int32_t imm26 = (int32_t)((delta >> 2) & 0x03FFFFFF);
  uint32_t b = 0x14000000 | imm26;
  memcpy(from, &b, 4);
  __builtin___clear_cache((char *)from, (char *)from + 4);
}

// ============================================================
//  SYS CALL TABLE
// ============================================================
int g_runtime_syscalls = 0;

void *get_syscall_function(int nr) {
  if (g_runtime_syscalls && getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[DBG] syscall %d @ %p\n", nr,
            (char *)*(void **)((char *)jit_stack_top - 0x300 + 496) - 4);
  switch (nr) {
  /* I/O */
  case 63: return hook_read_g;
  case 64: return hook_write_g;
  case 67: return hook_pread64;
  case 68: return hook_pwrite64;
  case 65: return hook_readv;
  case 66: return hook_writev;
  case 69: return hook_preadv;
  case 70: return hook_pwritev;
  case 56: return hook_openat;
  case 57: return hook_close_fd;
  case 61: return hook_getdents64;
  case 62: return hook_lseek;
  case 25: return hook_fcntl_cmd;
  case 29: return hook_ioctl;
  case 17: return hook_getcwd;
  case 48: return hook_faccessat;
  case 49: return hook_chdir;
  case 50: return hook_fchdir;
  case 34: return hook_mkdirat;
  case 35: return hook_unlinkat;
  case 36: return hook_symlinkat;
  case 37: return hook_linkat;
  case 38: return hook_renameat;
  case 52: return hook_fchmod;
  case 53: return hook_fchmodat;
  case 54: return hook_fchownat;
  case 55: return hook_fchown;
  case 43: return hook_statfs;
  case 44: return hook_fstatfs;
  case 78: return hook_readlinkat;
  case 79: return hook_newfstatat;
  case 80: return hook_fstat;
  case 82: return hook_fsync;
  case 83: return hook_fdatasync;
  case 88: return hook_utimensat;
  case 166: return hook_umask;
  case 216: return hook_mremap;

  /* process */
  case 93: return hook_exit;
  case 94: return hook_exit_group;
  case 96: return hook_set_tid_address;
  case 99: return hook_set_robust_list;
  case 100: return hook_get_robust_list;
  case 172: return hook_getpid;
  case 173: return hook_getppid;
  case 174: return hook_getuid;
  case 175: return hook_geteuid;
  case 176: return hook_getgid;
  case 177: return hook_getegid;
  case 178: return hook_gettid;
  case 156: return hook_getsid;
  case 157: return hook_setsid;
  case 154: return hook_setpgid;
  case 155: return hook_getpgid;
  case 160: return hook_uname;
  case 158: return hook_getgroups;
  case 167: return hook_prctl;
  case 129: return hook_kill;
  case 130: return hook_tkill;
  case 131: return hook_tgkill;

  /* signals */
  case 132: return hook_sigaltstack;
  case 134: return hook_rt_sigaction;
  case 135: return hook_rt_sigprocmask;
  case 139: return hook_rt_sigreturn;

  /* scheduling */
  case 124: return hook_sched_yield;
  case 119: return hook_sched_setscheduler;
  case 120: return hook_sched_getscheduler;
  case 121: return hook_sched_getparam;
  case 125: return hook_sched_get_priority_max;
  case 126: return hook_sched_get_priority_min;
  case 123: return hook_sched_getaffinity;

  /* time / random */
  case 101: return hook_nanosleep;
  case 113: return hook_clock_gettime;
  case 114: return hook_clock_getres;
  case 115: return hook_clock_nanosleep;
  case 169: return hook_gettimeofday;
  case 278: return hook_getrandom;
  case 153: return hook_times;
  case 179: return hook_sysinfo;
  case 71: return hook_sendfile;
  case 165: return hook_getrusage;
  case 260: return hook_wait4;
  case 90: return hook_capget;
  case 91: return hook_capset;
  case 141: return hook_getpriority;
  case 140: return hook_setpriority;
  case 97: return hook_unshare;
  case 142: return hook_reboot;
  case 161: return hook_sethostname;
  case 168: return hook_getcpu;
  case 47: return hook_fallocate;
  case 33: return hook_mknodat;
  case 279: return hook_memfd_create;
  case 72: return hook_pselect6;
  case 73: return hook_ppoll;
  case 133: return hook_rt_sigsuspend;
  case 136: return hook_rt_sigpending;
  case 221: return hook_execve;
  case 220: return hook_clone;
  case 198: return hook_socket;
  case 199: return hook_socket_stub;
  case 200: return hook_socket_stub;
  case 201: return hook_socket_stub;
  case 202: return hook_socket_stub;
  case 203: return hook_socket_stub;
  case 204: return hook_socket_stub;
  case 205: return hook_socket_stub;
  case 206: return hook_socket_stub;
  case 207: return hook_socket_stub;
  case 208: return hook_socket_stub;
  case 209: return hook_socket_stub;
  case 211: return hook_socket_stub;
  case 212: return hook_socket_stub;
  case 210: return hook_shutdown;

  /* memory */
  case 222: return hook_mmap2;
  case 226: return hook_mprotect_g;
  case 215: return hook_munmap_g;
  case 214: return hook_brk_g;
  case 233: return hook_madvise;
  case 227: return hook_msync;
  case 232: return hook_mincore;
  case 261: return hook_prlimit64;
  case 163: return hook_getrlimit;
  case 164: return hook_setrlimit;

  /* other */
  case 98: return hook_futex;
  case 59: return hook_pipe2;
  case 23: return hook_dup;
  case 24: return hook_dup3;
  case 81: return hook_sync;
  case 291: return hook_statx;
  default:
    return NULL;
  }
}

// ============================================================
//  SCAN + HOOK
// ============================================================
void scan_for_syscalls(void *seg, size_t size, void *stack) {
  init_jit_region(0x1000 * 16); // 64KB JIT region

  uint8_t *p = seg;
  uint8_t *end = p + size;

  for (; p + 4 <= end; p += 4) {
    uint32_t instr;
    memcpy(&instr, p, 4);

    if ((instr & 0xFFE0001F) != 0xD4000001)
      continue; // não SVC

    int nr = -1;
    uint32_t prev;
    memcpy(&prev, p - 4, 4);
    if ((prev & 0xFFC00000) == 0xD2800000 && (prev & 0x1F) == 8)
      nr = (prev >> 5) & 0xFFFF;

    /* A detecção estática do nr (olhando a instrução anterior) é falível:
     * um MOVZ x8 anterior pode pertencer a outro caminho. Usamos sempre
     * o dispatch dinâmico, que lê x8 no momento da syscall. */
    void *trampoline;
    void *return_addr = p + 4;

    if (getenv("ELFONMAC_DEBUG"))
      printf("[HOOK] syscall %d @ %p (dispatch dinâmico)\n", nr, p);
    trampoline = build_undefined_trampoline(return_addr, stack);

    patch_to_b(p, trampoline);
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

void arch_patch_module(void *base, uint64_t vaddr_lo, size_t size) {
  uint64_t ovmin = img_vmin, ovmax = img_vmax;
  int64_t obias = img_bias;
  img_vmin = vaddr_lo;
  img_vmax = vaddr_lo + size;
  img_bias = (int64_t)(uintptr_t)base - (int64_t)vaddr_lo;
  arch_patch_segment(base, size);
  img_vmin = ovmin;
  img_vmax = ovmax;
  img_bias = obias;
}

void arch_add_exec_range(uint64_t addr, size_t size) {
  (void)addr; (void)size;
}

void arch_add_imm_addr(uint64_t vaddr) { (void)vaddr; }
void arch_add_fs_addr(uint64_t vaddr) { (void)vaddr; }

void arch_get_guest_args(const char ***argv, int *argc) {
  if (argv) *argv = NULL;
  if (argc) *argc = 0;
}

void arch_set_auxv(uint64_t phdr, uint64_t phent, uint64_t phnum,
                   uint64_t entry) {
  (void)phdr; (void)phent; (void)phnum; (void)entry;
}

void arch_patch_segment(void *seg, size_t size) {
  if (!jit_stack_top) {
    const size_t alt_size = 32ULL * 1024 * 1024;
    void *base = mmap(NULL, alt_size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANON, -1, 0);
    if (base == MAP_FAILED) {
      perror("mmap alt stack");
      abort();
    }
    uint64_t sp = (uint64_t)base + alt_size - 256;
    jit_stack_top = (void *)(sp & ~0xFULL);
  }
  scan_for_syscalls(seg, size, jit_stack_top);
}

void arch_enter(void *entry, int argc, const char **argv) {
  run_linux_entry((void (*)(void))entry, argc, argv);
}
