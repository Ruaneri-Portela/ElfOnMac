#ifndef MOM_MACH_H
#define MOM_MACH_H

#include <stddef.h>
#include <stdint.h>

#include "mrc/status.h"

/* Guest Mach port namespace.
 *
 * Ports are virtual: no host Mach port is ever exposed to the guest. Rights
 * are counted per name and messages are queued in a bounded in-process pool,
 * so the implementation is usable from the synchronous syscall bridge.
 * The first version is single-threaded and non-blocking. */

#define MOM_MACH_PORT_NULL 0u
#define MOM_MACH_PORT_DEAD 0xffffffffu
#define MOM_MACH_PORT_LIMIT 256
#define MOM_MACH_MESSAGE_MAX 4096
#define MOM_MACH_MESSAGE_POOL 8
#define MOM_MACH_PORT_QUEUE 4

/* kern_return_t subset. */
#define MOM_KERN_SUCCESS 0
#define MOM_KERN_INVALID_ARGUMENT 4
#define MOM_KERN_FAILURE 5
#define MOM_KERN_NO_SPACE 3
#define MOM_KERN_INVALID_NAME 15
#define MOM_KERN_INVALID_RIGHT 17
#define MOM_KERN_UREFS_OVERFLOW 19
#define MOM_KERN_NOT_SUPPORTED 46

/* Mach message errors. */
#define MOM_MACH_MSG_SUCCESS 0
#define MOM_MACH_SEND_INVALID_DATA 0x10000002u
#define MOM_MACH_SEND_INVALID_DEST 0x10000003u
#define MOM_MACH_SEND_TIMED_OUT 0x10000004u
#define MOM_MACH_SEND_NO_BUFFER 0x10000005u
#define MOM_MACH_SEND_MSG_TOO_SMALL 0x10000008u
#define MOM_MACH_SEND_INVALID_RIGHT 0x1000000au
#define MOM_MACH_RCV_INVALID_NAME 0x10004002u
#define MOM_MACH_RCV_TIMED_OUT 0x10004003u
#define MOM_MACH_RCV_TOO_LARGE 0x10004004u
#define MOM_MACH_RCV_INVALID_DATA 0x10004008u

typedef enum mom_mach_right {
    MOM_MACH_RIGHT_NONE = 0,
    MOM_MACH_RIGHT_SEND = 1u << 0,
    MOM_MACH_RIGHT_RECEIVE = 1u << 1,
    MOM_MACH_RIGHT_SEND_ONCE = 1u << 2,
    MOM_MACH_RIGHT_DEAD_NAME = 1u << 3
} mom_mach_right_t;

/* mach_port_right_t values used by the guest ABI. */
enum {
    MOM_MACH_PORT_RIGHT_SEND = 0,
    MOM_MACH_PORT_RIGHT_RECEIVE = 1,
    MOM_MACH_PORT_RIGHT_SEND_ONCE = 2,
    MOM_MACH_PORT_RIGHT_PORT_SET = 3,
    MOM_MACH_PORT_RIGHT_DEAD_NAME = 4,
    MOM_MACH_PORT_RIGHT_LABELHANDLE = 5
};

typedef struct mom_mach_msg_header {
    uint32_t bits;
    uint32_t size;
    uint32_t remote_port;
    uint32_t local_port;
    uint32_t voucher_port;
    int32_t id;
} mom_mach_msg_header_t;

enum {
    MOM_MACH_MSG_TYPE_MOVE_RECEIVE = 16,
    MOM_MACH_MSG_TYPE_MOVE_SEND = 17,
    MOM_MACH_MSG_TYPE_PORT_NAME = 15,
    MOM_MACH_MSG_TYPE_MOVE_SEND_ONCE = 18,
    MOM_MACH_MSG_TYPE_COPY_SEND = 19,
    MOM_MACH_MSG_TYPE_MAKE_SEND = 20,
    MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE = 21
};

#define MOM_MACH_MSGH_BITS(remote, local) \
    (((remote) & 0xffu) | (((local) & 0xffu) << 8))
#define MOM_MACH_MSGH_BITS_REMOTE(bits) ((bits) & 0xffu)
#define MOM_MACH_MSGH_BITS_LOCAL(bits) (((bits) >> 8) & 0xffu)
#define MOM_MACH_MSGH_BITS_COMPLEX 0x80000000u

enum {
    MOM_MACH_MSG_OPTION_NONE = 0,
    MOM_MACH_SEND_MSG = 0x0001,
    MOM_MACH_RCV_MSG = 0x0002,
    MOM_MACH_SEND_TIMEOUT = 0x0010,
    MOM_MACH_SEND_INTERRUPT = 0x0040,
    MOM_MACH_RCV_INTERRUPT = 0x0080,
    MOM_MACH_RCV_TIMEOUT = 0x0100,
    MOM_MACH_RCV_LARGE = 0x0400
};

typedef struct mom_mach_space mom_mach_space_t;

mrc_status_t mom_mach_space_create(mom_mach_space_t **out);
void mom_mach_space_destroy(mom_mach_space_t *space);

uint32_t mom_mach_reply_port(mom_mach_space_t *space);
uint32_t mom_mach_task_self(mom_mach_space_t *space);
uint32_t mom_mach_thread_self(mom_mach_space_t *space);
uint32_t mom_mach_host_self(mom_mach_space_t *space);

/* right is a mom_mach_right_t bit. Returns a port name or MACH_PORT_NULL. */
uint32_t mom_mach_port_allocate(mom_mach_space_t *space, uint32_t right);
int mom_mach_port_deallocate(mom_mach_space_t *space, uint32_t name,
                             uint32_t right);
int mom_mach_port_mod_refs(mom_mach_space_t *space, uint32_t name,
                           uint32_t right, int delta);
int mom_mach_port_insert_right(mom_mach_space_t *space, uint32_t name,
                               uint32_t right);
int mom_mach_port_move_member(mom_mach_space_t *space, uint32_t name,
                              uint32_t new_name);
int mom_mach_port_destruct(mom_mach_space_t *space, uint32_t name,
                           int send_delta, uint32_t right);
int mom_mach_port_has_right(mom_mach_space_t *space, uint32_t name,
                            uint32_t right);

/* Guest ABI right value (mach_port_right_t) to a right bit. */
uint32_t mom_mach_right_from_guest(uint32_t right);

/* Send copies header + payload into the destination port queue.
 * Receive copies one queued message into buffer. */
int mom_mach_msg_send(mom_mach_space_t *space, const void *message,
                      size_t size);
int mom_mach_msg_receive(mom_mach_space_t *space, uint32_t receive_name,
                         void *buffer, size_t capacity, size_t *received,
                         uint32_t options);

const char *mom_mach_kern_name(int kern_return);

#endif
