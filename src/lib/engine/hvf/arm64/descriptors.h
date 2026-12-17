#ifndef EOM_HVF_DESCRIPTORS_H
#define EOM_HVF_DESCRIPTORS_H
#define HVF_FD_MAX 256
struct hvf_descriptors { int host[HVF_FD_MAX]; };
void hvf_fd_init(struct hvf_descriptors *d);
void hvf_fd_destroy(struct hvf_descriptors *d);
int hvf_fd_get(const struct hvf_descriptors *d, unsigned long long fd);
/* Takes ownership on success only. */
int hvf_fd_adopt(struct hvf_descriptors *d, int host);
int hvf_fd_close(struct hvf_descriptors *d, unsigned long long fd);
int hvf_fd_dup(struct hvf_descriptors *d, unsigned long long fd);
int hvf_fd_dup3(struct hvf_descriptors *d, unsigned long long oldfd,
                unsigned long long newfd, unsigned long long flags);
int hvf_fd_pipe(struct hvf_descriptors *d, int out[2], unsigned long long flags);
#endif
