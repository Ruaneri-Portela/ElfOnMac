#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE 1

#include "eom/fex_backend.h"
#include "mrc/initial_stack.h"
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/AllocatorHooks.h>
#include <FEXCore/Utils/ArchHelpers/Arm64.h>
#include <FEXCore/Utils/LogManager.h>

#include <mach/mach.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <csignal>
#include <execinfo.h>
#include <sys/ucontext.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <vector>

namespace {

FEXCore::Context::Context *g_context;
FEXCore::Core::InternalThreadState *g_thread;

FEXCore::HostFeatures FetchHostFeatures() {
  FEXCore::HostFeatures features{};
  features.DCacheLineSize = 64;
  features.ICacheLineSize = 64;
  features.SupportsCacheMaintenanceOps = true;
  features.SupportsAES = false;
  features.SupportsCRC = false;
  features.SupportsAtomics = false;
  features.SupportsRCPC = false;
  features.SupportsRAND = false;
  features.SupportsSHA = false;
  features.SupportsPMULL_128Bit = false;
  features.SupportsCSSC = false;
  features.SupportsFCMA = false;
  features.SupportsFlagM = false;
  features.SupportsFlagM2 = false;
  features.SupportsRPRES = false;
  features.SupportsFRINTTS = false;
  features.SupportsECV = false;
  features.SupportsWFXT = false;
  features.SupportsAFP = false;
  features.SupportsMOPS = false;
  features.SupportsSVE128 = false;
  features.SupportsSVE256 = false;
  features.SupportsSVEBitPerm = false;
  features.SupportsAVX = false;
  features.SupportsAES256 = false;
  features.SupportsCPUIndexInTPIDRRO = false;
  features.CPUMIDRs.assign(1, 0);
  return features;
}

class EomSyscallHandler final : public FEXCore::HLE::SyscallHandler {
 public:
  explicit EomSyscallHandler(const eom_fex_config_t *config)
      : config_(config) {
    OSABI = FEXCore::HLE::SyscallOSABI::OS_GENERIC;
  }

  uint64_t HandleSyscall(FEXCore::Core::CpuStateFrame *frame,
                         FEXCore::HLE::SyscallArguments *) override {
    uint64_t args[6] = {
        frame->State.gregs[FEXCore::X86State::REG_RDI],
        frame->State.gregs[FEXCore::X86State::REG_RSI],
        frame->State.gregs[FEXCore::X86State::REG_RDX],
        frame->State.gregs[FEXCore::X86State::REG_R10],
        frame->State.gregs[FEXCore::X86State::REG_R8],
        frame->State.gregs[FEXCore::X86State::REG_R9],
    };
    uint64_t number =
        frame->State.gregs[FEXCore::X86State::REG_RAX];
    if (config_->guest_32bit) {
      const auto &g = frame->State.gregs;
      number = (uint32_t)g[FEXCore::X86State::REG_RAX];
      const int regs[] = {FEXCore::X86State::REG_RBX, FEXCore::X86State::REG_RCX,
                          FEXCore::X86State::REG_RDX, FEXCore::X86State::REG_RSI,
                          FEXCore::X86State::REG_RDI, FEXCore::X86State::REG_RBP};
      for (int i=0;i<6;i++) args[i]=(uint32_t)g[regs[i]];
    }
    if (!config_->guest_32bit && number == 158) {
      uint64_t operation =
          frame->State.gregs[FEXCore::X86State::REG_RDI];
      uint64_t address =
          frame->State.gregs[FEXCore::X86State::REG_RSI];
      uint64_t value = static_cast<uint64_t>(-22);
      if (operation == 0x1002) {
        frame->State.fs_cached = address;
        value = 0;
      } else if (operation == 0x1001) {
        frame->State.gs_cached = address;
        value = 0;
      }
      frame->State.rip += 2;
      frame->State.gregs[FEXCore::X86State::REG_RAX] = value;
      return value;
    }
    eom_fex_syscall_result_t result{};
    config_->dispatch_syscall(config_->syscall_context, number, args, &result);
    frame->State.rip += 2;
    if (result.exited) {
      exit_code_ = result.exit_code;
      frame->StopRequestFlag = 1;
      return 0;
    }
    uint64_t value = result.error
                         ? static_cast<uint64_t>(-(int64_t)result.error)
                         : result.value;
    frame->State.gregs[FEXCore::X86State::REG_RAX] = value;
    return value;
  }

