#ifndef EOM_LOADER_THREAD_POINTER_H
#define EOM_LOADER_THREAD_POINTER_H

/* Host thread-pointer capture and the centered guest TLS shadow. Split out
 * of loader.c. */

void eom_thread_pointer_init(void);

#endif
