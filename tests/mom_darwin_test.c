#include "mom/darwin.h"
#include "mom/macho.h"

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static unsigned char g_allowed[64];

static int range_check(void *context, uint64_t address, size_t size,
                       int write) {
    (void)context;
    (void)write;
    uint64_t start = (uint64_t)(uintptr_t)g_allowed;
    uint64_t end = start + sizeof(g_allowed);
    return address >= start && size <= end - address;
}

static mom_personality_t *make_personality(uint32_t cpu) {
    mom_personality_config_t config = {
        .guest_cpu_type = cpu,
        .install_stdio = 0,
        .virtual_pid = 4242,
        .check_range = range_check,
        .range_context = NULL,
    };
    mom_personality_t *personality = NULL;
    assert(mom_personality_create(&config, &personality) == MRC_OK);
    assert(personality != NULL);
    return personality;
}

static void test_bsd_write(uint32_t cpu, uint64_t number) {
    mom_personality_t *personality = make_personality(cpu);
    int pipefd[2];
    assert(pipe(pipefd) == 0);
    assert(mom_fd_table_install(mom_personality_fds(personality), pipefd[1],
                                NULL) == 0);
    memset(g_allowed, 0, sizeof(g_allowed));
    memcpy(g_allowed, "hello", 5);

    uint64_t args[8] = {0, (uint64_t)(uintptr_t)g_allowed, 5, 0, 0, 0, 0, 0};
    mom_syscall_result_t result;
    mom_personality_dispatch(personality, number, args, &result);
    assert(result.error == 0);
    assert(result.value == 5);

    char buffer[8] = {0};
    assert(read(pipefd[0], buffer, sizeof(buffer)) == 5);
    assert(memcmp(buffer, "hello", 5) == 0);

    /* Bad guest fd and inaccessible buffer are translated, not forwarded. */
    args[0] = 99;
    mom_personality_dispatch(personality, number, args, &result);
    assert(result.error == EBADF);
    args[0] = 0;
    args[1] = (uint64_t)(uintptr_t)(g_allowed + sizeof(g_allowed));
    mom_personality_dispatch(personality, number, args, &result);
    assert(result.error == EFAULT);

    mom_personality_destroy(personality);
}

static void test_bsd_read(void) {
    mom_personality_t *personality = make_personality(MOM_CPU_TYPE_ARM64);
    int pipefd[2];
    assert(pipe(pipefd) == 0);
    assert(mom_fd_table_install(mom_personality_fds(personality), pipefd[0],
                                NULL) == 0);
    assert(write(pipefd[1], "xyz", 3) == 3);

    uint64_t args[8] = {0, (uint64_t)(uintptr_t)g_allowed, 3, 0, 0, 0, 0, 0};
    mom_syscall_result_t result;
    mom_personality_dispatch(personality, 3, args, &result);
    assert(result.error == 0);
    assert(result.value == 3);
    assert(memcmp(g_allowed, "xyz", 3) == 0);

    /* Readable range is required for the destination. */
    args[1] = (uint64_t)(uintptr_t)(g_allowed + sizeof(g_allowed));
    mom_personality_dispatch(personality, 3, args, &result);
    assert(result.error == EFAULT);

    mom_personality_destroy(personality);
}

