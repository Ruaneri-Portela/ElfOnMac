#include "mom/mach.h"

#include <stdlib.h>
#include <string.h>

typedef struct mom_mach_port_slot {
    int used;
    uint32_t send_refs;
    uint32_t receive_refs;
    uint32_t send_once_refs;
    uint32_t dead_refs;
    uint32_t queue[MOM_MACH_PORT_QUEUE];
    size_t head;
    size_t count;
} mom_mach_port_slot_t;

typedef struct mom_mach_message {
    int used;
    uint32_t size;
    uint8_t bytes[MOM_MACH_MESSAGE_MAX];
} mom_mach_message_t;

struct mom_mach_space {
    mom_mach_port_slot_t ports[MOM_MACH_PORT_LIMIT];
    mom_mach_message_t messages[MOM_MACH_MESSAGE_POOL];
    uint32_t reply_port;
    uint32_t task_port;
    uint32_t thread_port;
    uint32_t host_port;
};

static mom_mach_port_slot_t *port_for(mom_mach_space_t *space, uint32_t name) {
    if (!space || name == MOM_MACH_PORT_NULL || name > MOM_MACH_PORT_LIMIT)
        return NULL;
    mom_mach_port_slot_t *port = &space->ports[name - 1];
    return port->used ? port : NULL;
}

static uint32_t *refs_for(mom_mach_port_slot_t *port, uint32_t right) {
    if (right & MOM_MACH_RIGHT_SEND) return &port->send_refs;
    if (right & MOM_MACH_RIGHT_RECEIVE) return &port->receive_refs;
    if (right & MOM_MACH_RIGHT_SEND_ONCE) return &port->send_once_refs;
    if (right & MOM_MACH_RIGHT_DEAD_NAME) return &port->dead_refs;
    return NULL;
}

static int slot_empty(const mom_mach_port_slot_t *port) {
    return !port->send_refs && !port->receive_refs && !port->send_once_refs &&
           !port->dead_refs;
}

static void slot_release(mom_mach_space_t *space, mom_mach_port_slot_t *port) {
    if (!slot_empty(port)) return;
    while (port->count) {
        space->messages[port->queue[port->head]].used = 0;
        port->head = (port->head + 1) % MOM_MACH_PORT_QUEUE;
        port->count--;
    }
    memset(port, 0, sizeof(*port));
}

static uint32_t slot_allocate(mom_mach_space_t *space, uint32_t right) {
    if (right != MOM_MACH_RIGHT_RECEIVE && right != MOM_MACH_RIGHT_SEND &&
        right != MOM_MACH_RIGHT_SEND_ONCE && right != MOM_MACH_RIGHT_DEAD_NAME)
        return MOM_MACH_PORT_NULL;
    for (size_t i = 0; i < MOM_MACH_PORT_LIMIT; i++) {
        mom_mach_port_slot_t *port = &space->ports[i];
        if (port->used) continue;
        memset(port, 0, sizeof(*port));
        port->used = 1;
        *refs_for(port, right) = 1;
        return (uint32_t)(i + 1);
    }
    return MOM_MACH_PORT_NULL;
}

mrc_status_t mom_mach_space_create(mom_mach_space_t **out) {
    if (!out) return MRC_ERR_INVALID;
    *out = NULL;
    mom_mach_space_t *space = calloc(1, sizeof(*space));
    if (!space) return MRC_ERR_NOMEM;
    space->reply_port = slot_allocate(space, MOM_MACH_RIGHT_RECEIVE);
    space->task_port = slot_allocate(space, MOM_MACH_RIGHT_SEND);
    space->thread_port = slot_allocate(space, MOM_MACH_RIGHT_SEND);
    space->host_port = slot_allocate(space, MOM_MACH_RIGHT_SEND);
    if (!space->reply_port || !space->task_port || !space->thread_port ||
        !space->host_port) {
        free(space);
        return MRC_ERR_NOMEM;
    }
    *out = space;
    return MRC_OK;
}

void mom_mach_space_destroy(mom_mach_space_t *space) { free(space); }

uint32_t mom_mach_reply_port(mom_mach_space_t *space) {
    return space ? space->reply_port : MOM_MACH_PORT_NULL;
}
uint32_t mom_mach_task_self(mom_mach_space_t *space) {
    return space ? space->task_port : MOM_MACH_PORT_NULL;
}
uint32_t mom_mach_thread_self(mom_mach_space_t *space) {
    return space ? space->thread_port : MOM_MACH_PORT_NULL;
}
uint32_t mom_mach_host_self(mom_mach_space_t *space) {
    return space ? space->host_port : MOM_MACH_PORT_NULL;
}

