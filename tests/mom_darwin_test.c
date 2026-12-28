#include "mom/darwin.h"
#include "mom/macho.h"

#include <assert.h>
#include <errno.h>
#include <mach/vm_prot.h>
#include <mach/vm_statistics.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>

static unsigned char g_allowed[128];

static int range_check(void *context, uint64_t address, size_t size, int write) {
  (void)context;
  (void)write;
  uint64_t start = (uint64_t)(uintptr_t)g_allowed;
  uint64_t end = start + sizeof(g_allowed);
  return address >= start && address <= end && size <= end - address;
}

static mom_personality_t *make_personality(uint32_t cpu) {
  mom_personality_config_t config = {
      .guest_cpu_type = cpu,
      .install_stdio = 0,
      .virtual_pid = 4242,
      .guest_stack_top = (uint64_t)(uintptr_t)(g_allowed + sizeof(g_allowed)),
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
  assert(mom_fd_table_install(mom_personality_fds(personality), pipefd[1], NULL) == 0);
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
  args[1] = UINT64_MAX;
  mom_personality_dispatch(personality, number, args, &result);
  assert(result.error == EFAULT);
  close(pipefd[0]);

  mom_personality_destroy(personality);
}

static void test_bsd_read(void) {
  mom_personality_t *personality = make_personality(MOM_CPU_TYPE_ARM64);
  int pipefd[2];
  assert(pipe(pipefd) == 0);
  assert(mom_fd_table_install(mom_personality_fds(personality), pipefd[0], NULL) == 0);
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

static void test_bsd_sysctl(void) {
  mom_personality_t *personality = make_personality(MOM_CPU_TYPE_X86_64);
  int mib[2] = {CTL_HW, HW_MACHINE};
  memcpy(g_allowed, mib, sizeof(mib));
  size_t capacity = 16;
  memcpy(g_allowed + 32, &capacity, sizeof(capacity));
  uint64_t args[8] = {
      (uint64_t)(uintptr_t)g_allowed,
      2,
      (uint64_t)(uintptr_t)(g_allowed + 16),
      (uint64_t)(uintptr_t)(g_allowed + 32),
      0,
      0,
      0,
      0,
  };
  mom_syscall_result_t result;
  mom_personality_dispatch(personality, 0x20000ca, args, &result);
  assert(result.error == 0);
  assert(strcmp((const char *)(g_allowed + 16), "x86_64") == 0);
  memcpy(&capacity, g_allowed + 32, sizeof(capacity));
  assert(capacity == sizeof("x86_64"));

  int stack_mib[2] = {CTL_KERN, KERN_USRSTACK64};
  memcpy(g_allowed, stack_mib, sizeof(stack_mib));
  capacity = sizeof(uint64_t);
  memcpy(g_allowed + 32, &capacity, sizeof(capacity));
  memset(g_allowed + 16, 0, sizeof(uint64_t));
  args[0] = (uint64_t)(uintptr_t)g_allowed;
  mom_personality_dispatch(personality, 0x20000ca, args, &result);
  uint64_t stack_top = 0;
  memcpy(&stack_top, g_allowed + 16, sizeof(stack_top));
  assert(result.error == 0);
  assert(stack_top == (uint64_t)(uintptr_t)(g_allowed + sizeof(g_allowed)));
  memcpy(&capacity, g_allowed + 32, sizeof(capacity));
  assert(capacity == sizeof(uint64_t));
  capacity = sizeof(uint32_t);
  memcpy(g_allowed + 32, &capacity, sizeof(capacity));
  mom_personality_dispatch(personality, 0x20000ca, args, &result);
  assert(result.error == ENOMEM);

  args[0] = (uint64_t)(uintptr_t)(g_allowed + sizeof(g_allowed));
  mom_personality_dispatch(personality, 0x20000ca, args, &result);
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

  const uint32_t unsupported[] = {2, 59, 37};
  for (size_t i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); i++) {
    mom_personality_dispatch(personality, unsupported[i], args, &result);
    assert(result.error == ENOSYS);
  }

  args[0] = 7;
  mom_personality_dispatch(personality, 1 /* exit */, args, &result);
  assert(result.exited == 1);
  assert(result.exit_code == 7);

  /* Anonymous mmap is real host memory and munmap removes it. */
  uint64_t mmap_args[8] = {0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, (uint64_t)-1, 0,
                           0, 0};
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

  /* Construct a virtual reply port using the Darwin trap ABI. */
  typedef struct {
    uint32_t flags;
    uint32_t qlimit;
    uint64_t reserved[2];
  } test_mach_port_options_t;
  test_mach_port_options_t options = {.flags = 0x1000};
  memset(g_allowed, 0, sizeof(g_allowed));
  memcpy(g_allowed, &options, sizeof(options));
  uint32_t *constructed_name = (uint32_t *)(void *)(g_allowed + 32);
  args[0] = task;
  args[1] = (uint64_t)(uintptr_t)g_allowed;
  args[2] = 0;
  args[3] = (uint64_t)(uintptr_t)constructed_name;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-24, args, &result);
  assert(result.value == MOM_KERN_SUCCESS);
  uint32_t constructed_port = *constructed_name;
  assert(constructed_port != 0);
  assert(mom_mach_port_has_right(mom_personality_mach_space(personality),
                                 constructed_port, MOM_MACH_RIGHT_RECEIVE));

  options.flags |= 0x10; /* MPO_INSERT_SEND_RIGHT */
  memcpy(g_allowed, &options, sizeof(options));
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-24, args, &result);
  assert(result.value == MOM_KERN_SUCCESS);
  constructed_port = *constructed_name;
  assert(mom_mach_port_has_right(mom_personality_mach_space(personality),
                                 constructed_port, MOM_MACH_RIGHT_SEND));

  /* Reject unsupported guard semantics and invalid output pointers. */
  options.flags = 1;
  memcpy(g_allowed, &options, sizeof(options));
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-24, args, &result);
  assert(result.value == MOM_KERN_INVALID_ARGUMENT);
  options.flags = 0x1000;
  memcpy(g_allowed, &options, sizeof(options));
  args[3] = (uint64_t)(uintptr_t)(g_allowed + sizeof(g_allowed));
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-24, args, &result);
  assert(result.value == MOM_KERN_INVALID_ARGUMENT);

  /* Add a send right so a message can be queued. */
  args[1] = port;
  args[2] = MOM_MACH_PORT_RIGHT_SEND;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-21, args, &result);
  assert(result.value == MOM_KERN_SUCCESS);

  mom_mach_msg_header_t *header = (mom_mach_msg_header_t *)(void *)g_allowed;
  memset(g_allowed, 0, sizeof(g_allowed));
  header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_MOVE_SEND, 0);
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
  assert(header->remote_port == 0);
  assert(header->local_port == port);
  assert(MOM_MACH_MSGH_BITS_REMOTE(header->bits) == 0);
  assert(MOM_MACH_MSGH_BITS_LOCAL(header->bits) ==
         MOM_MACH_MSG_TYPE_MOVE_SEND);
  assert(memcmp(header + 1, "ping", 5) == 0);

  /* The packed mach_msg2 ABI sends and receives through the same virtual port. */
  memset(g_allowed, 0, sizeof(g_allowed));
  header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_MOVE_SEND, 0);
  header->size = sizeof(*header) + 4;
  header->remote_port = port;
  header->id = 88;
  memcpy(header + 1, "pong", 4);
  uint64_t msg2_args[8] = {
      (uint64_t)(uintptr_t)g_allowed,
      (uint64_t)0x2 << 32 | MOM_MACH_SEND_MSG,
      (uint64_t)header->size << 32 | header->bits,
      port,
      (uint64_t)(uint32_t)header->id << 32,
      0,
      0,
      0,
  };
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-47, msg2_args,
                           &result);
  assert(result.value == MOM_MACH_MSG_SUCCESS);
  memset(g_allowed, 0, sizeof(g_allowed));
  msg2_args[1] = MOM_MACH_RCV_MSG;
  msg2_args[5] = (uint64_t)port << 32;
  msg2_args[6] = sizeof(g_allowed);
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-47, msg2_args,
                           &result);
  assert(result.value == MOM_MACH_MSG_SUCCESS);
  assert(header->id == 88);
  assert(header->remote_port == 0);
  assert(header->local_port == port);
  assert(MOM_MACH_MSGH_BITS_REMOTE(header->bits) == 0);
  assert(MOM_MACH_MSGH_BITS_LOCAL(header->bits) ==
         MOM_MACH_MSG_TYPE_MOVE_SEND);
  assert(memcmp(header + 1, "pong", 4) == 0);

  /* The host_info priority RPC is answered from native host information. */
  memset(g_allowed, 0, sizeof(g_allowed));
  uint32_t reply_port =
      mom_mach_port_allocate(mom_personality_mach_space(personality),
                             MOM_MACH_RIGHT_RECEIVE);
  assert(reply_port != 0);
  header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_COPY_SEND,
                                    MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE);
  header->size = sizeof(*header) + 16;
  header->remote_port = mom_mach_host_self(
      mom_personality_mach_space(personality));
  header->local_port = reply_port;
  header->id = 200;
  const uint8_t host_info_request[16] = {
      0, 0, 0, 0, 1, 0, 0, 0, 5, 0, 0, 0, 8, 0, 0, 0};
  memcpy(header + 1, host_info_request, sizeof(host_info_request));
  msg2_args[1] = (uint64_t)0x2 << 32 | MOM_MACH_SEND_MSG | MOM_MACH_RCV_MSG;
  msg2_args[2] = (uint64_t)header->size << 32 | header->bits;
  msg2_args[3] = (uint64_t)reply_port << 32 | header->remote_port;
  msg2_args[4] = (uint64_t)(uint32_t)header->id << 32;
  msg2_args[5] = (uint64_t)reply_port << 32;
  msg2_args[6] = sizeof(g_allowed);
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-47, msg2_args,
                           &result);
  assert(result.value == MOM_MACH_MSG_SUCCESS);
  assert(header->id == 300);
  assert(header->size == 72);
  assert(header->remote_port == 0);
  assert(header->local_port == reply_port);
  assert(MOM_MACH_MSGH_BITS_REMOTE(header->bits) == 0);
  assert(MOM_MACH_MSGH_BITS_LOCAL(header->bits) ==
         MOM_MACH_MSG_TYPE_MOVE_SEND_ONCE);
  int32_t host_info_result = -1;
  memcpy(&host_info_result, g_allowed + sizeof(*header) + 8,
         sizeof(host_info_result));
  assert(host_info_result == MOM_KERN_SUCCESS);

  /* libSystem registers guest restartable ranges with its virtual task port. */
  memset(g_allowed, 0, sizeof(g_allowed));
  header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_COPY_SEND,
                                    MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE);
  header->size = sizeof(*header) + sizeof(uint64_t);
  header->remote_port = (uint32_t)task;
  header->local_port = reply_port;
  header->id = 8000;
  msg2_args[1] = (uint64_t)0x2 << 32 | MOM_MACH_SEND_MSG | MOM_MACH_RCV_MSG;
  msg2_args[2] = (uint64_t)header->size << 32 | header->bits;
  msg2_args[3] = (uint64_t)reply_port << 32 | header->remote_port;
  msg2_args[4] = (uint64_t)(uint32_t)header->id << 32;
  msg2_args[5] = (uint64_t)reply_port << 32;
  msg2_args[6] = sizeof(g_allowed);
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-47, msg2_args,
                           &result);
  assert(result.value == MOM_MACH_MSG_SUCCESS);
  assert(header->id == 8100);
  assert(header->size == 36);
  int32_t restartable_result = -1;
  memcpy(&restartable_result, g_allowed + sizeof(*header) + sizeof(uint64_t),
         sizeof(restartable_result));
  assert(restartable_result == MOM_KERN_SUCCESS);

  memset(g_allowed, 0, sizeof(g_allowed));
  header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_COPY_SEND,
                                    MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE);
  header->size = sizeof(*header);
  header->remote_port = (uint32_t)task;
  header->local_port = reply_port;
  header->id = 8001;
  msg2_args[2] = (uint64_t)header->size << 32 | header->bits;
  msg2_args[3] = (uint64_t)reply_port << 32 | header->remote_port;
  msg2_args[4] = (uint64_t)(uint32_t)header->id << 32;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-47, msg2_args,
                           &result);
  assert(result.value == MOM_MACH_MSG_SUCCESS);
  assert(header->id == 8101);
  assert(header->size == 36);
  memcpy(&restartable_result, g_allowed + sizeof(*header) + sizeof(uint64_t),
         sizeof(restartable_result));
  assert(restartable_result == MOM_KERN_SUCCESS);

  /* host_get_clock_service returns a virtual clock port with working time RPCs. */
  memset(g_allowed, 0, sizeof(g_allowed));
  header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_COPY_SEND,
                                    MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE);
  header->size = sizeof(*header) + 12;
  header->remote_port = mom_mach_host_self(
      mom_personality_mach_space(personality));
  header->local_port = reply_port;
  header->id = 206;
  const uint8_t clock_service_request[12] = {
      0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
  memcpy(header + 1, clock_service_request, sizeof(clock_service_request));
  msg2_args[2] = (uint64_t)header->size << 32 | header->bits;
  msg2_args[3] = (uint64_t)reply_port << 32 | header->remote_port;
  msg2_args[4] = (uint64_t)(uint32_t)header->id << 32;
  msg2_args[5] = (uint64_t)reply_port << 32;
  msg2_args[6] = sizeof(g_allowed);
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-47, msg2_args,
                           &result);
  assert(result.value == MOM_MACH_MSG_SUCCESS);
  assert(header->id == 306);
  assert(header->size == 40);
  assert(header->remote_port == 0);
  assert(header->local_port == reply_port);
  assert(MOM_MACH_MSGH_BITS_REMOTE(header->bits) == 0);
  assert(MOM_MACH_MSGH_BITS_LOCAL(header->bits) ==
         MOM_MACH_MSG_TYPE_MOVE_SEND_ONCE);
  assert((header->bits & MOM_MACH_MSGH_BITS_COMPLEX) != 0);
  uint32_t descriptor_count = 0;
  uint32_t clock_port = 0;
  memcpy(&descriptor_count, g_allowed + sizeof(*header),
         sizeof(descriptor_count));
  memcpy(&clock_port, g_allowed + sizeof(*header) + 4, sizeof(clock_port));
  assert(descriptor_count == 1);
  assert(clock_port != 0);
  assert(g_allowed[sizeof(*header) + 15] == 0);

  memset(g_allowed, 0, sizeof(g_allowed));
  header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_COPY_SEND,
                                    MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE);
  header->size = sizeof(*header);
  header->remote_port = clock_port;
  header->local_port = reply_port;
  header->id = 1000;
  msg2_args[2] = (uint64_t)header->size << 32 | header->bits;
  msg2_args[3] = (uint64_t)reply_port << 32 | header->remote_port;
  msg2_args[4] = (uint64_t)(uint32_t)header->id << 32;
  msg2_args[5] = (uint64_t)reply_port << 32;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-47, msg2_args,
                           &result);
  assert(result.value == MOM_MACH_MSG_SUCCESS);
  assert(header->id == 1100);
  assert(header->size == 44);
  int32_t clock_result = -1;
  int32_t clock_seconds = 0;
  int32_t clock_nanoseconds = -1;
  memcpy(&clock_result, g_allowed + sizeof(*header) + 8,
         sizeof(clock_result));
  memcpy(&clock_seconds, g_allowed + sizeof(*header) + 12,
         sizeof(clock_seconds));
  memcpy(&clock_nanoseconds, g_allowed + sizeof(*header) + 16,
         sizeof(clock_nanoseconds));
  assert(clock_result == MOM_KERN_SUCCESS);
  assert(clock_seconds > 0);
  assert(clock_nanoseconds >= 0 && clock_nanoseconds < 1000000000);

  /* semaphore_create returns a send right to a virtual semaphore port. */
  memset(g_allowed, 0, sizeof(g_allowed));
  header->bits = MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_COPY_SEND,
                                    MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE);
  header->size = sizeof(*header) + 16;
  header->remote_port =
      mom_mach_task_self(mom_personality_mach_space(personality));
  header->local_port = reply_port;
  header->id = 3418;
  const uint8_t semaphore_request[16] = {
      0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0};
  memcpy(header + 1, semaphore_request, sizeof(semaphore_request));
  msg2_args[2] = (uint64_t)header->size << 32 | header->bits;
  msg2_args[3] = (uint64_t)reply_port << 32 | header->remote_port;
  msg2_args[4] = (uint64_t)(uint32_t)header->id << 32;
  msg2_args[5] = (uint64_t)reply_port << 32;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-47, msg2_args,
                           &result);
  assert(result.value == MOM_MACH_MSG_SUCCESS);
  assert(header->id == 3518);
  assert(header->size == 40);
  assert((header->bits & MOM_MACH_MSGH_BITS_COMPLEX) != 0);
  descriptor_count = 0;
  uint32_t semaphore_port = 0;
  memcpy(&descriptor_count, g_allowed + sizeof(*header),
         sizeof(descriptor_count));
  memcpy(&semaphore_port, g_allowed + sizeof(*header) + 4,
         sizeof(semaphore_port));
  assert(descriptor_count == 1);
  assert(semaphore_port != 0);

  uint64_t self_args[8] = {0};
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-29, self_args,
                           &result);
  uint32_t host_self_port = (uint32_t)result.value;
  assert(host_self_port == mom_mach_host_self(
                               mom_personality_mach_space(personality)));
  self_args[0] = task;
  self_args[1] = host_self_port;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-18, self_args,
                           &result);
  assert(result.value == MOM_KERN_SUCCESS);
  assert(mom_mach_port_has_right(mom_personality_mach_space(personality),
                                 host_self_port, MOM_MACH_RIGHT_SEND));

  /* Nothing left in the queue. */
  memset(g_allowed, 0, sizeof(g_allowed));
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-31, args, &result);
  assert(result.value == MOM_MACH_RCV_TIMED_OUT);

  /* mach_port_deallocate_trap takes only target and name. */
  args[0] = task;
  args[1] = port;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-18, args, &result);
  assert(result.value == MOM_KERN_SUCCESS);
  assert(!mom_mach_port_has_right(mom_personality_mach_space(personality),
                                  port, MOM_MACH_RIGHT_SEND));

  /* Semaphores remain unsupported until a real implementation exists. */
  args[0] = args[1] = 0;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-33, args, &result);
  assert(result.is_mach == 1);
  assert(result.value == MOM_KERN_NOT_SUPPORTED);

  mom_personality_dispatch(personality, (uint64_t)(int64_t)-999, args, &result);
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
  assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_X86_64, 0x2000004), "write") == 0);
  assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_X86_64, 0x200016e),
                "bsdthread_register") == 0);
  assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_X86_64, 0x100001f), "mach_msg_trap") == 0);
  assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_ARM64, (uint64_t)(int64_t)-31),
                "mach_msg_trap") == 0);
  assert(strcmp(mom_mach_trap_name(-26), "mach_reply_port") == 0);
  assert(strcmp(mom_mach_trap_name(-12345), "?") == 0);
  assert(strcmp(mom_bsd_syscall_name(MOM_CPU_TYPE_ARM64, 12345), "?") == 0);
}

