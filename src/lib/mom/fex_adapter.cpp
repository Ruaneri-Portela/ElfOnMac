#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE 1
// FEXCore-Darwin adapter: exports the mom_fex_* plug-in ABI on top of the
// FEX fork's FEXCore shared library. Built only when MOM_FEXCORE_ROOT points
// at a FEX-Darwin checkout.
#include "mom/fex_backend.h"
#include "mom/i386_syscall.h"
#include "mom/macho.h"

extern "C" {
#include "mrc/hardware.h"
#include "mrc/platform.h"
}

#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Core/X86Enums.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/AllocatorHooks.h>
#include <FEXCore/Utils/ArchHelpers/Arm64.h>
#include <FEXCore/Utils/LogManager.h>
#include <Common/JitSymbols.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <execinfo.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <ucontext.h>
#include <mutex>
#include <pthread.h>
#include <optional>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <vector>

namespace {
bool g_debug;
int g_guest_exited;
int g_guest_exit_code;
volatile int g_sampling;
volatile unsigned long g_unaligned_count;
FEXCore::Core::InternalThreadState *g_thread;
uint64_t g_guest_window;
FEXCore::Context::Context *g_context;
unsigned char g_fault_alt_stack[128 * 1024];

struct GuestProgramVars {
    uint64_t mh;
    uint64_t argc;
    uint64_t argv;
    uint64_t envp;
    uint64_t progname;
};

struct RuntimeInitializerState {
    FEXCore::Core::CPUState saved;
    std::vector<uint64_t> entries;
    size_t next;
};

constexpr size_t MOM_MAX_RUNTIME_INITIALIZER_FRAMES = 16;
RuntimeInitializerState
    g_runtime_initializers[MOM_MAX_RUNTIME_INITIALIZER_FRAMES];
size_t g_runtime_initializer_count;

static void SetupRuntimeInitializer(FEXCore::Core::CpuStateFrame *frame,
                                    const mom_fex_config_t *config,
                                    const FEXCore::Core::CPUState *baseline,
                                    uint64_t entry) {
    if (!frame || !config || !baseline) return;
    memcpy(&frame->State, baseline, sizeof(frame->State));
    memset(frame->State.gregs, 0, sizeof(frame->State.gregs));
    uint64_t stub = config->initializer_stub;
    if (config->guest_cpu_type == MOM_CPU_TYPE_I386) {
        uint64_t rsp =
            (uint32_t)baseline->gregs[FEXCore::X86State::REG_RSP];
        uint64_t sp = ((rsp - 256) & ~(uint64_t)15) + 12;
        uint32_t stub32 = (uint32_t)stub;
        if (config->host && config->host->write_memory)
            (void)config->host->write_memory(config->host->context, sp,
                                             &stub32, sizeof(stub32));
        frame->State.rip = (uint32_t)entry;
        frame->State.gregs[FEXCore::X86State::REG_RSP] = sp;
    } else {
        uint64_t rsp = baseline->gregs[FEXCore::X86State::REG_RSP];
        uint64_t sp = ((rsp - 256) & ~(uint64_t)15) + 8;
        if (config->host && config->host->write_memory)
            (void)config->host->write_memory(config->host->context, sp,
                                             &stub, sizeof(stub));
        frame->State.rip = entry;
        frame->State.gregs[FEXCore::X86State::REG_RSP] = sp;
    }
    frame->StopRequestFlag = 0;
}

int SysctlFlag(const char *name) {
    int value = 0;
    size_t size = sizeof(value);
    if (sysctlbyname(name, &value, &size, nullptr, 0) != 0) return 0;
    return value != 0;
}

FEXCore::HostFeatures FetchHostFeatures() {
    FEXCore::HostFeatures features{};
    uint64_t cache_line = 64;
    size_t cache_line_size = sizeof(cache_line);
    if (sysctlbyname("hw.cachelinesize", &cache_line, &cache_line_size, nullptr,
                     0) != 0 ||
        cache_line == 0)
        cache_line = 64;
    features.DCacheLineSize = static_cast<uint32_t>(cache_line);
    features.ICacheLineSize = static_cast<uint32_t>(cache_line);
    features.SupportsCacheMaintenanceOps = true;

#if defined(__aarch64__) || defined(__arm64__)
    features.SupportsAES = SysctlFlag("hw.optional.arm.FEAT_AES");
    features.SupportsCRC = SysctlFlag("hw.optional.arm.FEAT_CRC32");
    features.SupportsAtomics = SysctlFlag("hw.optional.arm.FEAT_LSE");
    features.SupportsRCPC = SysctlFlag("hw.optional.arm.FEAT_LRCPC");
    features.SupportsRAND = SysctlFlag("hw.optional.arm.FEAT_RNG");
    features.SupportsSHA = SysctlFlag("hw.optional.arm.FEAT_SHA1") &&
                           SysctlFlag("hw.optional.arm.FEAT_SHA256");
    features.SupportsPMULL_128Bit = SysctlFlag("hw.optional.arm.FEAT_PMULL");
    features.SupportsCSSC = SysctlFlag("hw.optional.arm.FEAT_CSSC");
    features.SupportsFCMA = SysctlFlag("hw.optional.arm.FEAT_FCMA");
    features.SupportsFlagM = SysctlFlag("hw.optional.arm.FEAT_FlagM");
    features.SupportsFlagM2 = SysctlFlag("hw.optional.arm.FEAT_FlagM2");
    features.SupportsRPRES = SysctlFlag("hw.optional.arm.FEAT_RPRES");
    features.SupportsFRINTTS = SysctlFlag("hw.optional.arm.FEAT_FRINTTS");
    features.SupportsECV = SysctlFlag("hw.optional.arm.FEAT_ECV");
    features.SupportsWFXT = SysctlFlag("hw.optional.arm.FEAT_WFxT");
    features.SupportsAFP = SysctlFlag("hw.optional.arm.FEAT_AFP");
    features.SupportsMOPS = SysctlFlag("hw.optional.arm.FEAT_MOPS");
#endif
    /* No Apple Silicon hardware implements SVE today. */
    features.SupportsSVE128 = false;
    features.SupportsSVE256 = false;
    features.SupportsSVEBitPerm = false;
    // FEX translates AVX/AVX2 to the ARM64 backend and splits YMM operations
    // when SVE256 is unavailable; this is guest support, not host AVX hardware.
    features.SupportsAVX = true;
    features.SupportsAES256 = false;
    features.SupportsCPUIndexInTPIDRRO = false;

    const mrc_hardware_info_t *hardware = mrc_hardware();
    features.CPUMIDRs.assign(
        hardware->logical_cores ? hardware->logical_cores : 1, 0u);
    return features;
}

class MomSyscallHandler final : public FEXCore::HLE::SyscallHandler {
public:
    explicit MomSyscallHandler(const mom_fex_config_t *config)
        : config_(config) {
        OSABI = FEXCore::HLE::SyscallOSABI::OS_GENERIC;
    }

