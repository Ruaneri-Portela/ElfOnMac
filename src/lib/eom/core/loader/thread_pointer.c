/* Thread-pointer and guest TLS setup, extracted from loader.c. */
#include "eom/core/loader/thread_pointer.h"

#include "eom/elfonmac.h"

extern uintptr_t g_host_tp;
extern uintptr_t g_guest_tp_good;

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_ANON
#define MAP_ANON 0x1000
#endif

/* Thread-pointer access: the guest TP shadow exists only on ARM64. On
 * x86-64 the pointer is the host pthread one, for diagnostics only. */
#if defined(__aarch64__) || defined(__arm64__)
#define EOM_READ_TP(dst) __asm__ volatile("mrs %0, tpidr_el0" : "=r"(dst))
#define EOM_READ_TPRO(dst) __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(dst))
#define EOM_WRITE_TP(val) __asm__ volatile("msr tpidr_el0, %0" ::"r"(val) : "memory")
#else
#define EOM_READ_TP(dst) ((dst) = (uintptr_t)pthread_self())
#define EOM_READ_TPRO(dst) ((dst) = (uintptr_t)pthread_self())
#define EOM_WRITE_TP(val) ((void)(val))
#endif

/* Fatal loader error in host context (same contract as loader.c's die). */
static void die(const char *msg) {
  perror(msg);
  exit(1);
}

void eom_thread_pointer_init(void) {
#if defined(__aarch64__) || defined(__arm64__)
  /* Captura o TP do host antes de construir trampolines: o valor e injetado
   * como imediato absoluto em cada trampoline para trocar o TLS. */
  {
    pthread_key_t hk;
    pthread_key_create(&hk, NULL);
    pthread_setspecific(hk, (void *)1);
    EOM_READ_TP(g_host_tp);

  }
#endif
  /* AArch64 uses TLS above TP; x86-64 Variant II uses TLS below TP.
   * Both stub paths share the centered 1 MiB reservation. */
  {
    void *tls = mmap(NULL, 1ULL << 20, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
    if (tls == MAP_FAILED)
      die("mmap guest tls");
    g_guest_tp = (uintptr_t)tls + (1ULL << 19);
    g_guest_tp_good = g_guest_tp;
#if defined(__x86_64__)
    *(uintptr_t *)g_guest_tp=g_guest_tp;
#endif
  }
}