static void test_thread_syscalls(void) {
  mom_personality_t *personality = make_personality(MOM_CPU_TYPE_X86_64);
  mom_syscall_result_t result;
  uint64_t args[8] = {0x1000, 1, 0, 0, 0, 0, 0, 0};

  mom_personality_dispatch(personality, 0x200016e, args, &result);
  assert(result.error == 0);
  assert(result.value == 0);

  args[0] = 0;
  mom_personality_dispatch(personality, 0x200016e, args, &result);
  assert(result.error == EINVAL);

  args[0] = 0x1000;
  mom_personality_dispatch(personality, 0x20001de, args, &result);
  assert(result.error == 0);
  assert(result.value == 0);

  args[1] = 0;
  mom_personality_dispatch(personality, 0x20001de, args, &result);
  assert(result.error == 0);
  assert(result.value == 0);

  args[0] = SIG_BLOCK;
  args[1] = 1;
  mom_personality_dispatch(personality, 0x2000149, args, &result);
  assert(result.error == EFAULT);

  sigset_t empty_set;
  sigemptyset(&empty_set);
  memcpy(g_allowed, &empty_set, sizeof(empty_set));
  args[0] = SIG_BLOCK;
  args[1] = (uint64_t)(uintptr_t)g_allowed;
  args[2] = 0;
  mom_personality_dispatch(personality, 0x2000149, args, &result);
  assert(result.error == 0);
  assert(result.value == 0);

  mom_personality_destroy(personality);
}

