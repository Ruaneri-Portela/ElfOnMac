#ifndef EOM_HVF_DESCRIPTORS_H
#define EOM_HVF_DESCRIPTORS_H
#include <stdint.h>
#include <time.h>
#define HVF_FD_MAX 256
struct hvf_descriptors {
    int host[HVF_FD_MAX];
    unsigned char cloexec[HVF_FD_MAX]; /* Linux FD_CLOEXEC, separate from host */
};
void hvf_fd_init(struct hvf_descriptors *d);
/* Serializa mutacoes da tabela entre vCPUs (mutex recursivo). */
void hvf_fd_lock(void);
void hvf_fd_unlock(void);
void hvf_fd_destroy(struct hvf_descriptors *d);
int hvf_fd_get(const struct hvf_descriptors *d, unsigned long long fd);
/* Takes ownership on success only. */
int hvf_fd_adopt(struct hvf_descriptors *d, int host, int cloexec);
int hvf_fd_close(struct hvf_descriptors *d, unsigned long long fd);
int hvf_fd_dup(struct hvf_descriptors *d, unsigned long long fd);
int hvf_fd_dup3(struct hvf_descriptors *d, unsigned long long oldfd,
                unsigned long long newfd, unsigned long long flags);
int hvf_fd_pipe(struct hvf_descriptors *d, int out[2], unsigned long long flags);
long hvf_fd_fcntl(struct hvf_descriptors *d, unsigned long long fd,
                  unsigned long long cmd, unsigned long long arg);
/* Linux ELF64 pollfd wire format, independent of native fd numbers. */
struct hvf_pollfd { int32_t fd; int16_t events, revents; };
int hvf_fd_poll(struct hvf_descriptors *d, struct hvf_pollfd *fds,
                unsigned count, const struct timespec *timeout);
#endif
