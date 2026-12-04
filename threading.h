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
#define FUTEX_WAIT_PRIVATE 128
#define FUTEX_WAKE_PRIVATE 129
#define FUTEX_CLOCK_REALTIME 256

void elf_threading_init(void);

/* Emulacao de futex usando pthread mutex/cond do macOS.
 * Retorna 0, -EAGAIN (11), -ETIMEDOUT (110) ou -ENOSYS (38). */
int elf_futex(uint32_t *uaddr, int op, uint32_t val,
              const struct timespec *timeout, uint32_t val2, int bitset);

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
