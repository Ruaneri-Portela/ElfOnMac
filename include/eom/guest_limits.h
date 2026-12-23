#ifndef EOM_GUEST_LIMITS_H
#define EOM_GUEST_LIMITS_H
#include <sys/types.h>
/* Cumulative launch budgets are inherited by fork and loader exec.
 * They are intentional safety limits, not a security boundary. */
int eom_session_init(void);
int eom_session_fd(void);
int eom_thread_reserve(void);
void eom_thread_refund(void);
pid_t eom_guest_fork(void);
/* Arma a morte em cascata do processo filho quando o pai (da sessao)
 * termina. Chamar logo apos fork/clone no processo filho. */
void eom_watch_parent(void);
void eom_guest_reaped(pid_t pid);
int eom_guest_kill(pid_t pid,int sig);
/* 1 se o pid pertence a arvore de processos desta sessao; sem sessao
 * (execucao nativa isolada) qualquer pid e visivel. */
int eom_guest_pid_visible(pid_t pid);
#endif
