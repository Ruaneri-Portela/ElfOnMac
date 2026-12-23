#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE 1
// FEXCore-Darwin adapter: exports the mom_fex_* plug-in ABI on top of the
// FEX fork's FEXCore shared library. Built only when MOM_FEXCORE_ROOT points
// at a FEX-Darwin checkout.
#include "mom/fex_backend.h"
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

namespace {
bool g_debug;
bool g_trace_regs;
int g_guest_exited;
int g_guest_exit_code;
volatile int g_sampling;
volatile unsigned long g_unaligned_count;
FEXCore::Core::InternalThreadState *g_thread;
FEXCore::Context::Context *g_context;
unsigned char g_fault_alt_stack[128 * 1024];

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
    features.SupportsAVX = false;
    features.SupportsAES256 = false;
    features.SupportsCPUIndexInTPIDRRO = false;

    const mrc_hardware_info_t *hardware = mrc_hardware();
    features.CPUMIDRs.assign(
        hardware->logical_cores ? hardware->logical_cores : 1, 0u);
    return features;
}

void DumpGuestFrames(const char *tag) {
    if (!g_thread) return;
    auto &state = g_thread->CurrentFrame->State;
    uint64_t rsp = state.gregs[FEXCore::X86State::REG_RSP];
    uint64_t rbp = state.gregs[FEXCore::X86State::REG_RBP];
    uint64_t munge_token = 0;
    uint64_t munge_token2 = 0;
    uint64_t gs0 = 0;
    uint64_t pthread_sig = 0;
    uint8_t pthread_flags[8] = {};
    mach_vm_size_t copied = 0;
    mach_vm_read_overwrite(mach_task_self(), 0x7ff84362a628,
                           sizeof(munge_token),
                           (mach_vm_address_t)(uintptr_t)&munge_token, &copied);
    mach_vm_read_overwrite(mach_task_self(), 0x7ff843387e70,
                           sizeof(munge_token2),
                           (mach_vm_address_t)(uintptr_t)&munge_token2, &copied);
    if (state.gs_cached) {
        mach_vm_read_overwrite(mach_task_self(), state.gs_cached,
                               sizeof(gs0),
                               (mach_vm_address_t)(uintptr_t)&gs0, &copied);
        if (gs0) {
            mach_vm_read_overwrite(mach_task_self(), gs0, sizeof(pthread_sig),
                                   (mach_vm_address_t)(uintptr_t)&pthread_sig,
                                   &copied);
            mach_vm_read_overwrite(mach_task_self(), gs0 + 0x48,
                                   sizeof(pthread_flags),
                                   (mach_vm_address_t)(uintptr_t)pthread_flags,
                                   &copied);
        }
    }
    uint64_t xored = pthread_sig ^ munge_token;
    fprintf(stderr,
            "[momfex] %s rip=%#llx rsp=%#llx rbp=%#llx\n"
            "[momfex]   gs_base=%#llx gs:[0]=%#llx [pthread]=%#llx token@0x7ff84362a628=%#llx token@0x7ff843387e70=%#llx\n"
            "[momfex]   xor(sig,token628)=%#llx expect=%#llx match=%d flags+0x48=%02x%02x%02x%02x%02x%02x%02x%02x\n",
            tag, (unsigned long long)state.rip, (unsigned long long)rsp,
            (unsigned long long)rbp,
            (unsigned long long)state.gs_cached,
            (unsigned long long)gs0,
            (unsigned long long)pthread_sig,
            (unsigned long long)munge_token,
            (unsigned long long)munge_token2,
            (unsigned long long)xored,
            (unsigned long long)gs0,
            (int)(xored == gs0),
            pthread_flags[0], pthread_flags[1], pthread_flags[2], pthread_flags[3],
            pthread_flags[4], pthread_flags[5], pthread_flags[6], pthread_flags[7]);
    for (int depth = 0; depth < 10 && rbp; depth++) {
        uint64_t pair[2] = {};
        mach_vm_size_t copied = 0;
        if (mach_vm_read_overwrite(mach_task_self(), rbp, sizeof(pair),
                                   (mach_vm_address_t)(uintptr_t)pair,
                                   &copied) != KERN_SUCCESS ||
            copied != sizeof(pair))
            break;
        fprintf(stderr, "[momfex] %s frame %d ret=%#llx rbp=%#llx\n", tag,
                depth, (unsigned long long)pair[1],
                (unsigned long long)pair[0]);
        if (pair[0] <= rbp) break;
        rbp = pair[0];
    }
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
                if (g_trace_regs)
                    fprintf(stderr,
                            " rax=%#llx rdi=%#llx rsi=%#llx rdx=%#llx "
                            "rbx=%#llx r14=%#llx r15=%#llx",
                            (unsigned long long)frame->State.gregs[FEXCore::X86State::REG_RAX],
                            (unsigned long long)frame->State.gregs[FEXCore::X86State::REG_RDI],
                            (unsigned long long)frame->State.gregs[FEXCore::X86State::REG_RSI],
                            (unsigned long long)frame->State.gregs[FEXCore::X86State::REG_RDX],
                            (unsigned long long)frame->State.gregs[FEXCore::X86State::REG_RBX],
                            (unsigned long long)frame->State.gregs[FEXCore::X86State::REG_R14],
                            (unsigned long long)frame->State.gregs[FEXCore::X86State::REG_R15]);
                fprintf(stderr, "\n");
            }
            return 0;
        }
        const uint64_t number = frame->State.gregs[FEXCore::X86State::REG_RAX];
        /* Private completion syscall used by the initializer stub. */
        if (number == UINT64_C(0x7fff0001)) {
            frame->StopRequestFlag = 1;
            frame->State.rip += 2;
            return 0;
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
        mom_fex_syscall_result_t result{};
        if (config_->guest_cpu_type == MOM_CPU_TYPE_X86_64 &&
            (number & 0xff000000u) == 0x02000000u &&
            ((number & 0xffffffu) == 520 || (number & 0xffffffu) == 521))
            DumpGuestFrames("terminate");
        if (g_debug)
            fprintf(stderr,
                    "[momfex] syscall %#llx rip=%#llx a0=%#llx a1=%#llx a2=%#llx\n",
                    (unsigned long long)number,
                    (unsigned long long)frame->State.rip,
                    (unsigned long long)arguments[0],
                    (unsigned long long)arguments[1],
                    (unsigned long long)arguments[2]);
        config_->host->dispatch_syscall(config_->host->context, number,
                                        arguments, &result);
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
        if (result.exited) {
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
            mach_vm_read_overwrite(mach_task_self(), rsp, sizeof(words),
                                   (mach_vm_address_t)(uintptr_t)words,
                                   &copied) == KERN_SUCCESS) {
            fprintf(stderr, "[momfex] stack:");
            for (size_t i = 0; i < copied / sizeof(uint64_t); i++)
                fprintf(stderr, " %#llx", (unsigned long long)words[i]);
            fprintf(stderr, "\n");
        }
        for (int depth = 0; depth < 8 && rbp; depth++) {
            uint64_t pair[2] = {};
            copied = 0;
            if (mach_vm_read_overwrite(mach_task_self(), rbp, sizeof(pair),
                                       (mach_vm_address_t)(uintptr_t)pair,
                                       &copied) != KERN_SUCCESS ||
                copied != sizeof(pair))
                break;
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
    if (uc && g_context && g_thread) {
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
    g_trace_regs = getenv("MOM_TRACE_REGS") != nullptr;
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
    int guest_argc = 0;
    if (config->kernel_entry) {
        /* Kernel entry contract from dyld's dyldStartup.s:
         *   sp -> mh, argc, argv[], NULL, envp[], NULL, apple[], NULL, strings
         * __dyld_start only needs RSP on x86-64. */
        int argc = config->guest_argc > 0 ? config->guest_argc : 1;
        if (argc > 64) argc = 64;
        uint64_t top = config->stack_pointer + 64;
        uint64_t cursor = top;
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
        cursor -= 8;
        uint64_t argc64 = (uint64_t)argc;
        memcpy((void *)(uintptr_t)cursor, &argc64, 8);
        cursor -= 8;
        uint64_t mh = config->image_base;
        memcpy((void *)(uintptr_t)cursor, &mh, 8);
        initial_sp = cursor;
    } else if (config->main_entry &&
               config->guest_cpu_type != MOM_CPU_TYPE_I386) {
        guest_argc = config->guest_argc > 0 ? config->guest_argc : 1;
        if (guest_argc > 64) guest_argc = 64;
        uint64_t top = config->stack_pointer + 64;
        uint64_t cursor = top;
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
        argv_address = cursor - (uint64_t)(guest_argc + 1) * sizeof(uint64_t);
        for (int i = 0; i < guest_argc; i++)
            memcpy((void *)(uintptr_t)(argv_address + (uint64_t)i * 8),
                   &string_addresses[i], 8);
        uint64_t zero = 0;
        memcpy((void *)(uintptr_t)(argv_address + (uint64_t)guest_argc * 8),
               &zero, 8);
        envp_address = argv_address + (uint64_t)(guest_argc + 1) * 8;
        memcpy((void *)(uintptr_t)envp_address, &zero, 8);
        initial_sp = (argv_address - 32) & ~(uint64_t)15;
        memcpy((void *)(uintptr_t)initial_sp, &config->return_stub, 8);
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
        /* Darwin's pthread/malloc TSD lives at %gs. Keep 16 bytes of padding
         * below the base: libSystem reads gs:[-8]. */
        gs_allocation = mmap(nullptr, gs_size, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (gs_allocation != MAP_FAILED) {
            memset(gs_allocation, 0, gs_size);
            frame->State.gs_cached =
                (uint64_t)(uintptr_t)gs_allocation + 16;
            /* Experiment: satisfy the pthread signature check
             * [gs] == gs ^ munge_token. */
            const char *munge = getenv("MOM_PTHREAD_MUNGE");
            if (munge && *munge) {
                uint64_t token = strtoull(munge, nullptr, 0);
                /* Two-level TSD model: gs:[0] points at the pthread_t and the
                 * signature lives at [pthread]. */
                uint64_t cthread = frame->State.gs_cached;
                uint64_t pthread = cthread + 0x1000;
                *(uint64_t *)(uintptr_t)cthread = pthread;
                *(uint64_t *)(uintptr_t)pthread = pthread ^ token;
            }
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
    if (debug && pthread_create(&sampler, nullptr, SamplerThread, nullptr) == 0)
        pthread_detach(sampler);
    if (config->initializer_count && config->initializers &&
        config->initializer_stub) {
        for (size_t i = 0; i < config->initializer_count; i++) {
            uint64_t sp = config->stack_pointer;
            uint64_t stub = config->initializer_stub;
            memcpy((void *)(uintptr_t)sp, &stub, sizeof(stub));
            /* A raw initializer entry has no caller-provided register state;
             * start from a zeroed guest GPR set instead of JIT leftovers. */
            memset(frame->State.gregs, 0, sizeof(frame->State.gregs));
            frame->State.rip = config->initializers[i];
            frame->State.gregs[FEXCore::X86State::REG_RSP] = sp;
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
