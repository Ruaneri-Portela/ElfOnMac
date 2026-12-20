#ifndef ELFONMAC_THREADING_H
#define ELFONMAC_THREADING_H

#include <stdint.h>
#include <time.h>

/* Numeros de op do futex do Linux x86_64 */
#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_FD 2
#define FUTEX_REQUEUE 3
#define FUTEX_CMP_REQUEUE 4
#define FUTEX_LOCK_PI 6
#define FUTEX_WAIT_BITSET 9
#define FUTEX_WAKE_BITSET 10
#define FUTEX_WAIT_PRIVATE 128
#define FUTEX_WAKE_PRIVATE 129
#define FUTEX_CLOCK_REALTIME 256

void elf_threading_init(void);
/* Marca a espera de futex da thread como interrompida por sinal (EINTR). */
void eom_futex_interrupt(void);
/* Guest PC and SP of the futex call site, for the watchdog diagnostics. */
void elf_futex_set_caller(uintptr_t pc, uintptr_t sp, int tid);
/* Linux futex ABI: WAIT timeout is relative, WAIT_BITSET absolute.
 * For REQUEUE, timeout carries the integer requeue count and val2 the
 * destination address. Wake/requeue return affected waiter counts. */
int elf_futex(uint32_t *uaddr, int op, uint32_t val,
              const struct timespec *timeout, uintptr_t val2, int bitset);

/* Mutex "futex" no estilo Linux (0 = destravado, 1 = travado, 2 = disputado) */
int elf_mutex_lock(uint32_t *m);
int elf_mutex_trylock(uint32_t *m);
int elf_mutex_unlock(uint32_t *m);

/* Variavel de condicao: espera libera o mutex e o readquire ao acordar */
int elf_cond_wait(uint32_t *cond, uint32_t *mutex,
                  const struct timespec *abstime);
int elf_cond_signal(uint32_t *cond);
int elf_cond_broadcast(uint32_t *cond);

#endif
