#ifndef MRC_PERSONALITY_H
#define MRC_PERSONALITY_H

#include <stdint.h>

#include "mrc/status.h"

/* Operating-system personality interface (Linux for EOM, Darwin for MOM).
 * A personality translates the guest ABI; it never talks to the execution
 * engine directly, so the same guest ABI can run on native, FEX or HVF. */

typedef enum mrc_personality_kind {
    MRC_PERSONALITY_LINUX = 0,
    MRC_PERSONALITY_DARWIN
} mrc_personality_kind_t;

typedef struct mrc_guest_process mrc_guest_process_t;
typedef struct mrc_guest_thread mrc_guest_thread_t;

typedef struct mrc_syscall_frame {
    uint32_t number;
    uint64_t arguments[6];
    uint64_t return_value;
    int32_t error; /* 0 on success, else a portable status error */
} mrc_syscall_frame_t;

/* A syscall may need more than an integer return: restarting a call,
 * changing flags or redirecting execution are all part of the ABI. */
typedef struct mrc_syscall_result {
    mrc_status_t status;
    int restart;
    int set_return;
    int redirect;
    uint64_t redirect_pc;
} mrc_syscall_result_t;

typedef struct mrc_personality_ops {
    const char *name;
    mrc_personality_kind_t kind;
    mrc_status_t (*initialize_process)(void *context, mrc_guest_process_t *process);
    mrc_syscall_result_t (*handle_syscall)(void *context,
                                           mrc_guest_thread_t *thread,
                                           mrc_syscall_frame_t *frame);
    void (*handle_exception)(void *context, mrc_guest_thread_t *thread,
                             int host_signal, void *host_context);
    mrc_status_t (*initialize_tls)(void *context, mrc_guest_thread_t *thread);
    void (*destroy)(void *context);
} mrc_personality_ops_t;

typedef struct mrc_guest_personality {
    const mrc_personality_ops_t *ops;
    void *context;
} mrc_guest_personality_t;

static inline const char *mrc_personality_name(
    const mrc_guest_personality_t *personality) {
    return personality && personality->ops && personality->ops->name
               ? personality->ops->name
               : "?";
}

#endif