    uint64_t HandleSyscall(FEXCore::Core::CpuStateFrame *frame,
                           FEXCore::HLE::SyscallArguments *args) override {
        (void)args;
        if (args->Argument[0] == FEXCore::HLE::InstructionCallbackID) {
            if (g_debug) {
                uint64_t rsp = frame->State.gregs[FEXCore::X86State::REG_RSP];
                uint64_t top = 0;
                if (config_->guest_cpu_type != MOM_CPU_TYPE_I386)
                    memcpy(&top, (const void *)(uintptr_t)rsp, sizeof(top));
                fprintf(stderr,
                        "[momfex] insn rip=%#llx rsp=%#llx top=%#llx",
                        (unsigned long long)frame->State.rip,
                        (unsigned long long)rsp,
                        (unsigned long long)top);
                fprintf(stderr, "\n");
            }
            return 0;
        }
        const uint64_t number = frame->State.gregs[FEXCore::X86State::REG_RAX];
        /* Private completion syscall used by the initializer stub. */
        if (number == UINT64_C(0x7fff0001)) {
            if (g_runtime_initializer_count) {
                RuntimeInitializerState &top =
                    g_runtime_initializers[g_runtime_initializer_count - 1];
                if (top.next < top.entries.size()) {
                    uint64_t entry = top.entries[top.next++];
                    if (g_debug)
                        fprintf(stderr,
                                "[momfex] runtime initializer %#llx\n",
                                (unsigned long long)entry);
                    SetupRuntimeInitializer(frame, config_, &top.saved, entry);
                } else {
                    g_runtime_initializer_count--;
                    memcpy(&frame->State, &top.saved, sizeof(frame->State));
                    frame->StopRequestFlag = 0;
                }
                return 0;
            }
            frame->StopRequestFlag = 1;
            frame->State.rip += 2;
            return 0;
        }
        if (number == MOM_FEX_SYSCALL_DLCLOSE ||
            number == MOM_FEX_SYSCALL_LAZY_BIND ||
            number == MOM_FEX_SYSCALL_DLOPEN ||
            number == MOM_FEX_SYSCALL_DLSYM) {
            uint64_t arguments[8] = {};
            if (config_->guest_cpu_type == MOM_CPU_TYPE_I386) {
                arguments[0] =
                    frame->State.gregs[FEXCore::X86State::REG_RBX];
                arguments[1] =
                    frame->State.gregs[FEXCore::X86State::REG_RCX];
            } else {
                arguments[0] =
                    frame->State.gregs[FEXCore::X86State::REG_RDI];
                arguments[1] =
                    frame->State.gregs[FEXCore::X86State::REG_RSI];
            }
            mom_fex_syscall_result_t result{};
            config_->host->dispatch_syscall(config_->host->context, number,
                                             arguments, &result);
            if (g_debug && number == MOM_FEX_SYSCALL_LAZY_BIND &&
                config_->guest_cpu_type == MOM_CPU_TYPE_I386) {
                uint32_t caller = 0;
                uint32_t sp = frame->State.gregs[FEXCore::X86State::REG_RSP];
                // The lazy stub saved EBX above the guest return address.
                if (config_->host->read_memory(config_->host->context,
                                                uint64_t(sp) + 4, &caller, 4) == MRC_OK)
                    fprintf(stderr, "[momfex] lazy bind index=%llu caller=%#x\n",
                            (unsigned long long)arguments[0], caller);
            }
            if (result.exited) {
                exit_code_ = g_guest_exit_code = result.exit_code;
                g_guest_exited = 1;
                frame->StopRequestFlag = 1;
                return 0;
            }
            frame->State.rip += 2;
            frame->State.gregs[FEXCore::X86State::REG_RAX] = result.value;
            if (number == MOM_FEX_SYSCALL_DLOPEN && config_->host &&
                config_->host->next_initializer &&
                config_->initializer_stub) {
                RuntimeInitializerState state{};
                uint64_t entry = 0;
                while (config_->host->next_initializer(
                           config_->host->context, &entry)) {
                    state.entries.push_back(entry);
                }
                if (!state.entries.empty() &&
                    g_runtime_initializer_count <
                        MOM_MAX_RUNTIME_INITIALIZER_FRAMES) {
                    size_t queued = state.entries.size();
                    size_t slot = g_runtime_initializer_count++;
                    RuntimeInitializerState &top =
                        g_runtime_initializers[slot];
                    memcpy(&top.saved, &frame->State, sizeof(top.saved));
                    top.entries = std::move(state.entries);
                    top.next = 0;
                    uint64_t first = top.entries[top.next++];
                    if (g_debug)
                        fprintf(stderr,
                                "[momfex] runtime initializers queued=%zu "
                                "first=%#llx\n",
                                queued, (unsigned long long)first);
                    SetupRuntimeInitializer(frame, config_, &top.saved, first);
                }
            }
            return result.value;
        }
        if (number >= MOM_FEX_SYSCALL_HOST_BASE &&
            number < MOM_FEX_SYSCALL_HOST_BASE + MOM_FEX_HOST_OP_COUNT) {
            uint64_t arguments[8] = {};
            if (config_->guest_cpu_type == MOM_CPU_TYPE_I386) {
                arguments[0] =
                    frame->State.gregs[FEXCore::X86State::REG_RBX];
                arguments[1] =
                    frame->State.gregs[FEXCore::X86State::REG_RCX];
                arguments[2] =
                    frame->State.gregs[FEXCore::X86State::REG_RDX];
                arguments[3] =
                    frame->State.gregs[FEXCore::X86State::REG_RSI];
                arguments[4] =
                    frame->State.gregs[FEXCore::X86State::REG_RDI];
                arguments[5] =
                    frame->State.gregs[FEXCore::X86State::REG_RBP];
            } else {
                arguments[0] =
                    frame->State.gregs[FEXCore::X86State::REG_RDI];
                arguments[1] =
                    frame->State.gregs[FEXCore::X86State::REG_RSI];
                arguments[2] =
                    frame->State.gregs[FEXCore::X86State::REG_RDX];
                arguments[3] =
                    frame->State.gregs[FEXCore::X86State::REG_R10];
                arguments[4] =
                    frame->State.gregs[FEXCore::X86State::REG_R8];
                arguments[5] =
                    frame->State.gregs[FEXCore::X86State::REG_R9];
            }
            mom_fex_syscall_result_t result{};
            config_->host->dispatch_syscall(config_->host->context, number,
                                             arguments, &result);
            if (result.exited) {
                exit_code_ = g_guest_exit_code = result.exit_code;
                g_guest_exited = 1;
                frame->StopRequestFlag = 1;
                return 0;
            }
            if (g_debug)
                fprintf(stderr,
                        "[momfex] host op=%llu args=%#llx,%#llx,%#llx "
                        "result=%#llx\n",
                        (unsigned long long)(number -
                                             MOM_FEX_SYSCALL_HOST_BASE),
                        (unsigned long long)arguments[0],
                        (unsigned long long)arguments[1],
                        (unsigned long long)arguments[2],
                        (unsigned long long)result.value);
            frame->State.rip += 2;
            frame->State.gregs[FEXCore::X86State::REG_RAX] = result.value;
            return result.value;
        }
        if (number >= MOM_FEX_SYSCALL_DYLD_API_BASE &&
            number < MOM_FEX_SYSCALL_DYLD_API_BASE + 0x200) {
            if (g_debug) {
                uint64_t caller = 0;
                uint64_t rsp =
                    frame->State.gregs[FEXCore::X86State::REG_RSP];
                if (config_->host->read_memory &&
                    config_->host->read_memory(config_->host->context, rsp,
                                               &caller, sizeof(caller)) !=
                        MRC_OK)
                    caller = 0;
                fprintf(stderr,
                        "[momfex] dyld API fallback slot=%#llx rip=%#llx "
                        "caller=%#llx "
                        "args=%#llx,%#llx,%#llx\n",
                        (unsigned long long)(number -
                            MOM_FEX_SYSCALL_DYLD_API_BASE),
                        (unsigned long long)frame->State.rip,
                        (unsigned long long)caller,
                        (unsigned long long)frame->State.gregs[
                            FEXCore::X86State::REG_RDI],
                        (unsigned long long)frame->State.gregs[
                            FEXCore::X86State::REG_RSI],
                        (unsigned long long)frame->State.gregs[
                            FEXCore::X86State::REG_RDX]);
            }
            const uint64_t result =
                number == MOM_FEX_SYSCALL_DYLD_API_BASE +
                              UINT64_C(0x43)
                    ? 1
                    : 0;
            frame->State.rip += 2;
            frame->State.gregs[FEXCore::X86State::REG_RAX] = result;
            return result;
        }
        if (number == MOM_FEX_SYSCALL_DYLD_SDK_AT_LEAST ||
            number == MOM_FEX_SYSCALL_DYLD_GET_IMAGE_SLIDE ||
            number == MOM_FEX_SYSCALL_DYLD_PROGRAM_SDK_AT_LEAST ||
            number == MOM_FEX_SYSCALL_DYLD_GET_IMAGE_HEADER ||
            number == MOM_FEX_SYSCALL_DYLD_PROGRAM_SDK_TOKEN ||
            number == MOM_FEX_SYSCALL_DYLD_PROGRAM_MINOS_TOKEN ||
            number == MOM_FEX_SYSCALL_DYLD_TOKEN_PLATFORM ||
            number == MOM_FEX_SYSCALL_DYLD_TOKEN_AT_LEAST ||
            number == MOM_FEX_SYSCALL_DYLD_LINK_TIME_LIB_VERSION ||
            number == MOM_FEX_SYSCALL_DYLD_RUNTIME_LIB_VERSION ||
            number == MOM_FEX_SYSCALL_DYLD_IS_MEMORY_IMMUTABLE) {
            uint64_t arguments[8] = {};
            arguments[0] =
                frame->State.gregs[FEXCore::X86State::REG_RDI];
            arguments[1] =
                frame->State.gregs[FEXCore::X86State::REG_RSI];
            mom_fex_syscall_result_t result{};
            config_->host->dispatch_syscall(config_->host->context, number,
                                             arguments, &result);
            if (g_debug)
                fprintf(stderr,
                        "[momfex] dyld syscall=%#llx arg0=%#llx result=%#llx\n",
                        (unsigned long long)number,
                        (unsigned long long)arguments[0],
                        (unsigned long long)result.value);
            frame->State.rip += 2;
            frame->State.gregs[FEXCore::X86State::REG_RAX] = result.value;
            return result.value;
        }
        /* Machine-dependent syscall class (0x3000000). The kernel handles
         * these outside the BSD layer; on x86-64 the only meaningful one is
         * thread_fast_set_cthread_self64, which sets the thread TSD (GS) base
         * and returns USER_CTHREAD (0x0f). */
        if (config_->guest_cpu_type == MOM_CPU_TYPE_X86_64 &&
            (number & 0xff000000u) == 0x03000000u) {
            uint32_t trap = (uint32_t)number & 0xffffffu;
            uint64_t result = 4; /* KERN_INVALID_ARGUMENT */
            if (trap == 3) {
                frame->State.gs_cached =
                    frame->State.gregs[FEXCore::X86State::REG_RDI];
                result = 0x0f; /* USER_CTHREAD */
            }
            frame->State.rip += 2;
            frame->State.gregs[FEXCore::X86State::REG_RAX] = result;
            return result;
        }
        uint64_t arguments[8] = {};
        if (config_->guest_cpu_type == MOM_CPU_TYPE_I386) {
            arguments[0] = frame->State.gregs[FEXCore::X86State::REG_RBX];
            arguments[1] = frame->State.gregs[FEXCore::X86State::REG_RCX];
            arguments[2] = frame->State.gregs[FEXCore::X86State::REG_RDX];
            arguments[3] = frame->State.gregs[FEXCore::X86State::REG_RSI];
            arguments[4] = frame->State.gregs[FEXCore::X86State::REG_RDI];
            arguments[5] = frame->State.gregs[FEXCore::X86State::REG_RBP];
        } else {
            arguments[0] = frame->State.gregs[FEXCore::X86State::REG_RDI];
            arguments[1] = frame->State.gregs[FEXCore::X86State::REG_RSI];
            arguments[2] = frame->State.gregs[FEXCore::X86State::REG_RDX];
            arguments[3] = frame->State.gregs[FEXCore::X86State::REG_R10];
            arguments[4] = frame->State.gregs[FEXCore::X86State::REG_R8];
            arguments[5] = frame->State.gregs[FEXCore::X86State::REG_R9];
        }
        bool stack_arguments_valid = true;
        const uint32_t syscall_class = (uint32_t)number & 0xff000000u;
        const uint32_t syscall_number = (uint32_t)number & 0xffffffu;
        const bool mach_stack_args =
            syscall_class == 0x01000000u &&
            (syscall_number == 32 || syscall_number == 47);
        const bool bsdthread_stack_arg =
            syscall_class == 0x02000000u && syscall_number == 366;
        if (config_->guest_cpu_type == MOM_CPU_TYPE_X86_64 &&
            (mach_stack_args || bsdthread_stack_arg)) {
            uint64_t stack_args[2] = {};
            const size_t stack_arg_count = bsdthread_stack_arg ? 1 : 2;
            const size_t stack_arg_size = stack_arg_count * sizeof(uint64_t);
            uint64_t rsp =
                frame->State.gregs[FEXCore::X86State::REG_RSP];
            stack_arguments_valid = rsp <= UINT64_MAX - sizeof(uint64_t) -
                                                  stack_arg_size &&
                config_->host->read_memory &&
                config_->host->read_memory(
                    config_->host->context, rsp + sizeof(uint64_t),
                    stack_args, stack_arg_size) == MRC_OK;
            if (stack_arguments_valid) {
                arguments[6] = stack_args[0];
                if (stack_arg_count == 2) arguments[7] = stack_args[1];
            }
        }
        mom_fex_syscall_result_t result{};
        uint32_t dispatch_number=(uint32_t)number;
        const bool raw_bsd=config_->guest_cpu_type==MOM_CPU_TYPE_I386&&mom_i386_raw_bsd(dispatch_number);
        if(raw_bsd)result.error=mom_i386_decode_bsd(config_->host->read_memory,
            config_->host->context,(uint32_t)frame->State.gregs[FEXCore::X86State::REG_RSP],&dispatch_number,arguments);
        if (g_debug)
            fprintf(stderr,
                    "[momfex] syscall %#llx rip=%#llx a0=%#llx a1=%#llx a2=%#llx a3=%#llx a4=%#llx a5=%#llx a6=%#llx a7=%#llx\n",
                    (unsigned long long)number,
                    (unsigned long long)frame->State.rip,
                    (unsigned long long)arguments[0],
                    (unsigned long long)arguments[1],
                    (unsigned long long)arguments[2],
                    (unsigned long long)arguments[3],
                    (unsigned long long)arguments[4],
                    (unsigned long long)arguments[5],
                    (unsigned long long)arguments[6],
                    (unsigned long long)arguments[7]);
        if (stack_arguments_valid) {
            if(!result.error)config_->host->dispatch_syscall(config_->host->context, raw_bsd?dispatch_number:number,
                                            arguments, &result);
        } else {
            if (bsdthread_stack_arg) {
                result.value = UINT64_MAX;
                result.error = EFAULT;
            } else {
                result.value = 4; /* KERN_INVALID_ARGUMENT */
                result.is_mach = 1;
            }
        }
        if (g_debug)
            fprintf(stderr,
                    "[momfex]   -> value=%#llx error=%d mach=%d exited=%d code=%d\n",
                    (unsigned long long)result.value, result.error,
                    result.is_mach, result.exited, result.exit_code);
        /* Darwin signals BSD errors through CF, not a negative return. R11
         * holds the RFLAGS saved by the syscall instruction and the JIT
         * reloads flags from the CPU state after the handler returns. */
        if (!result.is_mach && config_->guest_cpu_type == MOM_CPU_TYPE_X86_64) {
            uint64_t rflags =
                frame->State.gregs[FEXCore::X86State::REG_R11];
            if (result.error) rflags |= 1;
            else rflags &= ~(uint64_t)1;
            frame->State.gregs[FEXCore::X86State::REG_R11] = rflags;
            if (g_context && g_thread)
                g_context->SetFlagsFromCompactedEFLAGS(g_thread,
                                                       (uint32_t)rflags);
        }
        if(!result.is_mach&&raw_bsd&&g_context&&g_thread){
            uint32_t flags=g_context->ReconstructCompactedEFLAGS(g_thread,false,nullptr,0);
            flags=(flags&~1u)|!!result.error;
            g_context->SetFlagsFromCompactedEFLAGS(g_thread,flags);
            if(dispatch_number==199&&!result.error)frame->State.gregs[FEXCore::X86State::REG_RDX]=(uint32_t)(result.value>>32);
        }
        if (result.exited) {
            if (g_debug) {
                uint64_t rsp =
                    frame->State.gregs[FEXCore::X86State::REG_RSP];
                fprintf(stderr, "[momfex] exit stack rsp=%#llx\n",
                        (unsigned long long)rsp);
                for (int i = 0; config_->host && config_->host->read_memory &&
                                i < 16; i++) {
                    uint64_t w = 0;
                    if (config_->host->read_memory(config_->host->context,
                                                   rsp + (uint64_t)i * 4,
                                                   &w, 4) != MRC_OK)
                        break;
                    fprintf(stderr, "[momfex]   stk[%d]=%#llx\n", i,
                            (unsigned long long)(uint32_t)w);
                }
            }
            exit_code_ = result.exit_code;
            g_guest_exited = 1;
            g_guest_exit_code = result.exit_code;
            frame->StopRequestFlag = 1;
            return 0;
        }
        /* FEX leaves RIP on the syscall instruction; advance past it. */
        frame->State.rip += 2;
        uint64_t value = 0;
        if (result.is_mach) value = result.value;
        else if (result.error) value = static_cast<uint64_t>(result.error);
        else value = result.value;
        if(config_->guest_cpu_type==MOM_CPU_TYPE_I386)value=(uint32_t)value;
        frame->State.gregs[FEXCore::X86State::REG_RAX] = value;
        return value;
    }

    FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(
        FEXCore::Core::InternalThreadState *,
        uint64_t address) override {
        FEXCore::HLE::ExecutableRangeInfo info{};
        uint64_t base = 0, size = 0;
        if (config_->exec_range &&
            config_->exec_range(config_->exec_context, address, &base, &size)) {
            info.Base = base;
            info.Size = size;
            info.Writable = false;
        } else if (address >= config_->image_base &&
                   address < config_->image_base + config_->image_size) {
            info.Base = config_->image_base;
            info.Size = config_->image_size;
            info.Writable = false;
        }
        return info;
    }

    void MarkGuestExecutableRange(FEXCore::Core::InternalThreadState *,
                                  uint64_t, uint64_t) override {}

    std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(
        FEXCore::Core::InternalThreadState *, uint64_t) override {
        return std::nullopt;
    }

    int exit_code() const { return exit_code_; }

private:
    const mom_fex_config_t *config_;
    int exit_code_{};
};

std::once_flag g_config_once;

void DebugCrashHandler(int signal, siginfo_t *info, void *context) {
    void *frames[64];
    int count = backtrace(frames, 64);
    uint64_t pc = 0;
    ucontext_t *uc = (ucontext_t *)context;
#if defined(__aarch64__) || defined(__arm64__)
    if (uc) pc = uc->uc_mcontext->__ss.__pc;
#elif defined(__x86_64__)
    if (uc) pc = uc->uc_mcontext->__ss.__rip;
#endif
    fprintf(stderr, "[momfex] fatal signal %d at %p pc=%#llx", signal,
            info ? info->si_addr : nullptr, (unsigned long long)pc);
    if (g_thread) {
        auto &state = g_thread->CurrentFrame->State;
        fprintf(stderr, " guest_rip=%#llx", (unsigned long long)state.rip);
        fprintf(stderr, " guest_rsp=%#llx guest_rbp=%#llx guest_gs=%#llx",
                (unsigned long long)state.gregs[FEXCore::X86State::REG_RSP],
                (unsigned long long)state.gregs[FEXCore::X86State::REG_RBP],
                (unsigned long long)state.gs_cached);
        for (int i = 0; i < 16; i++)
            fprintf(stderr, " r%d=%#llx", i,
                    (unsigned long long)state.gregs[i]);
    }
    if (pc) {
        uint32_t instruction = 0;
        memcpy(&instruction, (const void *)(uintptr_t)pc, sizeof(instruction));
        fprintf(stderr, " host_insn=%08x", instruction);
    }
#if defined(__aarch64__) || defined(__arm64__)
    if (uc) {
        for (int i = 0; i < 16; i++)
            fprintf(stderr, " x%d=%#llx", i,
                    (unsigned long long)uc->uc_mcontext->__ss.__x[i]);
        for (int i = 16; i < 29; i++)
            fprintf(stderr, " x%d=%#llx", i,
                    (unsigned long long)uc->uc_mcontext->__ss.__x[i]);
    }
#endif
    fprintf(stderr, "\n");
    if (g_thread) {
        uint64_t rsp = g_thread->CurrentFrame->State.gregs
                       [FEXCore::X86State::REG_RSP];
        uint64_t rbp = g_thread->CurrentFrame->State.gregs
                       [FEXCore::X86State::REG_RBP];
        uint64_t words[24] = {};
        mach_vm_size_t copied = 0;
        if (rsp &&
            mach_vm_read_overwrite(mach_task_self(), g_guest_window + rsp, sizeof(words),
                                   (mach_vm_address_t)(uintptr_t)words,
                                   &copied) == KERN_SUCCESS) {
            fprintf(stderr, "[momfex] stack:");
            for (size_t i = 0; i < copied / sizeof(uint64_t); i++) {
                if (g_guest_window)
                    fprintf(stderr, " %#x %#x", (uint32_t)words[i], (uint32_t)(words[i] >> 32));
                else
                    fprintf(stderr, " %#llx", (unsigned long long)words[i]);
            }
            fprintf(stderr, "\n");
        }
        for (int depth = 0; depth < 8 && rbp; depth++) {
            uint64_t pair[2] = {};
            copied = 0;
            size_t bytes = g_guest_window ? 8 : sizeof(pair);
            if (mach_vm_read_overwrite(mach_task_self(), g_guest_window + rbp, bytes,
                                       (mach_vm_address_t)(uintptr_t)pair,
                                       &copied) != KERN_SUCCESS ||
                copied != bytes)
                break;
            if (g_guest_window) {
                pair[1] = pair[0] >> 32;
                pair[0] = (uint32_t)pair[0];
            }
            fprintf(stderr, "[momfex] frame %d ret=%#llx rbp=%#llx\n", depth,
                    (unsigned long long)pair[1],
                    (unsigned long long)pair[0]);
            if (pair[0] <= rbp) break;
            rbp = pair[0];
        }
    }
    if (g_thread && g_thread->SymbolBuffer) {
        auto *buffer = g_thread->SymbolBuffer.get();
        if (buffer->Offset) {
            fprintf(stderr, "[momfex] jitmap tail:\n");
            fwrite(buffer->Buffer, 1, buffer->Offset, stderr);
        }
    }
    backtrace_symbols_fd(frames, count, 2);
    _exit(128 + signal);
}

void UnalignedFaultHandler(int signal, siginfo_t *info, void *context) {
    ucontext_t *uc = (ucontext_t *)context;
#if defined(__aarch64__) || defined(__arm64__)
    if (signal == SIGBUS && info && info->si_code == BUS_ADRALN && uc &&
        g_context && g_thread) {
        auto &ss = uc->uc_mcontext->__ss;
        uint64_t pc = ss.__pc;
        /* A backpatched instruction can still fault for a real reason (for
         * example an unmapped address). Do not retry it forever. */
        static uint64_t last_pc;
        static unsigned same_pc;
        if (pc == last_pc) {
            same_pc++;
        } else {
            last_pc = pc;
            same_pc = 1;
        }
        if (same_pc <= 4 && g_context->IsAddressInCodeBuffer(g_thread, pc)) {
            g_unaligned_count++;
            uint32_t instruction = 0;
            memcpy(&instruction, (const void *)(uintptr_t)pc,
                   sizeof(instruction));
            FEXCore::Allocator::SetJITWriteProtect(false);
            auto skip = FEXCore::ArchHelpers::Arm64::HandleUnalignedAccess(
                g_thread,
                FEXCore::ArchHelpers::Arm64::UnalignedHandlerType::HalfBarrier,
                pc, reinterpret_cast<uint64_t *>(&ss), true);
            FEXCore::Allocator::SetJITWriteProtect(true);
            uint32_t after = 0;
            memcpy(&after, (const void *)(uintptr_t)pc, sizeof(after));
            if (g_debug && g_unaligned_count <= 20)
                fprintf(stderr,
                        "[momfex] unaligned #%lu pc=%#llx insn=%08x->%08x skip=%d addr=%#llx\n",
                        g_unaligned_count, (unsigned long long)pc, instruction,
                        after, skip ? *skip : 0,
                        (unsigned long long)reinterpret_cast<uint64_t *>(&ss)
                            [(instruction >> 5) & 0x1f]);
            if (skip) {
                ss.__pc = pc + *skip;
                return;
            }
        }
    }
#endif
    DebugCrashHandler(signal, info, context);
}

void *SamplerThread(void *) {
    for (int i = 0; i < 20 && g_sampling; i++) {
        sleep(1);
        if (g_thread) {
            auto &state = g_thread->CurrentFrame->State;
            uint64_t rsp = state.gregs[FEXCore::X86State::REG_RSP];
            uint64_t top = 0;
            memcpy(&top, (const void *)(uintptr_t)rsp, sizeof(top));
            fprintf(stderr,
                    "[momfex] sample rip=%#llx rsp=%#llx top=%#llx unaligned=%lu\n",
                    (unsigned long long)state.rip, (unsigned long long)rsp,
                    (unsigned long long)top, g_unaligned_count);
        }
    }
    return nullptr;
}

} // namespace

