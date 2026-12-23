/*
 * src/lib/bind/audio/openal.c - host OpenAL module for the guest shim.
 *
 * The guest libopenal.so.1 shim (src/lib/bind/openal_shim.c) packs one API
 * call into a register block and issues EOM_OPENAL_SYSCALL. This module
 * resolves the entry point in /System/Library/Frameworks/OpenAL.framework,
 * restores the guest argument registers, calls it with the native ABI and
 * hands the return registers back to the shim.
 */
#include "eom/bind/audio/openal_bridge.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EOM_OPENAL_FRAMEWORK "/System/Library/Frameworks/OpenAL.framework/OpenAL"

static pthread_mutex_t g_openal_lock = PTHREAD_MUTEX_INITIALIZER;
static void *g_openal_handle;
static struct {
  char name[64];
  void *fn;
} g_openal_cache[256];
static int g_openal_cached;

static void *resolve_openal_proc(const char *name) {
  if (!name || !*name)
    return NULL;
  pthread_mutex_lock(&g_openal_lock);
  for (int i = 0; i < g_openal_cached; i++) {
    if (!strcmp(g_openal_cache[i].name, name)) {
      void *fn = g_openal_cache[i].fn;
      pthread_mutex_unlock(&g_openal_lock);
      return fn;
    }
  }
  if (!g_openal_handle)
    g_openal_handle = dlopen(EOM_OPENAL_FRAMEWORK, RTLD_NOW | RTLD_LOCAL);
  void *fn = g_openal_handle ? dlsym(g_openal_handle, name) : NULL;
  if (g_openal_cached < (int)(sizeof(g_openal_cache) / sizeof(g_openal_cache[0]))) {
    snprintf(g_openal_cache[g_openal_cached].name,
             sizeof(g_openal_cache[0].name), "%s", name);
    g_openal_cache[g_openal_cached].fn = fn;
    g_openal_cached++;
  }
  pthread_mutex_unlock(&g_openal_lock);
  return fn;
}

#if defined(__aarch64__) || defined(__arm64__)
/* Load x0-x7/d0-d7 from blk, call fn, store x0/d0 back into blk. */
__attribute__((naked)) static void eom_openal_invoke(void *fn, uint64_t *blk) {
  __asm__ volatile(
      "sub sp, sp, #32\n"
      "stp x1, x30, [sp]\n"
      "mov x9, x0\n"
      "ldp d6, d7, [x1, #112]\n"
      "ldp d4, d5, [x1, #96]\n"
      "ldp d2, d3, [x1, #80]\n"
      "ldp d0, d1, [x1, #64]\n"
      "ldp x6, x7, [x1, #48]\n"
      "ldp x4, x5, [x1, #32]\n"
      "ldp x2, x3, [x1, #16]\n"
      "ldp x0, x1, [x1, #0]\n"
      "blr x9\n"
      "ldr x9, [sp]\n"
      "str x0, [x9, #0]\n"
      "str d0, [x9, #64]\n"
      "ldr x30, [sp, #8]\n"
      "add sp, sp, #32\n"
      "ret\n");
}
#elif defined(__x86_64__)
/* Same contract for the SysV ABI: rdi..r9 and xmm0-7. */
__attribute__((naked)) static void eom_openal_invoke(void *fn, uint64_t *blk) {
  __asm__ volatile(
      "subq $24, %rsp\n"
      "movq %rsi, 0(%rsp)\n"
      "movq %rdi, %rax\n"
      "movq %rsi, %r10\n"
      "movq 0(%r10), %rdi\n"
      "movq 8(%r10), %rsi\n"
      "movq 16(%r10), %rdx\n"
      "movq 24(%r10), %rcx\n"
      "movq 32(%r10), %r8\n"
      "movq 40(%r10), %r9\n"
      "movsd 64(%r10), %xmm0\n"
      "movsd 72(%r10), %xmm1\n"
      "movsd 80(%r10), %xmm2\n"
      "movsd 88(%r10), %xmm3\n"
      "movsd 96(%r10), %xmm4\n"
      "movsd 104(%r10), %xmm5\n"
      "movsd 112(%r10), %xmm6\n"
      "movsd 120(%r10), %xmm7\n"
      "callq *%rax\n"
      "movq 0(%rsp), %r11\n"
      "movq %rax, 0(%r11)\n"
      "movsd %xmm0, 64(%r11)\n"
      "addq $24, %rsp\n"
      "retq\n");
}
#else
static void eom_openal_invoke(void *fn, uint64_t *blk) {
  (void)fn;
  (void)blk;
}
#endif

int64_t eom_openal_syscall(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                           uint64_t a4, uint64_t a5) {
  (void)a2;
  (void)a3;
  (void)a4;
  (void)a5;
  const char *name = (const char *)(uintptr_t)a0;
  uint64_t *blk = (uint64_t *)(uintptr_t)a1;
  if (!name || !blk)
    return 0;
  if (getenv("EOM_OPENAL_TRACE") &&
      (!strcmp(name, "alSourcePlay") || !strcmp(name, "alcOpenDevice") ||
       !strcmp(name, "alGenSources") || !strcmp(name, "alBufferData") ||
       getenv("EOM_OPENAL_TRACE_ALL")))
    fprintf(stderr, "[OPENAL-TRACE] %s\n", name);
  void *fn = resolve_openal_proc(name);
  if (!fn) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[OPENAL] unresolved %s\n", name);
    return 0;
  }
  eom_openal_invoke(fn, blk);
  return (int64_t)blk[0];
}
