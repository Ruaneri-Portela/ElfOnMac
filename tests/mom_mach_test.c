#include "mom/mach.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static mom_mach_msg_header_t *message(uint8_t *buffer, uint32_t remote,
                                      uint32_t size, int32_t id) {
    mom_mach_msg_header_t *header = (mom_mach_msg_header_t *)(void *)buffer;
    memset(buffer, 0, size);
    header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_MOVE_SEND, 0);
    header->size = size;
    header->remote_port = remote;
    header->id = id;
    return header;
}

int main(void) {
    mom_mach_space_t *space = NULL;
    assert(mom_mach_space_create(&space) == MRC_OK);
    uint32_t reply = mom_mach_reply_port(space);
    uint32_t task = mom_mach_task_self(space);
    uint32_t thread = mom_mach_thread_self(space);
    uint32_t host = mom_mach_host_self(space);
    assert(reply && task && thread && host);
    assert(reply != task && task != thread && thread != host);

    uint32_t port = mom_mach_port_allocate(space, MOM_MACH_RIGHT_RECEIVE);
    assert(port != 0);
    assert(mom_mach_port_has_right(space, port, MOM_MACH_RIGHT_RECEIVE));
    assert(mom_mach_port_insert_right(space, port, MOM_MACH_RIGHT_SEND) ==
           MOM_KERN_SUCCESS);
    assert(mom_mach_port_has_right(space, port, MOM_MACH_RIGHT_SEND));

    uint8_t buffer[256];
    uint8_t received_buffer[256];
    size_t received = 0;
    message(buffer, port, sizeof(mom_mach_msg_header_t) + 4, 11);
    memcpy(buffer + sizeof(mom_mach_msg_header_t), "data", 4);
    assert(mom_mach_msg_send(space, buffer, sizeof(mom_mach_msg_header_t) + 4) ==
           MOM_MACH_MSG_SUCCESS);
    assert(mom_mach_msg_receive(space, port, received_buffer,
                                sizeof(received_buffer), &received,
                                MOM_MACH_RCV_MSG) == MOM_MACH_MSG_SUCCESS);
    assert(received == sizeof(mom_mach_msg_header_t) + 4);
    mom_mach_msg_header_t *header = (mom_mach_msg_header_t *)(void *)received_buffer;
    assert(header->remote_port == 0);
    assert(header->local_port == port);
    assert(MOM_MACH_MSGH_BITS_REMOTE(header->bits) == 0);
    assert(MOM_MACH_MSGH_BITS_LOCAL(header->bits) ==
           MOM_MACH_MSG_TYPE_MOVE_SEND);
    assert(header->id == 11);
    assert(memcmp(received_buffer + sizeof(*header), "data", 4) == 0);

    /* Empty queue and an invalid receive name. */
    assert(mom_mach_msg_receive(space, port, received_buffer,
                                sizeof(received_buffer), &received,
                                MOM_MACH_RCV_MSG) == MOM_MACH_RCV_TIMED_OUT);
    assert(mom_mach_msg_receive(space, task, received_buffer,
                                sizeof(received_buffer), &received,
                                MOM_MACH_RCV_MSG) == MOM_MACH_RCV_INVALID_NAME);

    /* Queue depth is bounded. */
    for (int i = 0; i < MOM_MACH_PORT_QUEUE; i++) {
        message(buffer, port, sizeof(mom_mach_msg_header_t), 100 + i);
        assert(mom_mach_msg_send(space, buffer, sizeof(mom_mach_msg_header_t)) ==
               MOM_MACH_MSG_SUCCESS);
    }
    message(buffer, port, sizeof(mom_mach_msg_header_t), 200);
    assert(mom_mach_msg_send(space, buffer, sizeof(mom_mach_msg_header_t)) ==
           MOM_MACH_SEND_NO_BUFFER);

    /* Too-large receive keeps the message when MACH_RCV_LARGE is requested. */
    for (int i = 0; i < MOM_MACH_PORT_QUEUE; i++)
        assert(mom_mach_msg_receive(space, port, received_buffer,
                                    sizeof(received_buffer), &received,
                                    MOM_MACH_RCV_MSG) == MOM_MACH_MSG_SUCCESS);
    message(buffer, port, 100, 300);
    assert(mom_mach_msg_send(space, buffer, 100) == MOM_MACH_MSG_SUCCESS);
    uint8_t small[32];
    memset(small, 0, sizeof(small));
    assert(mom_mach_msg_receive(space, port, small, sizeof(small), &received,
                                MOM_MACH_RCV_MSG | MOM_MACH_RCV_LARGE) ==
           MOM_MACH_RCV_TOO_LARGE);
    assert(((mom_mach_msg_header_t *)(void *)small)->size == 100);
    assert(mom_mach_msg_receive(space, port, received_buffer,
                                sizeof(received_buffer), &received,
                                MOM_MACH_RCV_MSG) == MOM_MACH_MSG_SUCCESS);
    assert(received == 100);

    /* Dropping the send right makes the destination invalid. */
    assert(mom_mach_port_mod_refs(space, port, MOM_MACH_RIGHT_SEND, -1) ==
           MOM_KERN_SUCCESS);
    message(buffer, port, sizeof(mom_mach_msg_header_t), 400);
    assert(mom_mach_msg_send(space, buffer, sizeof(mom_mach_msg_header_t)) ==
           MOM_MACH_SEND_INVALID_DEST);

    /* Moving a receive right between names. */
    uint32_t target = mom_mach_port_allocate(space, MOM_MACH_RIGHT_SEND);
    assert(target != 0);
    assert(mom_mach_port_move_member(space, port, target) == MOM_KERN_SUCCESS);
    assert(mom_mach_port_has_right(space, target, MOM_MACH_RIGHT_RECEIVE));
    assert(!mom_mach_port_has_right(space, port, MOM_MACH_RIGHT_RECEIVE));

    assert(mom_mach_port_deallocate(space, target, MOM_MACH_RIGHT_RECEIVE) ==
           MOM_KERN_SUCCESS);
    assert(mom_mach_port_deallocate(space, target, MOM_MACH_RIGHT_SEND) ==
           MOM_KERN_SUCCESS);
    assert(mom_mach_port_deallocate(space, target, MOM_MACH_RIGHT_SEND) ==
           MOM_KERN_INVALID_RIGHT);

    mom_mach_space_destroy(space);
    printf("mom_mach: ok\n");
    return 0;
}