static void test_misc(void) {
    mom_personality_t *personality = make_personality(MOM_CPU_TYPE_ARM64);
    uint64_t args[8] = {0};
    mom_syscall_result_t result;

    args[0] = 0;
    mom_personality_dispatch(personality, 20 /* getpid */, args, &result);
    assert(result.value == 4242);

    args[0] = 7;
    mom_personality_dispatch(personality, 1 /* exit */, args, &result);
    assert(result.exited == 1);
    assert(result.exit_code == 7);

    /* Anonymous mmap is real host memory and munmap removes it. */
    uint64_t mmap_args[8] = {0, 4096, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANON, (uint64_t)-1, 0, 0, 0};
    mom_personality_dispatch(personality, 197, mmap_args, &result);
    assert(result.error == 0);
    assert(result.value != 0);
    char *mapped = (char *)(uintptr_t)result.value;
    mapped[0] = 'x';
    assert(mapped[0] == 'x');
    uint64_t munmap_args[8] = {result.value, 4096, 0, 0, 0, 0, 0, 0};
    mom_personality_dispatch(personality, 73 /* munmap */, munmap_args, &result);
    assert(result.error == 0);

    /* Virtual Mach namespace: self/reply ports exist and stay stable. */
    args[0] = args[1] = args[2] = 0;
    mom_personality_dispatch(personality, (uint64_t)(int64_t)-26, args, &result);
    assert(result.is_mach == 1);
    uint64_t reply = result.value;
    assert(reply != 0);
    mom_personality_dispatch(personality, (uint64_t)(int64_t)-28, args, &result);
    uint64_t task = result.value;
    assert(task != 0);
    mom_personality_dispatch(personality, (uint64_t)(int64_t)-28, args, &result);
    assert(result.value == task);

    /* Allocate a receive port through the trap ABI. */
    uint32_t *slot = (uint32_t *)(uintptr_t)g_allowed;
    args[1] = MOM_MACH_PORT_RIGHT_RECEIVE;
    args[2] = (uint64_t)(uintptr_t)slot;
    mom_personality_dispatch(personality, (uint64_t)(int64_t)-16, args, &result);
    assert(result.value == MOM_KERN_SUCCESS);
    uint32_t port = *slot;
    assert(port != 0 && port != reply && port != task);

    /* Add a send right so a message can be queued. */
    args[1] = port;
    args[2] = MOM_MACH_PORT_RIGHT_SEND;
    mom_personality_dispatch(personality, (uint64_t)(int64_t)-21, args, &result);
    assert(result.value == MOM_KERN_SUCCESS);

    mom_mach_msg_header_t *header = (mom_mach_msg_header_t *)(void *)g_allowed;
    memset(g_allowed, 0, sizeof(g_allowed));
    header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_PORT_RIGHT_SEND, 0);
    header->size = sizeof(*header) + 5;
    header->remote_port = port;
    header->id = 77;
    memcpy(header + 1, "ping", 5);
    args[0] = (uint64_t)(uintptr_t)g_allowed;
    args[1] = MOM_MACH_SEND_MSG;
    args[2] = header->size;
    args[3] = 0;
    args[4] = 0;
    mom_personality_dispatch(personality, (uint64_t)(int64_t)-31, args, &result);
    assert(result.value == MOM_MACH_MSG_SUCCESS);

    memset(g_allowed, 0, sizeof(g_allowed));
    args[0] = (uint64_t)(uintptr_t)g_allowed;
    args[1] = MOM_MACH_RCV_MSG;
    args[2] = 0;
    args[3] = sizeof(g_allowed);
    args[4] = port;
    mom_personality_dispatch(personality, (uint64_t)(int64_t)-31, args, &result);
    assert(result.value == MOM_MACH_MSG_SUCCESS);
    assert(header->id == 77);
    assert(memcmp(header + 1, "ping", 5) == 0);

    /* Nothing left in the queue. */
    memset(g_allowed, 0, sizeof(g_allowed));
    mom_personality_dispatch(personality, (uint64_t)(int64_t)-31, args, &result);
    assert(result.value == MOM_MACH_RCV_TIMED_OUT);

    /* Semaphores remain unsupported until a real implementation exists. */
    args[0] = args[1] = 0;
    mom_personality_dispatch(personality, (uint64_t)(int64_t)-33, args, &result);
    assert(result.is_mach == 1);
    assert(result.value == MOM_KERN_NOT_SUPPORTED);

    mom_personality_dispatch(personality, (uint64_t)(int64_t)-999, args,
                             &result);
    assert(result.is_mach == 1);
    assert(result.value == MOM_KERN_INVALID_ARGUMENT);

    /* x86-64 class prefixes normalize to the same BSD and Mach numbers. */
    mom_personality_t *x86 = make_personality(MOM_CPU_TYPE_X86_64);
    args[0] = 0;
    mom_personality_dispatch(x86, 0x100001f, args, &result);
    assert(result.is_mach == 1);
    assert(result.value == MOM_MACH_MSG_SUCCESS);
    mom_personality_destroy(x86);
    mom_personality_destroy(personality);
}

static void test_names(void) {
    assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_ARM64, 4), "write") == 0);
    assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_X86_64, 0x2000004),
                  "write") == 0);
    assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_X86_64, 0x100001f),
                  "mach_msg_trap") == 0);
    assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_ARM64,
                                      (uint64_t)(int64_t)-31),
                  "mach_msg_trap") == 0);
    assert(strcmp(mom_mach_trap_name(-26), "mach_reply_port") == 0);
    assert(strcmp(mom_mach_trap_name(-12345), "?") == 0);
    assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_ARM64, 12345), "?") == 0);
}

int main(void) {
    test_bsd_write(MOM_CPU_TYPE_ARM64, 4);
    test_bsd_write(MOM_CPU_TYPE_X86_64, 0x2000004);
    test_bsd_read();
    test_misc();
    test_names();
    printf("mom_darwin: ok\n");
    return 0;
}
