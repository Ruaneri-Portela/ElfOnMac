#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#include "mom/trap.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

#define MOM_CARRY_MASK UINT32_C(1) << 29 /* arm64 CPSR.C */
#define MOM_X86_CF UINT64_C(1)

static mom_personality_t *g_personality;
static unsigned char g_alt_stack[128 * 1024];

static void encode_result(mom_syscall_result_t *result, uint64_t *value,
                          int *carry)
{
    *carry = 0;
    if (result->is_mach) {
        *value = (uint64_t)result->value;
        return;
    }
    if (result->error) {
        *value = (uint64_t)result->error;
        *carry = 1;
    } else {
        *value = (uint64_t)result->value;
    }
}

static void trap_handler(int signal, siginfo_t *info, void *context)
{
    (void)signal;
    (void)info;
    mom_personality_t *personality = g_personality;
    if (!personality) return;

    ucontext_t *uc = context;
#if defined(__aarch64__) || defined(__arm64__)
    mcontext_t mc = uc->uc_mcontext;
    /* BRK leaves the PC on the trapping instruction (or just after it,
     * depending on the kernel); resume after the patched word either way. */
    const uint32_t *instruction = (const uint32_t *)(uintptr_t)mc->__ss.__pc;
    if (instruction && *instruction == UINT32_C(0xd4200000))
        mc->__ss.__pc += 4;
    uint64_t number = mc->__ss.__x[16];
    uint64_t args[8];
    for (int i = 0; i < 8; i++) args[i] = mc->__ss.__x[i];
    mom_syscall_result_t result;
    mom_personality_dispatch(personality, number, args, &result);
    if (result.exited) _exit(result.exit_code);
    uint64_t value = 0;
    int carry = 0;
    encode_result(&result, &value, &carry);
    mc->__ss.__x[0] = value;
    if (carry) mc->__ss.__cpsr |= MOM_CARRY_MASK;
    else mc->__ss.__cpsr &= ~MOM_CARRY_MASK;
#elif defined(__x86_64__)
    mcontext_t mc = uc->uc_mcontext;
    uint64_t number = mc->__ss.__rax;
    uint64_t args[8] = {
        mc->__ss.__rdi, mc->__ss.__rsi, mc->__ss.__rdx, mc->__ss.__r10,
        mc->__ss.__r8, mc->__ss.__r9, 0, 0,
    };
    mom_syscall_result_t result;
    mom_personality_dispatch(personality, number, args, &result);
    if (result.exited) _exit(result.exit_code);
    uint64_t value = 0;
    int carry = 0;
    encode_result(&result, &value, &carry);
    mc->__ss.__rax = value;
    if (carry) mc->__ss.__rflags |= MOM_X86_CF;
    else mc->__ss.__rflags &= ~MOM_X86_CF;
#else
    (void)uc;
#endif
}

mrc_status_t mom_trap_install(mom_personality_t *personality)
{
    if (!personality) return MRC_ERR_INVALID;
    g_personality = personality;

    stack_t stack;
    memset(&stack, 0, sizeof(stack));
    stack.ss_sp = g_alt_stack;
    stack.ss_size = sizeof(g_alt_stack);
    if (sigaltstack(&stack, NULL) != 0) return mrc_status_from_errno(errno);

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = trap_handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    if (sigaction(SIGTRAP, &action, NULL) != 0)
        return mrc_status_from_errno(errno);
    return MRC_OK;
}

void mom_trap_uninstall(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTRAP, &action, NULL);
    g_personality = NULL;
}