  int exit_code() const { return exit_code_; }

  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(
      FEXCore::Core::InternalThreadState *,
      uint64_t address) override {
    FEXCore::HLE::ExecutableRangeInfo info{};
    uint64_t host_address = address;
    uint64_t guest_lo = config_->image_guest_base;
    uint64_t guest_hi = guest_lo + config_->image_size;
    if (config_->needs_rebase && address >= guest_lo &&
        address < guest_hi)
      host_address = address + config_->rebase;
    if (host_address >= config_->image_base &&
        host_address < config_->image_base + config_->image_size) {
      info.Base = host_address;
      info.Size = config_->image_size;
      info.Writable = false;
    } else if (config_->interp_base &&
               host_address >= config_->interp_base &&
               host_address < config_->interp_base + config_->interp_size) {
      info.Base = config_->interp_base;
      info.Size = config_->interp_size;
      info.Writable = false;
    }
    return info;
  }

  void MarkGuestExecutableRange(FEXCore::Core::InternalThreadState *,
                                uint64_t, uint64_t) override {}

  std::optional<FEXCore::ExecutableFileSectionInfo>
  LookupExecutableFileSection(FEXCore::Core::InternalThreadState *,
                              uint64_t) override {
    return std::nullopt;
  }

 private:
  const eom_fex_config_t *config_;
  int exit_code_{};
};

std::once_flag g_config_once;
struct sigaction g_previous_bus {};

// FEX's ARM64 acquire/release instructions require aligned addresses; x86 does not.
void HandleBusError(int signal, siginfo_t *info, void *context) {
  auto *uc = static_cast<ucontext_t *>(context);
  if (info && info->si_code == BUS_ADRALN && uc && g_context && g_thread) {
    auto &state = uc->uc_mcontext->__ss;
    const auto pc = state.__pc;
    if (g_context->IsAddressInCodeBuffer(g_thread, pc)) {
      FEXCore::Allocator::SetJITWriteProtect(false);
      auto skip = FEXCore::ArchHelpers::Arm64::HandleUnalignedAccess(
          g_thread, FEXCore::ArchHelpers::Arm64::UnalignedHandlerType::HalfBarrier,
          pc, reinterpret_cast<uint64_t *>(&state), true);
      FEXCore::Allocator::SetJITWriteProtect(true);
      if (skip) {
        state.__pc = pc + *skip;
        return;
      }
    }
  }
  if (g_previous_bus.sa_handler == SIG_IGN)
    return;
  if (g_previous_bus.sa_handler == SIG_DFL) {
    sigaction(signal, &g_previous_bus, nullptr);
    raise(signal);
  } else if (g_previous_bus.sa_flags & SA_SIGINFO) {
    g_previous_bus.sa_sigaction(signal, info, context);
  } else {
    g_previous_bus.sa_handler(signal);
  }
}

void DebugCrashHandler(int signal, siginfo_t *info, void *context) {
  ucontext_t *uc = reinterpret_cast<ucontext_t *>(context);
  uint64_t pc = 0;
#if defined(__aarch64__) || defined(__arm64__)
  if (uc) pc = uc->uc_mcontext->__ss.__pc;
#endif
  fprintf(stderr, "[eomfex] fatal signal %d pc=%#llx addr=%p\n",
          signal, (unsigned long long)pc, info ? info->si_addr : nullptr);
  if (g_thread) {
    auto &state = g_thread->CurrentFrame->State;
    fprintf(stderr,
            "[eomfex] guest rip=%#llx rsp=%#llx rax=%#llx rdi=%#llx rsi=%#llx\n",
            (unsigned long long)state.rip,
            (unsigned long long)state.gregs[FEXCore::X86State::REG_RSP],
            (unsigned long long)state.gregs[FEXCore::X86State::REG_RAX],
            (unsigned long long)state.gregs[FEXCore::X86State::REG_RDI],
            (unsigned long long)state.gregs[FEXCore::X86State::REG_RSI]);
  }
  _exit(128 + signal);
}

}  // namespace

extern "C" uint32_t eom_fex_abi_version(void) {
  return EOM_FEX_ABI_VERSION;
}

extern "C" const char *eom_fex_version_string(void) {
  return "FEXCore-Darwin (momo5502/FEX)";
}