extern "C" uint32_t mom_fex_abi_version(void) { return MOM_FEX_ABI_VERSION; }

extern "C" const char *mom_fex_version_string(void) {
    return "FEXCore-Darwin (momo5502/FEX)";
}

extern "C" int mom_fex_run(const mom_fex_config_t *config) {
    if (!config || !config->host || !config->entry) return -1;
    if (config->host->abi_version != MOM_FEX_ABI_VERSION) return -2;
    const int debug = getenv("MOMFEX_DEBUG") != nullptr;
    g_guest_exited = 0;
    g_guest_exit_code = 0;
    g_debug = debug != 0;
    if (debug) {
        LogMan::Msg::InstallHandler([](LogMan::DebugLevels level,
                                       const char *message) {
            fprintf(stderr, "[FEX %s] %s\n", LogMan::DebugLevelStr(level),
                    message);
        });
        LogMan::Throw::InstallHandler([](const char *message) {
            fprintf(stderr, "[FEX THROW] %s\n", message);
        });
        fprintf(stderr, "[momfex] entry=%#llx sp=%#llx base=%#llx size=%#llx\n",
                (unsigned long long)config->entry,
                (unsigned long long)config->stack_pointer,
                (unsigned long long)config->image_base,
                (unsigned long long)config->image_size);
        struct sigaction action {};
        action.sa_sigaction = DebugCrashHandler;
        action.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &action, nullptr);
        sigaction(SIGBUS, &action, nullptr);
        sigaction(SIGILL, &action, nullptr);
        sigaction(SIGABRT, &action, nullptr);
    }

    std::call_once(g_config_once, []() {
        FEXCore::Config::Initialize();
        FEXCore::Config::Load();
    });
    if (g_debug)
        FEXCore::Config::Set(FEXCore::Config::CONFIG_BLOCKJITNAMING, "1");
    const bool is_64bit = config->guest_cpu_type != MOM_CPU_TYPE_I386;
    FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE,
                         is_64bit ? "1" : "0");

    const FEXCore::HostFeatures features = FetchHostFeatures();
    if (debug) fprintf(stderr, "[momfex] features ok\n");
    auto context = FEXCore::Context::Context::CreateNewContext(features);
    if (!context) return -3;
    if (debug) fprintf(stderr, "[momfex] context %p\n", (void *)context.get());

    MomSyscallHandler syscalls(config);
    context->SetSyscallHandler(&syscalls);
    FEXCore::SignalDelegator signals;
    context->SetSignalDelegator(&signals);
    context->SetNeedsWow64GuestRebase(config->needs_rebase);
    if (config->needs_rebase)
        context->SetWow64GuestRebaseValue(config->rebase);
    context->SetPolledStopCheck(true);
    if (!context->InitCore()) return -4;
    if (debug) fprintf(stderr, "[momfex] InitCore ok\n");

    uint64_t initial_sp = config->stack_pointer;
    uint64_t argv_address = 0;
    uint64_t envp_address = 0;
    uint64_t apple_address = 0;
    uint64_t program_vars_address = 0;
    int guest_argc = 0;
    const uint64_t stack_top = config->stack_pointer + 64;
    if (config->kernel_entry || !is_64bit) {
        if (!is_64bit) {
            int argc = config->guest_argc > 0 ? config->guest_argc : 1;
            if (argc > 64) argc = 64;
            uint64_t cursor = stack_top - 256;
            auto host_address = [config](uint64_t address) {
                return address +
                       (config->needs_rebase ? config->rebase : 0);
            };
            auto write_word = [&host_address](uint64_t address,
                                               uint32_t value) {
                memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(
                           host_address(address))),
                       &value, sizeof(value));
            };
            auto push_string = [&cursor, &host_address](const char *text,
                                                         size_t length) {
                cursor -= length + 1;
                void *destination = reinterpret_cast<void *>(
                    static_cast<uintptr_t>(host_address(cursor)));
                memcpy(destination, text, length);
                static_cast<char *>(destination)[length] = '\0';
                return cursor;
            };

            uint64_t argv_strings[64];
            for (int i = argc - 1; i >= 0; i--) {
                const char *text = config->guest_argv && config->guest_argv[i]
                                       ? config->guest_argv[i]
                                       : "guest";
                argv_strings[i] = push_string(text, strlen(text));
            }

            uint64_t env_strings[64];
            int envc = 0;
            const char *guest_env = getenv("MOM_GUEST_ENV");
            while (guest_env && *guest_env && envc < 64) {
                const char *separator = strchr(guest_env, ';');
                size_t length = separator
                                    ? static_cast<size_t>(separator - guest_env)
                                    : strlen(guest_env);
                if (length)
                    env_strings[envc++] = push_string(guest_env, length);
                if (!separator) break;
                guest_env = separator + 1;
            }

            const char *exe = config->guest_argv && config->guest_argv[0]
                                  ? config->guest_argv[0]
                                  : "guest";
            char apple_entry[1024];
            int apple_length = snprintf(apple_entry, sizeof(apple_entry),
                                        "executable_path=%s", exe);
            if (apple_length <= 0) return -9;
            if (static_cast<size_t>(apple_length) >= sizeof(apple_entry))
                apple_length = static_cast<int>(sizeof(apple_entry) - 1);
            uint64_t apple_strings[2];
            int apple_count = 1;
            apple_strings[0] =
                push_string(apple_entry, static_cast<size_t>(apple_length));
            const char *munge = getenv("MOM_PTHREAD_MUNGE");
            if (munge && *munge) {
                char munge_entry[64];
                int munge_length = snprintf(munge_entry, sizeof(munge_entry),
                                            "ptr_munge=%s", munge);
                if (munge_length > 0 && apple_count < 2)
                    apple_strings[apple_count++] =
                        push_string(munge_entry,
                                    static_cast<size_t>(munge_length));
            }

            cursor &= ~(uint64_t)3;
            cursor -= static_cast<uint64_t>(apple_count + 1) * 4;
            apple_address = cursor;
            for (int i = 0; i < apple_count; i++)
                write_word(cursor + static_cast<uint64_t>(i) * 4,
                           static_cast<uint32_t>(apple_strings[i]));
            write_word(cursor + static_cast<uint64_t>(apple_count) * 4, 0);

            cursor -= static_cast<uint64_t>(envc + 1) * 4;
            envp_address = cursor;
            for (int i = 0; i < envc; i++)
                write_word(cursor + static_cast<uint64_t>(i) * 4,
                           static_cast<uint32_t>(env_strings[i]));
            write_word(cursor + static_cast<uint64_t>(envc) * 4, 0);

            cursor -= static_cast<uint64_t>(argc + 1) * 4;
            argv_address = cursor;
            for (int i = 0; i < argc; i++)
                write_word(cursor + static_cast<uint64_t>(i) * 4,
                           static_cast<uint32_t>(argv_strings[i]));
            write_word(cursor + static_cast<uint64_t>(argc) * 4, 0);
            if (config->main_entry && !config->kernel_entry) {
                if (!config->return_stub) return -9;
                // cdecl: ESP + 4 is 16-byte aligned at function entry.
                cursor = ((cursor - 16) & ~UINT64_C(15)) - 4;
                uint64_t stub = config->return_stub -
                                (config->needs_rebase ? config->rebase : 0);
                write_word(cursor, static_cast<uint32_t>(stub));
                write_word(cursor + 4, static_cast<uint32_t>(argc));
                write_word(cursor + 8, static_cast<uint32_t>(argv_address));
                write_word(cursor + 12, static_cast<uint32_t>(envp_address));
                write_word(cursor + 16, static_cast<uint32_t>(apple_address));
            } else {
                cursor -= 4;
                write_word(cursor, static_cast<uint32_t>(argc));
            }
            initial_sp = cursor;
            guest_argc = argc;
        } else {
        /* Kernel entry contract from dyld's dyldStartup.s:
         *   sp -> mh, argc, argv[], NULL, envp[], NULL, apple[], NULL, strings
         * __dyld_start only needs RSP on x86-64. */
        int argc = config->guest_argc > 0 ? config->guest_argc : 1;
        if (argc > 64) argc = 64;
        uint64_t cursor = stack_top - 256;
        auto push_string = [&cursor](const char *text, size_t length) {
            cursor -= length + 1;
            memcpy((void *)(uintptr_t)cursor, text, length);
            ((char *)(uintptr_t)cursor)[length] = '\0';
            return cursor;
        };
        uint64_t argv_strings[64];
        for (int i = argc - 1; i >= 0; i--) {
            const char *text = config->guest_argv && config->guest_argv[i]
                                   ? config->guest_argv[i]
                                   : "guest";
            argv_strings[i] = push_string(text, strlen(text));
        }
        /* MOM_GUEST_ENV uses ';' as separator (env entries may contain ':'). */
        uint64_t env_strings[64];
        int envc = 0;
        const char *guest_env = getenv("MOM_GUEST_ENV");
        while (guest_env && *guest_env && envc < 64) {
            const char *separator = strchr(guest_env, ';');
            size_t length = separator ? (size_t)(separator - guest_env)
                                      : strlen(guest_env);
            if (length) env_strings[envc++] = push_string(guest_env, length);
            if (!separator) break;
            guest_env = separator + 1;
        }
        const char *exe = config->guest_argv && config->guest_argv[0]
                              ? config->guest_argv[0]
                              : "/bin/echo";
        char apple_entry[1024];
        int apple_length = snprintf(apple_entry, sizeof(apple_entry),
                                    "executable_path=%s", exe);
        if (apple_length <= 0) return -9;
        if ((size_t)apple_length >= sizeof(apple_entry))
            apple_length = (int)sizeof(apple_entry) - 1;
        uint64_t apple_strings[4];
        int apple_count = 0;
        apple_strings[apple_count++] =
            push_string(apple_entry, (size_t)apple_length);
        /* libpthread reads its pointer-munge token from apple[]. */
        const char *munge = getenv("MOM_PTHREAD_MUNGE");
        if (munge && *munge) {
            char munge_entry[64];
            int munge_length = snprintf(munge_entry, sizeof(munge_entry),
                                        "ptr_munge=%s", munge);
            apple_strings[apple_count++] =
                push_string(munge_entry, (size_t)munge_length);
        }

        cursor &= ~(uint64_t)7;
        uint64_t zero = 0;
        cursor -= 8;
        memcpy((void *)(uintptr_t)cursor, &zero, 8); /* apple NULL */
        for (int i = apple_count - 1; i >= 0; i--) {
            cursor -= 8;
            memcpy((void *)(uintptr_t)cursor, &apple_strings[i], 8);
        }
        apple_address = cursor;
        cursor -= 8;
        memcpy((void *)(uintptr_t)cursor, &zero, 8); /* envp NULL */
        cursor -= (uint64_t)envc * 8;
        for (int i = 0; i < envc; i++)
            memcpy((void *)(uintptr_t)(cursor + (uint64_t)i * 8),
                   &env_strings[i], 8);
        cursor -= 8;
        memcpy((void *)(uintptr_t)cursor, &zero, 8); /* argv NULL */
        cursor -= (uint64_t)argc * 8;
        for (int i = 0; i < argc; i++)
            memcpy((void *)(uintptr_t)(cursor + (uint64_t)i * 8),
                   &argv_strings[i], 8);
        argv_address = cursor;
        cursor -= 8;
        uint64_t argc64 = (uint64_t)argc;
        memcpy((void *)(uintptr_t)cursor, &argc64, 8);
        cursor -= 8;
        uint64_t mh = config->image_base;
        memcpy((void *)(uintptr_t)cursor, &mh, 8);
        initial_sp = cursor;
        guest_argc = argc;
        envp_address = argv_address + (uint64_t)(argc + 1) * 8;
        apple_address = envp_address + (uint64_t)(envc + 1) * 8;
        }
    } else if (config->main_entry &&
               config->guest_cpu_type != MOM_CPU_TYPE_I386) {
        guest_argc = config->guest_argc > 0 ? config->guest_argc : 1;
        if (guest_argc > 64) guest_argc = 64;
        uint64_t cursor = stack_top - 256;
        uint64_t env_strings[64];
        int envc = 0;
        const char *guest_env = getenv("MOM_GUEST_ENV");
        while (guest_env && *guest_env && envc < 64) {
            const char *separator = strchr(guest_env, ';');
            size_t length = separator ? static_cast<size_t>(separator - guest_env)
                                      : strlen(guest_env);
            if (length) {
                cursor -= length + 1;
                memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(cursor)),
                       guest_env, length);
                reinterpret_cast<char *>(static_cast<uintptr_t>(cursor))[length] =
                    '\0';
                env_strings[envc++] = cursor;
            }
            if (!separator) break;
            guest_env = separator + 1;
        }
        uint64_t apple_strings[4];
        int apple_count = 0;
        const char *exe = config->guest_argv && config->guest_argv[0]
                              ? config->guest_argv[0]
                              : "guest";
        char apple_entry[1024];
        int apple_length = snprintf(apple_entry, sizeof(apple_entry),
                                    "executable_path=%s", exe);
        if (apple_length <= 0) return -9;
        if (static_cast<size_t>(apple_length) >= sizeof(apple_entry))
            apple_length = static_cast<int>(sizeof(apple_entry) - 1);
        cursor -= static_cast<uint64_t>(apple_length) + 1;
        memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(cursor)),
               apple_entry, static_cast<size_t>(apple_length));
        reinterpret_cast<char *>(static_cast<uintptr_t>(cursor))[apple_length] =
            '\0';
        apple_strings[apple_count++] = cursor;
        const char *munge = getenv("MOM_PTHREAD_MUNGE");
        if (munge && *munge) {
            char munge_entry[64];
            int munge_length = snprintf(munge_entry, sizeof(munge_entry),
                                        "ptr_munge=%s", munge);
            if (munge_length > 0) {
                size_t length = strlen(munge_entry);
                cursor -= length + 1;
                memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(cursor)),
                       munge_entry, length + 1);
                apple_strings[apple_count++] = cursor;
            }
        }
        uint64_t string_addresses[64];
        for (int i = guest_argc - 1; i >= 0; i--) {
            const char *text = config->guest_argv && config->guest_argv[i]
                                   ? config->guest_argv[i]
                                   : "guest";
            size_t length = strlen(text) + 1;
            cursor -= length;
            memcpy((void *)(uintptr_t)cursor, text, length);
            string_addresses[i] = cursor;
        }
        cursor &= ~(uint64_t)7;
        uint64_t argv_size = (uint64_t)(guest_argc + 1) * sizeof(uint64_t);
        uint64_t envp_size = (uint64_t)(envc + 1) * sizeof(uint64_t);
        uint64_t apple_size = (uint64_t)(apple_count + 1) * sizeof(uint64_t);
        argv_address = cursor - argv_size - envp_size - apple_size;
        for (int i = 0; i < guest_argc; i++)
            memcpy((void *)(uintptr_t)(argv_address + (uint64_t)i * 8),
                   &string_addresses[i], 8);
        uint64_t zero = 0;
        memcpy((void *)(uintptr_t)(argv_address + (uint64_t)guest_argc * 8),
               &zero, 8);
        envp_address = argv_address + argv_size;
        for (int i = 0; i < envc; i++)
            memcpy((void *)(uintptr_t)(envp_address + (uint64_t)i * 8),
                   &env_strings[i], 8);
        memcpy((void *)(uintptr_t)(envp_address + (uint64_t)envc * 8), &zero, 8);
        apple_address = envp_address + envp_size;
        memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(apple_address)),
               apple_strings, static_cast<size_t>(apple_count) * 8);
        memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(
                   apple_address + static_cast<uint64_t>(apple_count) * 8)),
               &zero, 8);
        initial_sp = ((argv_address - 32) & ~(uint64_t)15) + 8;
        memcpy((void *)(uintptr_t)initial_sp, &config->return_stub, 8);
    }
    if (is_64bit && argv_address && envp_address && apple_address) {
        program_vars_address = stack_top - 128;
        const uint64_t argc_slot = program_vars_address + sizeof(GuestProgramVars);
        const uint64_t argv_slot = argc_slot + 8;
        const uint64_t envp_slot = argv_slot + 8;
        const uint64_t progname_slot = envp_slot + 8;
        const int32_t argc_value = guest_argc;
        const uint64_t argv_value = argv_address;
        const uint64_t envp_value = envp_address;
        uint64_t progname_value = 0;
        memcpy(&progname_value, (const void *)(uintptr_t)argv_address,
               sizeof(progname_value));
        const GuestProgramVars vars = {
            config->image_base, argc_slot, argv_slot, envp_slot, progname_slot};
        memcpy((void *)(uintptr_t)program_vars_address, &vars, sizeof(vars));
        memcpy((void *)(uintptr_t)argc_slot, &argc_value, sizeof(argc_value));
        memcpy((void *)(uintptr_t)argv_slot, &argv_value, sizeof(argv_value));
        memcpy((void *)(uintptr_t)envp_slot, &envp_value, sizeof(envp_value));
        memcpy((void *)(uintptr_t)progname_slot, &progname_value,
               sizeof(progname_value));
    }

    auto *thread = context->CreateThread(config->entry, initial_sp, nullptr);
    if (!thread) return -5;
    /* FEXCore is a user-mode emulator: synthesize the flat 64-bit GDT the
     * decoder and JIT expect (no real kernel descriptor tables exist here). */
    FEXCore::Core::CPUState::gdt_segment gdt[32] {};
    auto *frame = thread->CurrentFrame;
    frame->State.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_GDT] = gdt;
    frame->State.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_LDT] = gdt;
    frame->State.cs_idx = 0;
    auto *cs = FEXCore::Core::CPUState::GetSegmentFromIndex(frame->State,
                                                            frame->State.cs_idx);
    FEXCore::Core::CPUState::SetGDTBase(cs, 0);
    FEXCore::Core::CPUState::SetGDTLimit(cs, 0xFFFFF);
    cs->L = is_64bit ? 1 : 0;
    cs->D = is_64bit ? 0 : 1;
    frame->State.cs_cached = 0;
    if (is_64bit && config->tls_base) {
        /* Guest FS base. fs:0 points at the base itself so guest TLS helpers
         * can recover it without a host call. */
        frame->State.fs_cached = config->tls_base;
        *(uint64_t *)(uintptr_t)config->tls_base = config->tls_base;
    }
    void *gs_allocation = MAP_FAILED;
    const size_t gs_size = 64 * 1024 + 16;
    if (is_64bit) {
        /* Darwin's %gs base points at the main pthread's TSD array. */
        gs_allocation = mmap(nullptr, gs_size, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (gs_allocation != MAP_FAILED) {
            memset(gs_allocation, 0, gs_size);
            uint64_t pthread = (uint64_t)(uintptr_t)gs_allocation + 16;
            /* x86-64 Darwin places the inline TSD at byte 224 of _pthread. */
            constexpr size_t pthread_tsd_offset = 224;
            constexpr size_t pthread_self_tsd_slot = 0;
            constexpr size_t pointer_munge_tsd_slot = 7;
            uint64_t *tsd =
                reinterpret_cast<uint64_t *>(static_cast<uintptr_t>(
                    pthread + pthread_tsd_offset));
            frame->State.gs_cached = static_cast<uint64_t>(
                reinterpret_cast<uintptr_t>(tsd));
            tsd[pthread_self_tsd_slot] = pthread;
            const char *munge = getenv("MOM_PTHREAD_MUNGE");
            uint64_t token = munge && *munge ? strtoull(munge, nullptr, 0) : 0;
            *(uint64_t *)(uintptr_t)pthread = pthread ^ token;
            tsd[pointer_munge_tsd_slot] = token;
        }
    }
    if (debug)
        fprintf(stderr, "[momfex] 64bit=%d cs.L=%d cs.D=%d cs_idx=%d fs=%#llx\n",
                (int)is_64bit, (int)cs->L, (int)cs->D,
                (int)frame->State.cs_idx,
                (unsigned long long)frame->State.fs_cached);
    if (config->main_entry && is_64bit && !config->kernel_entry) {
        frame->State.gregs[FEXCore::X86State::REG_RDI] = (uint64_t)guest_argc;
        frame->State.gregs[FEXCore::X86State::REG_RSI] = argv_address;
        frame->State.gregs[FEXCore::X86State::REG_RDX] = envp_address;
    }

    /* Shadow call/return stack used by the JIT's return fast path. It must be
     * a real mapping with guard pages; an unset callret_sp faults at 0. */
    const size_t guard = mrc_host_page_size();
    const size_t callret_size =
        FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE;
    void *callret_allocation =
        mmap(nullptr, callret_size + 2 * guard, PROT_NONE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (callret_allocation == MAP_FAILED) return -6;
    void *callret_base = static_cast<uint8_t *>(callret_allocation) + guard;
    if (mprotect(callret_base, callret_size, PROT_READ | PROT_WRITE) != 0) {
        munmap(callret_allocation, callret_size + 2 * guard);
        return -7;
    }
    thread->CallRetStackBase = callret_base;
    frame->State.callret_sp =
        reinterpret_cast<uint64_t>(callret_base) + callret_size / 4;

    if (debug) fprintf(stderr, "[momfex] thread %p\n", (void *)thread);
    g_thread = thread;
    g_guest_window = config->needs_rebase ? config->rebase : 0;
    g_context = context.get();
    /* FEX's TSO emission uses ldapr/stlr, which fault on unaligned guest
     * addresses. The embedder must route SIGBUS/SIGSEGV into FEXCore's
     * unaligned-access handler. */
    stack_t fault_stack = {};
    fault_stack.ss_sp = g_fault_alt_stack;
    fault_stack.ss_size = sizeof(g_fault_alt_stack);
    sigaltstack(&fault_stack, nullptr);
    struct sigaction fault_action = {};
    fault_action.sa_sigaction = UnalignedFaultHandler;
    fault_action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&fault_action.sa_mask);
    sigaction(SIGBUS, &fault_action, nullptr);
    sigaction(SIGSEGV, &fault_action, nullptr);
    if (debug) {
        context->AddInstructionCallbackRange(config->entry, 0x1000);
        const char *trace = getenv("MOM_TRACE_RANGE");
        if (trace) {
            unsigned long long trace_base = 0, trace_size = 0;
            if (sscanf(trace, "%llx:%llx", &trace_base, &trace_size) == 2 &&
                trace_size)
                context->AddInstructionCallbackRange(trace_base, trace_size);
        }
    }
    g_sampling = 1;
    pthread_t sampler;
    /* The sampler reads host pointers; i386 RSP is a guest window offset. */
    if (debug && config->guest_cpu_type != MOM_CPU_TYPE_I386 &&
        pthread_create(&sampler, nullptr, SamplerThread, nullptr) == 0)
        pthread_detach(sampler);
    if (config->initializer_count && config->initializers &&
        config->initializer_stub) {
        if (debug) {
            fprintf(stderr, "[momfex] initializer vectors envp=%#llx apple=%#llx\n",
                    (unsigned long long)envp_address,
                    (unsigned long long)apple_address);
            const uint64_t vectors[] = {envp_address, apple_address};
            for (uint64_t vector : vectors) {
                if (!vector) continue;
                for (size_t i = 0; i < 64; i++) {
                    uint64_t string = 0;
                    memcpy(&string,
                           reinterpret_cast<const void *>(
                               static_cast<uintptr_t>(vector + i * 8)),
                           sizeof(string));
                    if (!string) break;
                    fprintf(stderr, "[momfex]   %s\n",
                            reinterpret_cast<const char *>(
                                static_cast<uintptr_t>(string)));
                }
            }
        }
        uint64_t initializer_sp = initial_sp;
        if (is_64bit && argv_address)
            initializer_sp = ((argv_address - 32) & ~(uint64_t)15) + 8;
        for (size_t i = 0; i < config->initializer_count; i++) {
            uint64_t sp = initializer_sp;
            uint64_t stub = config->initializer_stub;
            memcpy((void *)(uintptr_t)sp, &stub, sizeof(stub));
            /* A raw initializer entry has no caller-provided register state;
             * start from a zeroed guest GPR set instead of JIT leftovers. */
            memset(frame->State.gregs, 0, sizeof(frame->State.gregs));
            frame->State.rip = config->initializers[i];
            frame->State.gregs[FEXCore::X86State::REG_RSP] = sp;
            if (is_64bit) {
                frame->State.gregs[FEXCore::X86State::REG_RDI] =
                    static_cast<uint64_t>(guest_argc);
                frame->State.gregs[FEXCore::X86State::REG_RSI] = argv_address;
                frame->State.gregs[FEXCore::X86State::REG_RDX] = envp_address;
                frame->State.gregs[FEXCore::X86State::REG_RCX] = apple_address;
                frame->State.gregs[FEXCore::X86State::REG_R8] =
                    program_vars_address;
            }
            frame->StopRequestFlag = 0;
            if (debug)
                fprintf(stderr, "[momfex] initializer %zu at %#llx\n", i,
                        (unsigned long long)config->initializers[i]);
            context->ExecuteThread(thread);
            if (g_guest_exited) break;
        }
    } else {
        context->ExecuteThread(thread);
    }
    g_sampling = 0;
    if (debug) fprintf(stderr, "[momfex] ExecuteThread returned\n");
    context->DestroyThread(thread);
    munmap(callret_allocation, callret_size + 2 * guard);
    if (gs_allocation != MAP_FAILED) munmap(gs_allocation, gs_size);
    if (config->exit_status)
        *config->exit_status =
            g_guest_exited ? g_guest_exit_code : syscalls.exit_code();
    return 0;
}
