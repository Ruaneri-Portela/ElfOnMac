#ifndef EOM_GUEST_PROCESS_H
#define EOM_GUEST_PROCESS_H
/* Linux signal numbers are not Darwin signal numbers. -1 means unsupported. */
int eom_signal_to_host(int sig);
int eom_signal_from_host(int sig);
int eom_wait_options(int linux_options,int *host_options);
int eom_wait_status(int host_status);
#endif
