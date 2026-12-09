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

// ============================================================
//  JIT REGION GLOBAL (Hardened Runtime safe)
// ============================================================
static void *jit_region = NULL;
static size_t jit_region_size = 0;
void *jit_stack_top; /* usado tambem por hooks.s */

/* intervalo virtual do ELF e deslocamento de carga (usado por os.c/elf) */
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

static void init_jit_region(size_t size) {
  if (jit_region)
    return; // já inicializado

  size_t pagesize = (size_t)sysconf(_SC_PAGESIZE);
  size = (size + pagesize - 1) & ~(pagesize - 1);

  // MAP_JIT obrigatório para Hardened Runtime
  jit_region = mmap(NULL, size, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (jit_region == MAP_FAILED) {
    perror("mmap jit");
    abort();
  }
  jit_region_size = size;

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
  uintptr_t patch_stack;
  uintptr_t patch_handler;
  uintptr_t patch_retaddr;
  size_t patch_offset_stack;
  size_t patch_offset_handler;
  size_t patch_offset_retaddr;
};

// Callback seguro: copia instruções + patch
static int jit_write_callback(void *context) {
  struct jit_code *code = (struct jit_code *)context;
  if (!code || !code->instructions)
    return -1;
  if (code->length > jit_region_size)
    return -1;

  // Copia código para região JIT
  memcpy(jit_region, code->instructions, code->length);

  // patch x27 = handler
  if (code->patch_offset_stack)
    patch_load_imm64(jit_region + code->patch_offset_stack, 27,
                     code->patch_stack);

  // patch x27 = handler
  if (code->patch_offset_handler)
    patch_load_imm64(jit_region + code->patch_offset_handler, 27,
                     code->patch_handler);
  // patch x27 = return_addr
  if (code->patch_offset_retaddr)
    patch_load_imm64(jit_region + code->patch_offset_retaddr, 27,
                     code->patch_retaddr);

  return 0;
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
      .patch_handler = (uintptr_t)handler,
      .patch_retaddr = (uintptr_t)return_addr,
      .patch_stack = (uintptr_t)stack,
      .patch_offset_stack = trampoline_defined_syscall_patch_point_stack -
                            trampoline_defined_syscall,
      .patch_offset_handler = trampoline_defined_syscall_patch_point_handler -
                              trampoline_defined_syscall,
      .patch_offset_retaddr = trampoline_defined_syscall_patch_point_retaddr -
                              trampoline_defined_syscall};

  pthread_jit_write_with_callback_np(jit_write_callback, &code);
  sys_icache_invalidate(jit_region, tramp_size);
  free(tr);
  return jit_region;
}

static void *build_undefined_trampoline(void *return_addr, void *stack) {
  size_t tramp_size;
  uint8_t *tr = clone_trampoline(trampoline_undefined_syscall,
                                 trampoline_undefined_syscall_end, &tramp_size);

  struct jit_code code = {
      .instructions = tr,
      .length = tramp_size,
      .patch_handler = (uintptr_t)hook_syscall_dispatch,
      .patch_retaddr = (uintptr_t)return_addr,
      .patch_stack = (uintptr_t)stack,
      .patch_offset_stack = trampoline_undefined_syscall_patch_stack -
                            trampoline_undefined_syscall,
      .patch_offset_handler = trampoline_undefined_syscall_patch_function -
                              trampoline_undefined_syscall,
      .patch_offset_retaddr = trampoline_undefined_syscall_patch_point -
                              trampoline_undefined_syscall};

  pthread_jit_write_with_callback_np(jit_write_callback, &code);
  sys_icache_invalidate(jit_region, tramp_size);
  free(tr);
  return jit_region;
}

// ============================================================
//  PATCH B (simples branch ARM64)
// ============================================================
static void patch_to_b(void *from, void *to) {
  uint64_t pc = (uint64_t)from;
  int64_t delta = (int64_t)to - pc;
  int32_t imm26 = (int32_t)((delta >> 2) & 0x03FFFFFF);
  uint32_t b = 0x14000000 | imm26;
  memcpy(from, &b, 4);
  __builtin___clear_cache((char *)from, (char *)from + 4);
}

// ============================================================
//  SYS CALL TABLE
// ============================================================
void *get_syscall_function(int nr) {
  switch (nr) {
  case 64:
    return hook_write;
  case 63:
    return hook_read;
  case 56:
    return hook_open;
  case 57:
    return hook_close;
  case 93:
    return hook_exit;
  case 222:
    return hook_mmap;
  case 226:
    return hook_mprotect;
  case 215:
    return hook_munmap;
  case 214:
    return hook_brk;
  case 62:
    return hook_fcntl;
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

    void *fn = get_syscall_function(nr);
    void *trampoline;
    void *return_addr = p + 4;

    if (fn) {
      printf("[HOOK] syscall %d @ %p → %p\n", nr, p, fn);
      trampoline = build_defined_trampoline(fn, return_addr, stack);
    } else {
      printf("[HOOK] undefined syscall %d @ %p\n", nr, p);
      trampoline = build_undefined_trampoline(return_addr, stack);
    }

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