uint32_t mom_mach_right_from_guest(uint32_t right) {
    switch (right) {
    case MOM_MACH_PORT_RIGHT_SEND: return MOM_MACH_RIGHT_SEND;
    case MOM_MACH_PORT_RIGHT_RECEIVE: return MOM_MACH_RIGHT_RECEIVE;
    case MOM_MACH_PORT_RIGHT_SEND_ONCE: return MOM_MACH_RIGHT_SEND_ONCE;
    case MOM_MACH_PORT_RIGHT_DEAD_NAME: return MOM_MACH_RIGHT_DEAD_NAME;
    default: return MOM_MACH_RIGHT_NONE;
    }
}

uint32_t mom_mach_port_allocate(mom_mach_space_t *space, uint32_t right) {
    if (!space) return MOM_MACH_PORT_NULL;
    return slot_allocate(space, right);
}

int mom_mach_port_deallocate(mom_mach_space_t *space, uint32_t name,
                             uint32_t right) {
    mom_mach_port_slot_t *port = port_for(space, name);
    uint32_t *refs = port ? refs_for(port, right) : NULL;
    if (!refs || !*refs) return MOM_KERN_INVALID_RIGHT;
    (*refs)--;
    slot_release(space, port);
    return MOM_KERN_SUCCESS;
}

int mom_mach_port_mod_refs(mom_mach_space_t *space, uint32_t name,
                           uint32_t right, int delta) {
    mom_mach_port_slot_t *port = port_for(space, name);
    uint32_t *refs = port ? refs_for(port, right) : NULL;
    if (!refs) return MOM_KERN_INVALID_RIGHT;
    if (delta > 0) {
        if (*refs > UINT32_MAX - (uint32_t)delta) return MOM_KERN_UREFS_OVERFLOW;
        *refs += (uint32_t)delta;
    } else if (delta < 0) {
        uint32_t drop = (uint32_t)(-delta);
        if (*refs < drop) return MOM_KERN_INVALID_RIGHT;
        *refs -= drop;
        slot_release(space, port);
    }
    return MOM_KERN_SUCCESS;
}

int mom_mach_port_insert_right(mom_mach_space_t *space, uint32_t name,
                               uint32_t right) {
    mom_mach_port_slot_t *port = port_for(space, name);
    uint32_t *refs = port ? refs_for(port, right) : NULL;
    if (!refs) return MOM_KERN_INVALID_RIGHT;
    if (*refs == UINT32_MAX) return MOM_KERN_UREFS_OVERFLOW;
    (*refs)++;
    return MOM_KERN_SUCCESS;
}

int mom_mach_port_move_member(mom_mach_space_t *space, uint32_t name,
                              uint32_t new_name) {
    mom_mach_port_slot_t *source = port_for(space, name);
    mom_mach_port_slot_t *target = port_for(space, new_name);
    if (!source || !source->receive_refs) return MOM_KERN_INVALID_RIGHT;
    if (!target || target->receive_refs || target->count)
        return MOM_KERN_INVALID_RIGHT;
    target->receive_refs += source->receive_refs;
    source->receive_refs = 0;
    while (source->count) {
        target->queue[(target->head + target->count) % MOM_MACH_PORT_QUEUE] =
            source->queue[source->head];
        target->count++;
        source->head = (source->head + 1) % MOM_MACH_PORT_QUEUE;
        source->count--;
    }
    slot_release(space, source);
    return MOM_KERN_SUCCESS;
}

int mom_mach_port_destruct(mom_mach_space_t *space, uint32_t name,
                           int send_delta, uint32_t right) {
    mom_mach_port_slot_t *port = port_for(space, name);
    if (!port || !refs_for(port, right)) return MOM_KERN_INVALID_RIGHT;
    if (send_delta > 0) {
        uint32_t drop = (uint32_t)send_delta;
        if (port->send_refs < drop) return MOM_KERN_INVALID_RIGHT;
        port->send_refs -= drop;
    }
    int result = mom_mach_port_deallocate(space, name, right);
    return result;
}

int mom_mach_port_has_right(mom_mach_space_t *space, uint32_t name,
                            uint32_t right) {
    mom_mach_port_slot_t *port = port_for(space, name);
    uint32_t *refs = port ? refs_for(port, right) : NULL;
    return refs && *refs ? 1 : 0;
}