extern "C" int eom_fex_run(const eom_fex_config_t *config) {
  if (!config || !config->entry || !config->dispatch_syscall)
    return -1;
  if (config->abi_version != EOM_FEX_ABI_VERSION)
    return -2;
  const bool debug = getenv("EOM_FEX_DEBUG") != nullptr;
  if (debug)
    fprintf(stderr,
            "[eomfex] entry=%#llx sp=%#llx base=%#llx size=%#llx\n",
            (unsigned long long)config->entry,
            (unsigned long long)config->stack_pointer,
            (unsigned long long)config->image_base,
            (unsigned long long)config->image_size);

  std::call_once(g_config_once, []() {
    FEXCore::Config::Initialize();
    FEXCore::Config::Load();
  });
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, config->guest_32bit ? "0" : "1");

  auto context = FEXCore::Context::Context::CreateNewContext(
      FetchHostFeatures());
  if (!context)
    return -3;
  if (debug)
    fprintf(stderr, "[eomfex] context created\n");
  EomSyscallHandler syscalls(config);
  context->SetSyscallHandler(&syscalls);
  FEXCore::SignalDelegator signals;
  context->SetSignalDelegator(&signals);
  if (config->needs_rebase) {
    context->SetNeedsWow64GuestRebase(true);
    context->SetWow64GuestRebaseValue(config->rebase);
  }
  context->SetPolledStopCheck(true);
  if (!context->InitCore())
    return -4;
  if (debug)
    fprintf(stderr, "[eomfex] core initialized\n");

  if (!config->stack_base || !config->stack_size ||
      config->stack_pointer < config->stack_base ||
      config->stack_pointer - config->stack_base > config->stack_size ||
      config->guest_argc < 0 || config->guest_envc < 0 ||
      config->guest_argc > 4096 || config->guest_envc > 4096)
    return -8;
  uint64_t initial_sp = 0;
  if (config->guest_32bit) {
    if (!config->needs_rebase || config->stack_base < config->rebase ||
        config->stack_pointer < config->rebase || config->guest_argc < 1)
      return -8;
    mrc_initial_stack_t stack{};
    stack.low = config->stack_base - config->rebase;
    stack.top = config->stack_pointer - config->rebase;
    stack.word_size = 4;
    stack.argc = config->guest_argc;
    stack.argv = config->guest_argv;
    stack.envc = config->guest_envc;
    stack.envp = config->guest_envp;
    const uint64_t empty_auxv[] = {0,0};
    stack.tail = config->guest_auxv ? config->guest_auxv : empty_auxv;
    stack.tail_count = config->guest_auxv ? config->guest_auxv_words : 2;
    if (stack.tail_count < 2 || (stack.tail_count & 1) ||
        stack.tail_count > 4096 || stack.tail[stack.tail_count-2] != 0) return -10;
    stack.context = const_cast<eom_fex_config_t *>(config);
    stack.write = [](void *opaque,uint64_t addr,const void *buf,size_t len)->int {
      auto *c=static_cast<eom_fex_config_t *>(opaque);
      uint64_t low=c->stack_base-c->rebase, top=c->stack_pointer-c->rebase;
      if(addr<low||addr>top||len>top-addr)return -1;
      std::memcpy(reinterpret_cast<void *>(c->rebase+addr),buf,len);return 0;
    };
    if (mrc_initial_stack_build(&stack,&initial_sp)) return -9;
  } else {
  uint64_t cursor = config->stack_pointer;
  std::vector<uint64_t> argv_addresses;
  std::vector<uint64_t> env_addresses;
  std::vector<uint64_t> stack_words;
  int argc = config->guest_argc > 0 ? config->guest_argc : 1;
  argv_addresses.resize(static_cast<size_t>(argc));
  for (int i = argc - 1; i >= 0; i--) {
    const char *text =
        config->guest_argv && config->guest_argv[i]
            ? config->guest_argv[i]
            : "guest";
    size_t length = std::strlen(text) + 1;
    if (length > cursor - config->stack_base)
      return -9;
    cursor -= length;
    std::memcpy(reinterpret_cast<void *>(cursor), text, length);
    argv_addresses[i] = cursor - (config->guest_32bit ? config->rebase : 0);
  }
  env_addresses.resize(static_cast<size_t>(config->guest_envc));
  for (int i = config->guest_envc - 1; i >= 0; i--) {
    const char *text =
        config->guest_envp && config->guest_envp[i]
            ? config->guest_envp[i]
            : "";
    size_t length = std::strlen(text) + 1;
    if (length > cursor - config->stack_base)
      return -9;
    cursor -= length;
    std::memcpy(reinterpret_cast<void *>(cursor), text, length);
    env_addresses[static_cast<size_t>(i)] = cursor - (config->guest_32bit ? config->rebase : 0);
  }
  cursor &= ~(uint64_t)15;
  if (cursor < config->stack_base)
    return -9;
  stack_words.reserve(static_cast<size_t>(argc) +
                      static_cast<size_t>(config->guest_envc) +
                      config->guest_auxv_words + 3);
  stack_words.push_back(static_cast<uint64_t>(argc));
  stack_words.insert(stack_words.end(), argv_addresses.begin(),
                     argv_addresses.end());
  stack_words.push_back(0);
  stack_words.insert(stack_words.end(), env_addresses.begin(),
                     env_addresses.end());
  stack_words.push_back(0);
  if (config->guest_auxv && config->guest_auxv_words >= 2) {
    bool terminated = false;
    for (uint32_t i = 0; i + 1 < config->guest_auxv_words; i += 2) {
      uint64_t type = config->guest_auxv[i];
      stack_words.push_back(type);
      stack_words.push_back(config->guest_auxv[i + 1]);
      if (type == 0) {
        terminated = true;
        break;
      }
    }
    if (!terminated)
      return -10;
  } else {
    stack_words.push_back(0);
    stack_words.push_back(0);
  }
  uint64_t words_size = stack_words.size() * (config->guest_32bit ? 4 : 8);
  if (words_size > cursor - config->stack_base)
    return -9;
  initial_sp = (cursor - words_size) & ~(uint64_t)15;
  if (initial_sp < config->stack_base)
    return -9;
  if (config->guest_32bit) {
    auto *out = reinterpret_cast<uint32_t *>(initial_sp);
    for (size_t i=0;i<stack_words.size();i++) out[i]=(uint32_t)stack_words[i];
    initial_sp -= config->rebase;
  } else std::memcpy(reinterpret_cast<void *>(initial_sp), stack_words.data(), words_size);
  }

  uint64_t thread_entry = config->entry;
  auto *thread = context->CreateThread(thread_entry, initial_sp, nullptr);
  if (!thread)
    return -5;
  if (debug)
    fprintf(stderr, "[eomfex] thread created rip=%#llx sp=%#llx\n",
            (unsigned long long)config->entry,
            (unsigned long long)initial_sp);
  FEXCore::Core::CPUState::gdt_segment gdt[32] {};
  auto *frame = thread->CurrentFrame;
  frame->State.segment_arrays
      [FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_GDT] = gdt;
  frame->State.segment_arrays
      [FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_LDT] = gdt;
  frame->State.cs_idx = 0;
  auto *cs = FEXCore::Core::CPUState::GetSegmentFromIndex(
      frame->State, frame->State.cs_idx);
  FEXCore::Core::CPUState::SetGDTBase(cs, 0);
  FEXCore::Core::CPUState::SetGDTLimit(cs, 0xFFFFF);
  cs->L = config->guest_32bit ? 0 : 1;
  cs->D = config->guest_32bit ? 1 : 0;
  frame->State.cs_cached = 0;
  if (config->tls_base)
    frame->State.fs_cached = config->tls_base;

  const long page_size = sysconf(_SC_PAGESIZE);
  if (page_size <= 0) {
    context->DestroyThread(thread);
    return -6;
  }
  const size_t guard = static_cast<size_t>(page_size);
  const size_t callret_size =
      FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE;
  void *callret_allocation =
      mmap(nullptr, callret_size + 2 * guard, PROT_NONE,
           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (callret_allocation == MAP_FAILED) {
    context->DestroyThread(thread);
    return -6;
  }
  void *callret_base =
      static_cast<uint8_t *>(callret_allocation) + guard;
  if (mprotect(callret_base, callret_size,
               PROT_READ | PROT_WRITE) != 0) {
    munmap(callret_allocation, callret_size + 2 * guard);
    context->DestroyThread(thread);
    return -7;
  }
  thread->CallRetStackBase = callret_base;
  frame->State.callret_sp =
      reinterpret_cast<uint64_t>(callret_base) + callret_size / 4;

  // Publish pointers only after all fallible thread setup is complete.
  g_context = context.get();
  g_thread = thread;
  // Keep debug handlers scoped to execution, not the host process lifetime.
  const int debug_signals[] = {SIGSEGV, SIGBUS, SIGILL};
  struct sigaction debug_previous[3] {};
  bool debug_installed[3] {};
  if (debug) {
    struct sigaction action {};
    action.sa_sigaction = DebugCrashHandler;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    for (size_t i = 0; i < 3; ++i)
      debug_installed[i] =
          sigaction(debug_signals[i], &action, &debug_previous[i]) == 0;
  }
  struct sigaction bus {};
  bus.sa_sigaction = HandleBusError;
  bus.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&bus.sa_mask);
  const bool installed = sigaction(SIGBUS, &bus, &g_previous_bus) == 0;
  context->ExecuteThread(thread);
  if (installed)
    sigaction(SIGBUS, &g_previous_bus, nullptr);
  for (size_t i = 0; i < 3; ++i)
    if (debug_installed[i])
      sigaction(debug_signals[i], &debug_previous[i], nullptr);
  g_thread = nullptr;
  g_context = nullptr;
  int exit_code = syscalls.exit_code();
  context->DestroyThread(thread);
  munmap(callret_allocation, callret_size + 2 * guard);
  if (config->exit_status)
    *config->exit_status = exit_code;
  return 0;
}
