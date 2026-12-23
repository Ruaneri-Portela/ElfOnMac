#ifndef ELFONMAC_THREADING_H
#define ELFONMAC_THREADING_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* Numeros de op do futex do Linux x86_64 */
#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_FD 2
#define FUTEX_REQUEUE 3
#define FUTEX_CMP_REQUEUE 4
#define FUTEX_WAKE_OP 5
#define FUTEX_LOCK_PI 6
#define FUTEX_UNLOCK_PI 7
#define FUTEX_TRYLOCK_PI 8
#define FUTEX_WAIT_REQUEUE_PI 11
#define FUTEX_CMP_REQUEUE_PI 12
#define FUTEX_WAIT_BITSET 9
#define FUTEX_WAKE_BITSET 10
#define FUTEX_PRIVATE_FLAG 128
#define FUTEX_WAIT_PRIVATE 128
#define FUTEX_WAKE_PRIVATE 129
#define FUTEX_CLOCK_REALTIME 256
/* Bits da palavra de um futex PI (dono = tid do convidado). */
#define FUTEX_TID_MASK 0x3fffffffu
#define FUTEX_OWNER_DIED 0x40000000u
#define FUTEX_WAITERS 0x80000000u

void elf_threading_init(void);
/* Marca a espera de futex da thread como interrompida por sinal (EINTR). */
void eom_futex_interrupt(void);
int eom_futex_cancel_tid(int tid);
/* Guest PC and SP of the futex call site, for the watchdog diagnostics. */
void elf_futex_set_caller(uintptr_t pc, uintptr_t sp, int tid);
/* Linux tid of the calling thread, recorded for the cancellation handoff. */
void elf_futex_set_tid(int tid);
/* Guest frame pointer of the futex call site (ARM64), for backtraces. */
void elf_futex_set_frame(uintptr_t fp);
/* Linux futex ABI: WAIT timeout is relative, WAIT_BITSET absolute.
 * For REQUEUE, timeout carries the integer requeue count and val2 the
 * destination address. Wake/requeue return affected waiter counts. */
int elf_futex(uint32_t *uaddr, int op, uint32_t val,
              const struct timespec *timeout, uintptr_t val2, int bitset);

/* Atomic local wait on up to 128 addresses; returns the woken index or
 * a negative Linux errno. The dispatcher validates guest memory first. */
struct eom_futex_vector { uint32_t *addr; uint32_t val; };
int elf_futex_waitv(const struct eom_futex_vector *vec, unsigned nr,
                    const struct timespec *deadline, clockid_t clock);

/* Futex com heranca de prioridade (LOCK_PI/UNLOCK_PI/TRYLOCK_PI): o dono
 * e o tid do convidado gravado na propria palavra. Retorna 0, -EOWNERDEAD,
 * -EDEADLK, -EWOULDBLOCK, -ETIMEDOUT ou -EPERM. */
int elf_futex_pi(uint32_t *uaddr, int op, const struct timespec *timeout, int tid);
/* Waiters atualmente enfileirados nesta palavra (diagnostico e testes). */
int elf_futex_waiters(uint32_t *addr);

/* Requeue de condvar PI: WAIT_REQUEUE_PI espera em uaddr ate CMP_REQUEUE_PI
 * mover o waiter para o lock PI uaddr2 e entao adquire uaddr2. */
int elf_futex_wait_requeue_pi(uint32_t *uaddr, uint32_t val,
                             const struct timespec *timeout, uint32_t *uaddr2, int tid);
int elf_futex_requeue_pi(uint32_t *uaddr, int nr_wake, int nr_requeue,
                        uint32_t *uaddr2, uint32_t expect, int tid);

/* Lista robusta do Linux: registrada por set_robust_list e percorrida na
 * saida da thread para marcar FUTEX_OWNER_DIED e acordar um espera. */
void elf_robust_list_set(void *head, size_t len, int tid);
int elf_robust_list_get(void **head, size_t *len);
void elf_robust_list_clear(void);
void elf_robust_list_exit(void);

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
