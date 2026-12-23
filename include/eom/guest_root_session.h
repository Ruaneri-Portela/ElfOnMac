#ifndef EOM_GUEST_ROOT_SESSION_H
#define EOM_GUEST_ROOT_SESSION_H

#include <sys/types.h>

/* Shared process visibility for independent launcher sessions using one root. */
#define EOM_ROOT_SESSION_PIDS 4096
int eom_root_session_open(const char *root);
void eom_root_session_close(void);
int eom_root_pid_visible(pid_t pid);
int eom_root_pid_add(pid_t pid);
void eom_root_pid_remove(pid_t pid);
/* Copia para out os PIDs vivos registrados nesta raiz (validados por token
 * de inicio). Devolve a quantidade copiada, no maximo max. */
size_t eom_root_pid_list(pid_t *out, size_t max);
/* Envia sig a todos os processos vivos registrados na raiz (ou em todas as
 * sessoes de raiz do usuario quando root == NULL), sem atingir o proprio
 * processo. Devolve quantos sinais foram entregues, ou -1 em erro. */
int eom_root_session_kill(const char *root, int sig);

#endif