static void test_vm_map_trap(void) {
  mom_personality_t *personality = make_personality(MOM_CPU_TYPE_ARM64);
  uint64_t args[8] = {
      mom_mach_task_self(mom_personality_mach_space(personality)),
      (uint64_t)(uintptr_t)g_allowed,
      4096,
      0,
      VM_FLAGS_ANYWHERE,
      VM_PROT_READ | VM_PROT_WRITE,
  };
  mom_syscall_result_t result;

  memset(g_allowed, 0, sizeof(g_allowed));
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-15, args, &result);
  assert(result.is_mach == 1);
  assert(result.value == MOM_KERN_SUCCESS);

  uint64_t mapped_address = 0;
  memcpy(&mapped_address, g_allowed, sizeof(mapped_address));
  assert(mapped_address != 0);
  *(char *)(uintptr_t)mapped_address = 'm';
  assert(*(char *)(uintptr_t)mapped_address == 'm');

  args[1] = mapped_address;
  args[2] = 4096;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-12, args, &result);
  assert(result.value == MOM_KERN_SUCCESS);

  args[0] = 0;
  args[1] = (uint64_t)(uintptr_t)g_allowed;
  mom_personality_dispatch(personality, (uint64_t)(int64_t)-15, args, &result);
  assert(result.value == MOM_MACH_SEND_INVALID_DEST);
  mom_personality_destroy(personality);
}

int main(void) {
  test_bsd_write(MOM_CPU_TYPE_ARM64, 4);
  test_bsd_write(MOM_CPU_TYPE_X86_64, 0x2000004);
  test_bsd_read();
  test_bsd_sysctl();
  test_misc();
  test_names();
  test_thread_syscalls();
  test_vm_map_trap();
  printf("mom_darwin: ok\n");
  return 0;
}