int mom_mach_msg_send(mom_mach_space_t *space, const void *message,
                      size_t size) {
    if (!space || !message) return MOM_MACH_SEND_INVALID_DATA;
    if (size < sizeof(mom_mach_msg_header_t)) return MOM_MACH_SEND_MSG_TOO_SMALL;
    mom_mach_msg_header_t header;
    memcpy(&header, message, sizeof(header));
    if (header.size < sizeof(header) || header.size > size ||
        header.size > MOM_MACH_MESSAGE_MAX)
        return MOM_MACH_SEND_MSG_TOO_SMALL;
    mom_mach_port_slot_t *port = port_for(space, header.remote_port);
    if (!port || (!port->send_refs && !port->send_once_refs))
        return MOM_MACH_SEND_INVALID_DEST;
    if (port->count >= MOM_MACH_PORT_QUEUE) return MOM_MACH_SEND_NO_BUFFER;
    int index = -1;
    for (size_t i = 0; i < MOM_MACH_MESSAGE_POOL; i++) {
        if (!space->messages[i].used) {
            index = (int)i;
            break;
        }
    }
    if (index < 0) return MOM_MACH_SEND_NO_BUFFER;
    mom_mach_message_t *slot = &space->messages[index];
    slot->used = 1;
    slot->size = header.size;
    memcpy(slot->bytes, message, header.size);
    port->queue[(port->head + port->count) % MOM_MACH_PORT_QUEUE] =
        (uint32_t)index;
    port->count++;
    if (!port->send_refs) port->send_once_refs--; /* send-once is consumed */
    return MOM_MACH_MSG_SUCCESS;
}

static uint32_t received_disposition(uint32_t disposition) {
    switch (disposition) {
    case MOM_MACH_MSG_TYPE_MAKE_SEND:
        return MOM_MACH_MSG_TYPE_MOVE_SEND;
    case MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE:
        return MOM_MACH_MSG_TYPE_MOVE_SEND_ONCE;
    default:
        return disposition;
    }
}

int mom_mach_msg_receive(mom_mach_space_t *space, uint32_t receive_name,
                         void *buffer, size_t capacity, size_t *received,
                         uint32_t options) {
    if (!space || !buffer || !received ||
        capacity < sizeof(mom_mach_msg_header_t))
        return MOM_MACH_RCV_INVALID_DATA;
    mom_mach_port_slot_t *port = port_for(space, receive_name);
    if (!port || !port->receive_refs) return MOM_MACH_RCV_INVALID_NAME;
    if (!port->count) return MOM_MACH_RCV_TIMED_OUT;
    mom_mach_message_t *slot = &space->messages[port->queue[port->head]];
    mom_mach_msg_header_t *header = buffer;
    if (slot->size > capacity) {
        header->size = slot->size;
        *received = sizeof(*header);
        if (options & MOM_MACH_RCV_LARGE) return MOM_MACH_RCV_TOO_LARGE;
        port->head = (port->head + 1) % MOM_MACH_PORT_QUEUE;
        port->count--;
        slot->used = 0;
        return MOM_MACH_RCV_TOO_LARGE;
    }
    memcpy(buffer, slot->bytes, slot->size);
    uint32_t bits = header->bits;
    uint32_t remote_type = MOM_MACH_MSGH_BITS_REMOTE(bits);
    uint32_t local_type = MOM_MACH_MSGH_BITS_LOCAL(bits);
    uint32_t received_remote_type = received_disposition(local_type);
    uint32_t received_local_type = received_disposition(remote_type);
    header->remote_port = header->local_port;
    header->local_port = receive_name;
    header->bits = (bits & ~0xffffu) | received_remote_type |
                   (received_local_type << 8);
    *received = slot->size;
    port->head = (port->head + 1) % MOM_MACH_PORT_QUEUE;
    port->count--;
    slot->used = 0;
    return MOM_MACH_MSG_SUCCESS;
}

const char *mom_mach_kern_name(int kern_return) {
    switch (kern_return) {
    case MOM_KERN_SUCCESS: return "success";
    case MOM_KERN_NO_SPACE: return "no-space";
    case MOM_KERN_INVALID_ARGUMENT: return "invalid-argument";
    case MOM_KERN_FAILURE: return "failure";
    case MOM_KERN_INVALID_NAME: return "invalid-name";
    case MOM_KERN_INVALID_RIGHT: return "invalid-right";
    case MOM_KERN_UREFS_OVERFLOW: return "urefs-overflow";
    case MOM_KERN_NOT_SUPPORTED: return "not-supported";
    case MOM_MACH_SEND_INVALID_DATA: return "send-invalid-data";
    case MOM_MACH_SEND_INVALID_DEST: return "send-invalid-dest";
    case MOM_MACH_SEND_TIMED_OUT: return "send-timed-out";
    case MOM_MACH_SEND_NO_BUFFER: return "send-no-buffer";
    case MOM_MACH_SEND_MSG_TOO_SMALL: return "send-msg-too-small";
    case MOM_MACH_SEND_INVALID_RIGHT: return "send-invalid-right";
    case MOM_MACH_RCV_INVALID_NAME: return "rcv-invalid-name";
    case MOM_MACH_RCV_TIMED_OUT: return "rcv-timed-out";
    case MOM_MACH_RCV_TOO_LARGE: return "rcv-too-large";
    case MOM_MACH_RCV_INVALID_DATA: return "rcv-invalid-data";
    default: return "?";
    }
}
