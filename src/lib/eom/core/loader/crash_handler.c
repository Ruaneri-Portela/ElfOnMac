/* Crash handler and recovery heuristics, extracted from loader.c. */
#define _XOPEN_SOURCE 700
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#include "eom/core/loader/crash_handler.h"

#include "eom/crash_output.h"
#include "eom/elfonmac.h"
#include "eom/x18_abi.h"

#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>

/* Thread-pointer access (same contract as loader.c). */
#if defined(__aarch64__) || defined(__arm64__)
#define EOM_READ_TP(dst) __asm__ volatile("mrs %0, tpidr_el0" : "=r"(dst))
#define EOM_READ_TPRO(dst) __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(dst))
#define EOM_WRITE_TP(val) __asm__ volatile("msr tpidr_el0, %0" ::"r"(val) : "memory")
#else
#define EOM_READ_TP(dst) ((dst) = (uintptr_t)pthread_self())
#define EOM_READ_TPRO(dst) ((dst) = (uintptr_t)pthread_self())
#define EOM_WRITE_TP(val) ((void)(val))
#endif
extern uintptr_t g_host_tp;
extern int g_virtual_tp;
extern uintptr_t g_guest_tp_good;
extern uintptr_t eom_tp_slots_base(void);
extern void eom_tp_slots_dump(void);

/* Diagnostic recoveries can return normally. If diagnostics themselves
 * fault, never recurse through stdio, malloc or the VM registry again.
 * This guard reduces damage; the recovery body is not fully
 * async-signal-safe and must still be audited. */
static __thread volatile sig_atomic_t crash_depth;
static int crash_log_fd = -1;
static void crash_scope_leave(volatile sig_atomic_t **depth) { **depth = 0; }


#if defined(__aarch64__) || defined(__arm64__)
/* Kernel-mediated reads fail cleanly for unmapped or unreadable addresses.
 * Never dereference the faulting PC/SP directly inside a fault handler. */
static int crash_read(uint64_t address, void *out, size_t size) {
  mach_vm_size_t copied = 0;
  if (!address || size > UINT64_MAX - address)
    return 0;
  return mach_vm_read_overwrite(mach_task_self(), address, size,
                               (mach_vm_address_t)(uintptr_t)out,
                               &copied) == KERN_SUCCESS && copied == size;
}
static int crash_address_mapped(uint64_t address) {
  mach_vm_address_t region = (mach_vm_address_t)address;
  mach_vm_size_t size = 0;
  vm_region_basic_info_data_64_t info;
  mach_port_t object = MACH_PORT_NULL;
  mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
  kern_return_t kr = mach_vm_region(
      mach_task_self(), &region, &size, VM_REGION_BASIC_INFO_64,
      (vm_region_info_t)&info, &count, &object);
  if (object != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), object);
  return kr == KERN_SUCCESS && region <= address &&
         address - region < size &&
         (info.protection & (VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE));
}
#endif

/* Environment is read once when the handler is installed: getenv() is not
 * async-signal-safe if another thread mutates the environment later. */
typedef struct {
  int debug, dump, full, stack, scan, step_guard_on;
  int no_tp_recover, ptr_recover;
  const char *step_guard;
  size_t page;
  uintptr_t step_guard_addr;
} crash_config;
static crash_config g_crash_cfg;

static void crash_config_load(void) {
  const char *v;
#define EOM_CFG_FLAG(name, field)                                                   \
  do {                                                                             \
    v = getenv(name);                                                              \
    g_crash_cfg.field = v && *v;                                                    \
  } while (0)
  EOM_CFG_FLAG("ELFONMAC_DEBUG", debug);
  EOM_CFG_FLAG("EOM_CRASH_DUMP", dump);
  EOM_CFG_FLAG("EOM_CRASH_FULL", full);
  EOM_CFG_FLAG("EOM_CRASH_STACK", stack);
  EOM_CFG_FLAG("EOM_CRASH_SCAN", scan);
  EOM_CFG_FLAG("EOM_NO_TP_RECOVER", no_tp_recover);
  EOM_CFG_FLAG("EOM_PTR_RECOVER", ptr_recover);
#undef EOM_CFG_FLAG
  g_crash_cfg.step_guard = getenv("EOM_STEP_GUARD");
  g_crash_cfg.step_guard_on = g_crash_cfg.step_guard && *g_crash_cfg.step_guard;
  g_crash_cfg.page = (size_t)sysconf(_SC_PAGESIZE);
  g_crash_cfg.step_guard_addr =
      g_crash_cfg.step_guard_on ? (uintptr_t)strtoull(g_crash_cfg.step_guard, NULL, 0) : 0;
}

/* Per-thread host altstack for SA_ONSTACK crash delivery. Guest thread
 * stacks can be tiny (128 KiB), and a handler fault on an exhausted stack
 * dies silently. Each thread owns its buffer; a pthread key releases it at
 * thread exit. Replaces the former process-wide static buffer. */
static pthread_key_t eom_altstack_key;
static pthread_once_t eom_altstack_once = PTHREAD_ONCE_INIT;
static int eom_altstack_key_ok;
static void eom_altstack_free(void *p) { free(p); }
static void eom_altstack_key_init(void) {
  eom_altstack_key_ok =
      pthread_key_create(&eom_altstack_key, eom_altstack_free) == 0;
}
void eom_crash_altstack_install(void) {
  pthread_once(&eom_altstack_once, eom_altstack_key_init);
  if (!eom_altstack_key_ok || pthread_getspecific(eom_altstack_key))
    return;
  void *p = malloc(1 << 16);
  if (!p)
    return;
  stack_t ss;
  memset(&ss, 0, sizeof(ss));
  ss.ss_sp = p;
  ss.ss_size = 1 << 16;
  if (sigaltstack(&ss, NULL) != 0) {
    free(p);
    return;
  }
  /* On failure the altstack stays installed, so the buffer is kept. */
  pthread_setspecific(eom_altstack_key, p);
}

static void crash_handler_body(int sig, siginfo_t *si, void *ctx);

static void crash_handler(int sig, siginfo_t *si, void *ctx) {
  if (crash_depth) {
    static const char msg[] = "[CRASH] recursive fault in diagnostic handler\n";
    (void)write(STDERR_FILENO, msg, sizeof(msg) - 1);
    _exit(128 + sig);
  }
  crash_depth = 1;
  volatile sig_atomic_t *scope __attribute__((cleanup(crash_scope_leave))) = &crash_depth;
  if (crash_log_fd >= 0 && crash_log_fd != STDERR_FILENO)
    (void)dup2(crash_log_fd, STDERR_FILENO);
  crash_handler_body(sig, si, ctx);
}

static void crash_handler_body(int sig, siginfo_t *si, void *ctx) {
  ucontext_t *uc = (ucontext_t *)ctx;
  if (!uc || !uc->uc_mcontext)
    _exit(128 + sig);
#if defined(__aarch64__) || defined(__arm64__)
  {
    extern int eom_arm64_tp_trap(uint64_t, void *);
    if (sig == SIGTRAP && eom_arm64_tp_trap((uint64_t)uc->uc_mcontext->__ss.__pc, uc))
      return;
  }
  /* Hardware watchpoint diagnostic: log the slot value, step over the
   * watched access and re-arm, instead of dying on the first hit. */
  {
    extern uintptr_t g_watch_slot;
    static __thread int stepping;
    if (g_watch_slot && (sig == SIGTRAP || sig == SIGILL || sig == SIGSEGV || sig == SIGBUS)) {
      uint64_t value = 0;
      memcpy(&value, (void *)g_watch_slot, sizeof(value));
      eom_crash_write( "[HW-WATCH] hit pc=%#llx at=%#llx val=%#llx phase=%s sig=%d\n",
              (unsigned long long)uc->uc_mcontext->__ss.__pc,
              (unsigned long long)g_watch_slot, (unsigned long long)value,
              stepping ? "step" : "watch", sig);
      if (!stepping) {
        eom_hw_watch_clear();
        eom_hw_singlestep(1);
        stepping = 1;
      } else {
        eom_hw_singlestep(0);
        (void)eom_hw_watch(g_watch_slot);
        stepping = 0;
      }
      return;
    }
  }
  eom_syscall_ring_dump();
  if (g_crash_cfg.debug)
    {
      uint32_t ci = 0;
      int cr = crash_read(uc->uc_mcontext->__ss.__pc, &ci, sizeof(ci));
      eom_crash_write( "[CRASH-HANDLER] pid=%d sig=%d addr=%p pc=%#llx ins=%s%08x\n",
              getpid(), sig, si->si_addr,
              (unsigned long long)uc->uc_mcontext->__ss.__pc,
              cr ? "" : "?", ci);
    }
#endif
#if defined(__x86_64__)
  {
    /* Step-guard diagnostic: let the faulting write run alone, then the
     * SIGTRAP handler logs it and re-protects the page. */
    extern uintptr_t eom_step_guard_slot, eom_step_writer_pc;
    extern int eom_step_guard_active;
    if (g_crash_cfg.step_guard_on && (sig == SIGSEGV || sig == SIGBUS)) {
      size_t pg = g_crash_cfg.page;
      uintptr_t ga = g_crash_cfg.step_guard_addr & ~(uintptr_t)(pg - 1);
      uintptr_t fa = (uintptr_t)si->si_addr;
      if (fa >= ga && fa < ga + pg) {
        eom_step_guard_slot = fa;
        eom_step_writer_pc = uc->uc_mcontext->__ss.__rip;
        eom_step_guard_active = 1;
        mprotect((void *)ga, pg, PROT_READ | PROT_WRITE);
        uc->uc_mcontext->__ss.__rflags |= 0x100; /* single step */
        return;
      }
    }
  }
  eom_crash_write( "[CRASH] sig=%d addr=%p rip=0x%llx rsp=0x%llx\n", sig,
          si->si_addr,
          (unsigned long long)uc->uc_mcontext->__ss.__rip,
          (unsigned long long)uc->uc_mcontext->__ss.__rsp);
  if (g_crash_cfg.debug) {
    Dl_info hi;
    uintptr_t rip = (uintptr_t)uc->uc_mcontext->__ss.__rip;
    if (dladdr((void *)rip, &hi) && hi.dli_fname)
      eom_crash_write( "[CRASH] rip host %s+%#llx sym=%s\n", hi.dli_fname,
              (unsigned long long)(rip - (uintptr_t)hi.dli_fbase),
              hi.dli_sname ? hi.dli_sname : "?");
  }
  if (g_crash_cfg.debug)
    eom_crash_write(
            "[CRASH-REG] rax=%#llx rbx=%#llx rcx=%#llx rdx=%#llx rsi=%#llx "
            "rdi=%#llx rbp=%#llx r8=%#llx r9=%#llx r10=%#llx r11=%#llx "
            "r12=%#llx r13=%#llx r14=%#llx r15=%#llx rflags=%#llx\n",
            (unsigned long long)uc->uc_mcontext->__ss.__rax,
            (unsigned long long)uc->uc_mcontext->__ss.__rbx,
            (unsigned long long)uc->uc_mcontext->__ss.__rcx,
            (unsigned long long)uc->uc_mcontext->__ss.__rdx,
            (unsigned long long)uc->uc_mcontext->__ss.__rsi,
            (unsigned long long)uc->uc_mcontext->__ss.__rdi,
            (unsigned long long)uc->uc_mcontext->__ss.__rbp,
            (unsigned long long)uc->uc_mcontext->__ss.__r8,
            (unsigned long long)uc->uc_mcontext->__ss.__r9,
            (unsigned long long)uc->uc_mcontext->__ss.__r10,
            (unsigned long long)uc->uc_mcontext->__ss.__r11,
            (unsigned long long)uc->uc_mcontext->__ss.__r12,
            (unsigned long long)uc->uc_mcontext->__ss.__r13,
            (unsigned long long)uc->uc_mcontext->__ss.__r14,
            (unsigned long long)uc->uc_mcontext->__ss.__r15,
            (unsigned long long)uc->uc_mcontext->__ss.__rflags);
  {
    uintptr_t moff = 0;
    const char *mn =
        eom_module_name((uintptr_t)uc->uc_mcontext->__ss.__rip, &moff);
    if (mn)
      eom_crash_write( "[CRASH] rip in %s+%#llx\n", mn,
              (unsigned long long)moff);
    /* Resolve guest return addresses on the stack: identifies who called
     * the failing libc function (e.g. free with an invalid pointer). */
    if (g_crash_cfg.debug) {
      uint64_t sw[32] = {0};
      mach_vm_size_t sg = 0;
      if (mach_vm_read_overwrite(
              mach_task_self(),
              (mach_vm_address_t)uc->uc_mcontext->__ss.__rsp, sizeof(sw),
              (mach_vm_address_t)(uintptr_t)sw,
              &sg) == KERN_SUCCESS) {
        for (int k = 0; k < (int)(sg / sizeof(sw[0])); k++) {
          uintptr_t soff = 0;
          const char *sm = eom_module_name(sw[k], &soff);
          if (sm)
            eom_crash_write( "[CRASH] stk[%d]=%s+%#llx\n", k, sm,
                    (unsigned long long)soff);
          else if (sw[k] > 0x100000000ULL) {
            Dl_info hi;
            if (dladdr((void *)(uintptr_t)sw[k], &hi) && hi.dli_fname)
              eom_crash_write( "[CRASH] stk[%d]=host %s+%#llx sym=%s\n", k,
                      hi.dli_fname,
                      (unsigned long long)(sw[k] - (uintptr_t)hi.dli_fbase),
                      hi.dli_sname ? hi.dli_sname : "?");
          } else if (sw[k] > 0x1000) {
            eom_crash_write( "[CRASH] stk[%d]=%#llx\n", k,
                    (unsigned long long)sw[k]);
          }
        }
      }
      /* Memory around the pointer being freed: the corruption pattern
       * (zeros / ASCII / pointers) hints at the overflowing writer. */
      uintptr_t fp = (uintptr_t)uc->uc_mcontext->__ss.__rdi;
      if (fp > 0x10000) {
        uintptr_t poff = 0;
        const char *pmod = eom_module_name(fp, &poff);
        eom_crash_write( "[CRASH] freed=%#llx in %s+%#llx\n",
                (unsigned long long)fp, pmod ? pmod : "?",
                (unsigned long long)poff);
        uint8_t mb[64] = {0};
        mach_vm_size_t mg = 0;
        uintptr_t mbase = fp - 32;
        if (mach_vm_read_overwrite(mach_task_self(),
                                   (mach_vm_address_t)mbase, sizeof(mb),
                                   (mach_vm_address_t)(uintptr_t)mb,
                                   &mg) == KERN_SUCCESS && mg == sizeof(mb)) {
          for (int row = 0; row < 64; row += 16) {
            eom_crash_write( "[CRASH] mem%+#x=", row - 32);
            for (int c = 0; c < 16; c++)
              eom_crash_write( " %02x", mb[row + c]);
            eom_crash_write( "\n");
          }
        }
      }
    }
    uint8_t cb[16] = {0};
    mach_vm_size_t cg = 0;
    uint64_t cbase = uc->uc_mcontext->__ss.__rip - 2;
    if (mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)cbase,
                               sizeof(cb), (mach_vm_address_t)(uintptr_t)cb,
                               &cg) == KERN_SUCCESS && cg == sizeof(cb))
      eom_crash_write(
              "[CRASH] code@rip-2=%02x %02x %02x %02x %02x %02x %02x %02x "
              "%02x %02x %02x %02x %02x %02x %02x %02x\n",
              cb[0], cb[1], cb[2], cb[3], cb[4], cb[5], cb[6], cb[7],
              cb[8], cb[9], cb[10], cb[11], cb[12], cb[13], cb[14], cb[15]);
    if (cb[0] == 0xE9) {
      int32_t rel;
      memcpy(&rel, cb + 1, sizeof(rel));
      eom_crash_write( "[CRASH] e9 tramp=%#llx\n",
              (unsigned long long)(cbase + 5 + (int64_t)rel));
    }
  }
#elif defined(__aarch64__) || defined(__arm64__)
  {
    extern int eom_guest_jit_write_fault(int sig, siginfo_t *info, void *ctx);
    if (eom_guest_jit_write_fault(sig, si, uc)) {
      arch_restore_x18_on_resume(uc);
      return;
    }
    uint64_t pc = (uint64_t)uc->uc_mcontext->__ss.__pc;
    uint64_t lr = (uint64_t)uc->uc_mcontext->__ss.__lr;
    uint64_t sp = (uint64_t)uc->uc_mcontext->__ss.__sp;
    uint64_t far = (uint64_t)uc->uc_mcontext->__es.__far;
    int64_t b = guest_bias();
    /* pc - bias is only meaningful for code running straight from the
     * image. A JIT block lives in a separate buffer, so prefer the
     * module-relative offset from the code map (same meaning as pc - bias
     * for image code) and keep the subtraction as a last resort. */
    uint64_t pc_guest = pc - (uint64_t)b, lr_guest = lr - (uint64_t)b;
    /* Custom x18 toggle traps are not recoverable merely from a nearby
     * return address. They follow the normal fatal diagnostic path. */
    /* EOM_CRASH_SCAN: several threads may fault together; park all but the
     * first so its dump and scan are not interleaved or cut short by
     * another handler's _exit. */
    if (g_crash_cfg.scan) {
      static int scan_owner;
      if (__atomic_exchange_n(&scan_owner, 1, __ATOMIC_RELAXED)) {
        for (;;) {
          struct timespec ts = {1, 0};
          nanosleep(&ts, NULL);
        }
      }
    }
    /* O kernel Linux emula a leitura de alguns registos de sistema a EL0
     * (MIDR_EL1 com HWCAP_CPUID, CTR_EL0, ...); o macOS levanta SIGILL.
     * Emulamos o MRS e avancamos o pc. */
    if (sig == SIGILL && pc) {
      uint32_t ins = 0;
      int readable = crash_read(pc, &ins, sizeof(ins));
      uint32_t op = ins & 0xffffffe0u;
      if (g_crash_cfg.debug)
        eom_crash_write( "[MRSDBG] sig=%d pc=%#llx ins=%#x readable=%d op=%#x\n",
                sig, (unsigned long long)pc, ins, readable, op);
      /* MIDR/CTR/DCZID are emulated explicitly; the whole ID register space
       * (S3_0_C0_*) is answered conservatively with 0 so feature probing
       * never dies with SIGILL. */
      if (readable && (op == 0xd5380000u || op == 0xd53b0020u ||
                       op == 0xd53b00e0u || (op & 0xfffff000u) == 0xd5380000u)) {
        unsigned rt = ins & 31;
        uint64_t val = op == 0xd5380000u ? 0x410fd034ULL   /* MIDR_EL1: Cortex-A53 */
                     : op == 0xd53b0020u ? 0x8444c004ULL  /* CTR_EL0 */
                     : op == 0xd53b00e0u ? 0x4ULL         /* DCZID_EL0 */
                     /* ID_AA64PFR0_EL1: EL0/EL1 AArch64, FP+AdvSIMD, no SVE */
                     : op == 0xd5380400u ? 0xff0011ULL
                                        : 0ULL;
        uint64_t *regs2 = uc->uc_mcontext->__ss.__x;
        if (rt < 29) regs2[rt] = val;
        else if (rt == 29) uc->uc_mcontext->__ss.__fp = val;
        else if (rt == 30) uc->uc_mcontext->__ss.__lr = val;
        uc->uc_mcontext->__ss.__pc = pc + 4;
        arch_restore_x18_on_resume(uc);
        if (g_crash_cfg.debug)
          eom_crash_write( "[RECOVER] mrs x%u (sysreg %#x) -> %#llx\n", rt, op,
                  (unsigned long long)val);
        return;
      }
    }
    /* Junk-TP fault recovery: TPIDR_EL0 occasionally contains small host
     * junk (0x2..0x2xxx) when guest code runs between syscalls, so a guest
     * TLS access ([TP+off]) faults at a small address. Recover only when
     * the fault is very likely TP-derived:
     *  (a) a backward scan finds `mrs xRt, tpidr_el0` feeding the faulting
     *      base register within the previous 6 instructions (the usual
     *      IE-TLS pattern: blr __tls_get_addr; mrs xB, TP; ldr [xB, xOff]);
     *      the base register then holds raw junk TP -> set it to the good
     *      guest TP of this thread.
     *  (b) operand==0 (errno pattern TP-0xa4 already applied to the base
     *      register): preserve the delta relative to EL0 at handler entry
     *      when that still looks like the same junk TP.
     * A per-PC streak cap prevents recovery loops on unrelated faults. */
    /* A negative TLS displacement may underflow when the saved TP is zero
     * (musl errno is TP-0xa4). Restrict recovery to the known offsets. */
    int negative_tls = far == (uint64_t)-0xa4 || far == (uint64_t)-104;
    /* musl's a_crash() is a store to a bad address followed by brk. Such a
     * deliberate trap must terminate, never be "recovered" (that looped
     * forever re-entering the same crashing instruction). */
    uint32_t next_ins = 0;
    int deliberate_trap =
        pc && crash_read(pc + 4, &next_ins, sizeof(next_ins)) &&
        (next_ins & 0xffe0001fu) == 0xd4200000u;
    if ((sig == SIGSEGV || sig == SIGBUS) && (far < 0x10000 || negative_tls) && pc &&
        !deliberate_trap && !g_crash_cfg.no_tp_recover) {
      uint64_t cur = 0;
      EOM_READ_TP(cur);
      uint64_t good = g_thread_guest_tp_good > 0x10000
                          ? g_thread_guest_tp_good
                          : g_guest_tp_good > 0x10000 ? g_guest_tp_good
                                                      : g_guest_tp;
      uintptr_t moff = 0;
      if (good > 0x10000 && eom_module_name(pc, &moff)) {
        static int tp_recoveries;
        static uint64_t tp_last_pc;
        static int tp_pc_streak;
        if (pc == tp_last_pc)
          tp_pc_streak++;
        else {
          tp_last_pc = pc;
          tp_pc_streak = 1;
        }
        if (tp_recoveries <= 1000000 && tp_pc_streak <= 100) {
          uint64_t *regs = uc->uc_mcontext->__ss.__x;
          int fixed = -1;
          int derived = -1;
          uint64_t nv = 0;
          uint64_t derived_nv = 0;
          /* The faulting instruction can use a TP value loaded earlier
           * through a stack record, so a nearby MRS scan alone may select
           * an unrelated register. Prefer the actual memory base when it
           * still equals the junk TP (or a known errno-adjusted TP). */
          uint32_t fault_ins = 0;
          if (cur < 0x10000 && crash_read(pc, &fault_ins, sizeof(fault_ins))) {
            unsigned rn = (fault_ins >> 5) & 31;
            uint64_t base = rn == 31 ? sp : rn < 29 ? regs[rn] : UINT64_MAX;
            int64_t delta = (int64_t)base - (int64_t)cur;
            uint64_t distance = far > base ? far - base : base - far;
            int memory_ins =
                (fault_ins & 0x3b000000u) == 0x39000000u ||
                (fault_ins & 0x3b200c00u) == 0x38000000u ||
                (fault_ins & 0x3b200c00u) == 0x38000400u ||
                (fault_ins & 0x3b200c00u) == 0x38000c00u ||
                (fault_ins & 0x3b200c00u) == 0x38200800u ||
                (fault_ins & 0x3a000000u) == 0x28000000u ||
                (fault_ins & 0x0f000000u) == 0x0c000000u;
            /* TLS structures may be addressed through a derived base such
             * as TP-0xc8 (in addition to the errno TP-0xa4 pattern). */
            if (rn < 29 && base < 0x10000 &&
                memory_ins &&
                delta >= -0x400 && delta <= 0x100 &&
                distance <= 0x1000) {
              fixed = (int)rn;
              nv = (uint64_t)((int64_t)good + delta);
            }
          }
          /* (a) mrs-fed base register */
          for (int k = 1; !negative_tls && k <= 6 && fixed < 0; k++) {
            uint32_t ins = 0;
            if (pc < (uint64_t)4 * k ||
                !crash_read(pc - (uint64_t)4 * k, &ins, sizeof(ins)))
              break;
            if ((ins & 0xFFFFFFE0u) != 0xD53BD040u)
              continue; /* not MRS Rt, TPIDR_EL0 */
            unsigned rt = ins & 31;
            if (rt >= 29 || regs[rt] >= 0x10000)
              continue;
            int64_t operand = (int64_t)far - (int64_t)regs[rt];
            if (operand < -0x1000 || operand > 0x1000)
              continue;
            fixed = (int)rt;
            nv = good;
            uint32_t fault_ins = 0;
            if (crash_read(pc, &fault_ins, sizeof(fault_ins))) {
              unsigned rn = (fault_ins >> 5) & 31;
              if (rn < 29 && rn != rt && regs[rn] < 0x10000) {
                int64_t base_delta =
                    (int64_t)regs[rn] - (int64_t)regs[rt];
                if (base_delta >= -0x1000 && base_delta <= 0x1000 &&
                    (base_delta >= 0 ||
                     good >= (uint64_t)(-base_delta))) {
                  derived = (int)rn;
                  derived_nv = (uint64_t)((int64_t)good + base_delta);
                }
              }
            }
          }
          /* (b) operand==0: base already has the TLS delta applied
           * (errno: TP-0xa4 musl / TP-104 glibc). Only recover on an
           * exact known delta vs cur; a tag mismatch between the `mrs`
           * junk value and handler EL0 would otherwise misplace the
           * access by ~0x1000 and corrupt neighbouring TLS fields. */
          if (fixed < 0 && cur < 0x10000 && (far >= 0x100 || negative_tls)) {
            for (int i = 0; i < 29; i++) {
              if ((!negative_tls && regs[i] >= 0x10000) || far != regs[i])
                continue;
              int64_t delta = negative_tls ? (int64_t)far :
                                             (int64_t)regs[i] - (int64_t)cur;
              if (delta != 0 && delta != -0xa4 && delta != -104)
                continue;
              fixed = i;
              nv = good + (uint64_t)delta;
              break;
            }
          }
          if (fixed >= 0) {
            tp_recoveries++;
            if (g_crash_cfg.debug)
              eom_crash_write(
                      "[RECOVER-TP] far=%#llx x%d %#llx->%#llx derived=%d "
                      "%#llx->%#llx\n",
                      (unsigned long long)far, fixed,
                      (unsigned long long)regs[fixed],
                      (unsigned long long)nv, derived,
                      (unsigned long long)(derived >= 0 ? regs[derived] : 0),
                      (unsigned long long)derived_nv);
            uint64_t old_value = regs[fixed];
            regs[fixed] = nv;
            if (derived >= 0)
              regs[derived] = derived_nv;
            /* Some loader routines spill an errno/TLS pointer before a
             * syscall and reload it after the hook returns. Repair that
             * exact stack slot too, or the next access reuses the stale TP. */
            uint64_t sp = uc->uc_mcontext->__ss.__sp;
            for (int k = 1; k <= 16 && pc >= (uint64_t)(4 * k); k++) {
              uint32_t prev = 0;
              if (!crash_read(pc - (uint64_t)(4 * k), &prev, sizeof(prev)))
                continue;
              if ((prev & 0xFFC003E0u) != 0xF90003E0u ||
                  (prev & 31) != (unsigned)fixed)
                continue;
              uint64_t slot =
                  sp + (uint64_t)((prev >> 10) & 0xfff) * sizeof(uint64_t);
              uint64_t spilled = 0;
              if (slot >= sp && slot - sp < 0x1000 &&
                  crash_read(slot, &spilled, sizeof(spilled)) &&
                  spilled == old_value)
                memcpy((void *)(uintptr_t)slot, &nv, sizeof(nv));
              break;
            }
            if (cur < 0x10000 && !g_virtual_tp)
              EOM_WRITE_TP(good);
            return;
          }
        }
      }
    }
    /* Recuperacao de ponteiros nao relocalizados: um ET_EXEC forcado a
     * carregar com bias (macOS nao permite mapear < 4 GB) pode conter
     * ponteiros absolutos que ninguem relocalizou. Se o acesso falhou
     * exatamente num endereco virtual do convidado, corrigimos o registo
     * culpado no contexto guardado e retomamos a instrucao. */
    if ((sig == SIGSEGV || sig == SIGBUS) && far >= 0x10000 && !deliberate_trap) {
      uint64_t vlo = 0, vhi = 0;
      arch_image_range(&vlo, &vhi);
      /* A fault inside the guest image is the classic unrelocated absolute
       * pointer: recover it even without EOM_PTR_RECOVER. A raw (unbiased)
       * guest VA lands below the host image; accept it when adding the load
       * bias reaches mapped guest memory (image or heap). */
      int in_image = vlo && far >= vlo && far < vhi;
      int raw_va = b && vlo && far >= 0x10000 && far < vlo &&
                   crash_address_mapped(far + b);
      if (g_crash_cfg.debug) {
        uint64_t *dr = uc->uc_mcontext->__ss.__x;
        eom_crash_write(
                "[RECOVER-DBG] prefer=%d b=%#llx vlo=%#llx vhi=%#llx far=%#llx raw=%d biased_map=%d\n",
                g_prefer_low_mmap, (unsigned long long)b, (unsigned long long)vlo,
                (unsigned long long)vhi, (unsigned long long)far, raw_va,
                b ? crash_address_mapped(far + b) : 0);
        for (int i = 0; i < 29; i++)
          if (dr[i] >= far - 0x1000 && dr[i] <= far + 0x1000)
            eom_crash_write( "[RECOVER-DBG]   x%d=%#llx\n", i,
                    (unsigned long long)dr[i]);
      }
      if ((g_crash_cfg.ptr_recover || in_image) && b && vlo &&
          (in_image || raw_va)) {
        static int recoveries;
        uint64_t *regs = uc->uc_mcontext->__ss.__x;
        if (recoveries < 100000) {
          int fallback_reg = -1;
          uint64_t fallback_old = 0, fallback_new = 0;
          /* salto indireto para um vaddr cru: pc == far */
          if (pc == far) {
            for (int i = 0; i < 29; i++) {
              if (regs[i] == far) {
                regs[i] = (uint64_t)((int64_t)regs[i] + b);
                uc->uc_mcontext->__ss.__pc = regs[i];
                recoveries++;
                arch_restore_x18_on_resume(uc);
                if (g_crash_cfg.debug)
                  eom_crash_write( "[RECOVER] br far=%#llx x%d -> %#llx\n",
                          (unsigned long long)far, i,
                          (unsigned long long)regs[i]);
                return;
              }
            }
          }
          for (int i = 0; i < 29; i++) {
            if (raw_va ? regs[i] == far
                       : (regs[i] >= far - 0x1000 && regs[i] <= far + 0x1000)) {
              uint64_t old = regs[i];
              uint64_t biased = (uint64_t)((int64_t)regs[i] + b);
              /* A raw VA can fall inside the image's reserved span but in a
               * PROT_NONE PT_LOAD gap. Retrying with that biased pointer just
               * loops on SIGBUS and can turn an invalid guest pointer into a
               * misleading recovered access. */
              if (!crash_address_mapped(biased))
                continue;
              /* Sticky fix: if the faulting base register was just loaded
               * from a GOT/.data slot (ldr xRt,[xRn,#imm] within the last
               * 8 instructions) and that slot still holds the raw VA,
               * write the biased value back so future loads are correct
               * without re-faulting (this is the ET_EXEC-at-bias missing
               * relocation case the loader scan cannot cover safely). */
              int sticky = 0;
              uintptr_t lr_off = 0;
              uint64_t scan_pc = eom_module_name(lr, &lr_off) ? lr : pc;
              for (int k = 1; k <= 12 && !sticky; k++) {
                uint32_t ins = 0;
                if (scan_pc < (uint64_t)4 * k ||
                    !crash_read(scan_pc - (uint64_t)4 * k, &ins, sizeof(ins)))
                  break;
                if ((ins & 0xFFC00000u) != 0xF9400000u)
                  continue; /* not LDR Xt,[Xn,#imm] */
                unsigned rt = ins & 31;
                unsigned rn = (ins >> 5) & 31;
                if ((int)rt != i || (int)rn == i)
                  continue;
                uint64_t base = rn == 31 ? uc->uc_mcontext->__ss.__sp
                                : rn == 30 ? uc->uc_mcontext->__ss.__lr
                                : rn == 29 ? uc->uc_mcontext->__ss.__fp
                                           : regs[rn];
                uint64_t delta = (uint64_t)((ins >> 10) & 0xFFF) * 8;
                if (base > UINT64_MAX - delta)
                  continue;
                uint64_t slot = base + delta;
                uint64_t cur = 0;
                /* validate slot is writable-mapped before touching it */
                mach_vm_address_t ra = slot & ~0xfffULL;
                mach_vm_size_t rsz = 0;
                vm_region_basic_info_data_64_t ri;
                mach_port_t robj = MACH_PORT_NULL;
                mach_msg_type_number_t ric = VM_REGION_BASIC_INFO_COUNT_64;
                if (mach_vm_region(mach_task_self(), &ra, &rsz,
                                   VM_REGION_BASIC_INFO_64, (vm_region_info_t)&ri, &ric,
                                   &robj) != KERN_SUCCESS)
                  continue;
                mach_port_deallocate(mach_task_self(), robj);
                if (!(ri.protection & VM_PROT_WRITE) || slot < ra ||
                    rsz < sizeof(cur) || slot - ra > rsz - sizeof(cur) ||
                    !crash_read(slot, &cur, sizeof(cur)))
                  continue;
                if (cur != old)
                  continue;
                memcpy((void *)(uintptr_t)slot, &biased, sizeof(biased));
                sticky = 1;
                if (g_crash_cfg.debug)
                  eom_crash_write(
                          "[RECOVER-STICKY] slot=%#llx %#llx->%#llx\n",
                          (unsigned long long)slot,
                          (unsigned long long)old,
                          (unsigned long long)biased);
              }
              if (sticky) {
                regs[i] = biased;
                recoveries++;
                arch_restore_x18_on_resume(uc);
                if (g_crash_cfg.debug)
                  eom_crash_write( "[RECOVER] far=%#llx x%d %#llx->%#llx\n",
                          (unsigned long long)far, i,
                          (unsigned long long)old,
                          (unsigned long long)regs[i]);
                return;
              }
              if (fallback_reg < 0) {
                fallback_reg = i;
                fallback_old = old;
                fallback_new = biased;
              }
            }
          }
          if (fallback_reg >= 0) {
            regs[fallback_reg] = fallback_new;
            recoveries++;
            arch_restore_x18_on_resume(uc);
            if (g_crash_cfg.debug)
              eom_crash_write( "[RECOVER] far=%#llx x%d %#llx->%#llx\n",
                      (unsigned long long)far, fallback_reg,
                      (unsigned long long)fallback_old,
                      (unsigned long long)fallback_new);
            return;
          }
        }
      }
    }
    uintptr_t cur_tp = 0, cur_tpro = 0;
    EOM_READ_TP(cur_tp);
    EOM_READ_TPRO(cur_tpro);
    eom_crash_write(
            "[CRASH] tp=0x%llx tpro=0x%llx good=0x%llx host=0x%llx pid=%d\n",
            (unsigned long long)cur_tp, (unsigned long long)cur_tpro,
            (unsigned long long)g_guest_tp_good,
            (unsigned long long)g_host_tp, getpid());
    {
      uintptr_t site = 0, off = 0;
      int wp = eom_jit_protect_state(&site);
      const char *mod = site ? eom_module_name(site, &off) : NULL;
      eom_crash_write( "[CRASH] jit_wp=%d last_enable=%#llx %s+%#llx\n", wp,
              (unsigned long long)site, mod ? mod : "?", (unsigned long long)off);
      uintptr_t hist[4];
      int hn = eom_jit_protect_history(hist, 4);
      for (int hi = 0; hi < hn; hi++)
        eom_crash_write( "[CRASH] jit_wp_event[%d]=%s %#llx\n", hi,
                (hist[hi] & 1) ? "enable" : "disable",
                (unsigned long long)(hist[hi] & ~(uintptr_t)1));
    }
    uintptr_t htp = g_host_tp;
    if (htp)
      EOM_WRITE_TP(htp);
    {
      /* regiao de memoria do endereco que falhou (via mach) */
      uint64_t probes[] = {far, sp, pc,
                           (uint64_t)uc->uc_mcontext->__ss.__x[10],
                           (uint64_t)uc->uc_mcontext->__ss.__x[21],
                           (uint64_t)uc->uc_mcontext->__ss.__x[2]};
      const char *labels[] = {"far", "sp", "pc", "x10", "x21", "x2"};
      for (int pi = 0; pi < 6; pi++) {
        if (pi && probes[pi] == probes[0])
          continue;
        mach_vm_address_t ra = probes[pi] & ~0xfffULL;
        mach_vm_size_t rsz = 0;
        vm_region_basic_info_data_64_t ri;
        mach_port_t robj = MACH_PORT_NULL;
        mach_msg_type_number_t ric = VM_REGION_BASIC_INFO_COUNT_64;
        if (!probes[pi])
          continue;
        if (mach_vm_region(mach_task_self(), &ra, &rsz,
                           VM_REGION_BASIC_INFO_64, (vm_region_info_t)&ri,
                           &ric, &robj) == KERN_SUCCESS) {
          char rpath[PROC_PIDPATHINFO_MAXSIZE] = "";
          if (g_crash_cfg.debug)
            proc_regionfilename(getpid(), (uint64_t)probes[pi], rpath,
                                sizeof(rpath));
          eom_crash_write(
                  "[CRASH] %s %#llx: regiao %#llx-%#llx prot=%d max=%d%s%s\n",
                  labels[pi], (unsigned long long)probes[pi],
                  (unsigned long long)ra, (unsigned long long)(ra + rsz),
                  ri.protection, ri.max_protection, rpath[0] ? " file=" : "",
                  rpath);
          {
            vm_region_extended_info_data_t xi;
            mach_msg_type_number_t xic = VM_REGION_EXTENDED_INFO_COUNT;
            mach_vm_address_t xa = ra;
            mach_vm_size_t xsz = 0;
            mach_port_t xobj = MACH_PORT_NULL;
            if (mach_vm_region(mach_task_self(), &xa, &xsz,
                               VM_REGION_EXTENDED_INFO,
                               (vm_region_info_t)&xi, &xic,
                               &xobj) == KERN_SUCCESS) {
              eom_crash_write(
                      "[CRASH]   tag=%d share=%d resident=%d dirty=%d\n",
                      xi.user_tag, xi.share_mode, xi.pages_resident,
                      xi.pages_dirtied);
              mach_port_deallocate(mach_task_self(), xobj);
            }
          }
          mach_port_deallocate(mach_task_self(), robj);
        } else {
          eom_crash_write( "[CRASH] %s %#llx: sem regiao\n", labels[pi],
                  (unsigned long long)probes[pi]);
        }
      }
      uintptr_t off = 0;
      const char *mn;
      mn = eom_module_name(pc, &off);
      if (mn) {
        eom_crash_write( "[CRASH] pc in %s+0x%llx\n", mn, (unsigned long long)off);
        pc_guest = off;
      }
      mn = eom_module_name(lr, &off);
      if (mn) {
        eom_crash_write( "[CRASH] lr in %s+0x%llx\n", mn, (unsigned long long)off);
        lr_guest = off;
      }
      mn = eom_module_name((uintptr_t)uc->uc_mcontext->__ss.__fp, &off);
      if (mn) eom_crash_write( "[CRASH] fp in %s+0x%llx\n", mn,
                      (unsigned long long)off);
      if (!mn && g_crash_cfg.debug)
        eom_crash_write( "[CRASH] %d modulos registados\\n", g_eom_nmodules);
    }
    eom_crash_write(
            "[CRASH] sig=%d addr=%p pc=0x%llx (guest=0x%llx) lr=0x%llx "
            "(guest=0x%llx) sp=0x%llx far=0x%llx\n",
            sig, si->si_addr, (unsigned long long)pc,
            (unsigned long long)pc_guest, (unsigned long long)lr,
            (unsigned long long)lr_guest, (unsigned long long)sp,
            (unsigned long long)far);
    eom_crash_write(
            "[CRASH] x0=0x%llx x1=0x%llx x2=0x%llx x3=0x%llx "
            "x8=0x%llx x9=0x%llx x10=0x%llx x11=0x%llx x12=0x%llx x13=0x%llx "
            "x16=0x%llx x17=0x%llx tp_slots=0x%llx\n",
            (unsigned long long)uc->uc_mcontext->__ss.__x[0],
            (unsigned long long)uc->uc_mcontext->__ss.__x[1],
            (unsigned long long)uc->uc_mcontext->__ss.__x[2],
            (unsigned long long)uc->uc_mcontext->__ss.__x[3],
            (unsigned long long)uc->uc_mcontext->__ss.__x[8],
            (unsigned long long)uc->uc_mcontext->__ss.__x[9],
            (unsigned long long)uc->uc_mcontext->__ss.__x[10],
            (unsigned long long)uc->uc_mcontext->__ss.__x[11],
            (unsigned long long)uc->uc_mcontext->__ss.__x[12],
            (unsigned long long)uc->uc_mcontext->__ss.__x[13],
            (unsigned long long)uc->uc_mcontext->__ss.__x[16],
            (unsigned long long)uc->uc_mcontext->__ss.__x[17],
            (unsigned long long)eom_tp_slots_base());
    if (g_crash_cfg.debug)
      eom_tp_slots_dump();
    eom_crash_write(
            "[CRASH] x19=0x%llx x20=0x%llx x21=0x%llx x29=0x%llx x30=0x%llx\n",
            (unsigned long long)uc->uc_mcontext->__ss.__x[19],
            (unsigned long long)uc->uc_mcontext->__ss.__x[20],
            (unsigned long long)uc->uc_mcontext->__ss.__x[21],
            (unsigned long long)uc->uc_mcontext->__ss.__fp,
            (unsigned long long)uc->uc_mcontext->__ss.__lr);
    if (g_crash_cfg.debug && pc < 0x10000) {
      uint64_t table = uc->uc_mcontext->__ss.__x[19];
      eom_crash_write(
              "[CRASH] low pc=%#llx x7=%#llx x18=%#llx x19=%#llx\n",
              (unsigned long long)pc,
              (unsigned long long)uc->uc_mcontext->__ss.__x[7],
              (unsigned long long)uc->uc_mcontext->__ss.__x[18],
              (unsigned long long)table);
      for (int i = 0; i < 16; i++) {
        uint64_t v = 0;
        if (!crash_read(table + (uint64_t)i * 8, &v, sizeof(v)))
          break;
        eom_crash_write( "[CRASH]   [x19+%#x]=%#llx\n", i * 8,
                (unsigned long long)v);
      }
    }
    if (g_crash_cfg.debug) {
      void *jt = eom_jit_stack_top();
      void *cf = eom_cur_frame();
      eom_crash_write( "[CRASH] jit top=%p cur=%p used=%#llx clamp=%s\n", jt,
              cf, (unsigned long long)((uintptr_t)jt - (uintptr_t)cf),
              cf == (void *)((uintptr_t)jt - 0xF0000) ? "SIM" : "nao");
      eom_crash_write(
              "[CRASH] x4=0x%llx x5=0x%llx x6=0x%llx x7=0x%llx "
              "x14=0x%llx x15=0x%llx x18=0x%llx\n",
              (unsigned long long)uc->uc_mcontext->__ss.__x[4],
              (unsigned long long)uc->uc_mcontext->__ss.__x[5],
              (unsigned long long)uc->uc_mcontext->__ss.__x[6],
              (unsigned long long)uc->uc_mcontext->__ss.__x[7],
              (unsigned long long)uc->uc_mcontext->__ss.__x[14],
              (unsigned long long)uc->uc_mcontext->__ss.__x[15],
              (unsigned long long)uc->uc_mcontext->__ss.__x[18]);
      eom_crash_write(
              "[CRASH] x22=0x%llx x23=0x%llx x24=0x%llx x25=0x%llx "
              "x26=0x%llx x27=0x%llx x28=0x%llx\n",
              (unsigned long long)uc->uc_mcontext->__ss.__x[22],
              (unsigned long long)uc->uc_mcontext->__ss.__x[23],
              (unsigned long long)uc->uc_mcontext->__ss.__x[24],
              (unsigned long long)uc->uc_mcontext->__ss.__x[25],
              (unsigned long long)uc->uc_mcontext->__ss.__x[26],
              (unsigned long long)uc->uc_mcontext->__ss.__x[27],
              (unsigned long long)uc->uc_mcontext->__ss.__x[28]);
      if (g_crash_cfg.dump) {
        uint64_t x10 = uc->uc_mcontext->__ss.__x[10];
        uint64_t x2 = uc->uc_mcontext->__ss.__x[2];
        uintptr_t off = 0;
        {
          extern void *guest_heap_base, *guest_mmap_arena;
          extern size_t guest_heap_size, guest_mmap_used;
          uintptr_t hb = (uintptr_t)guest_heap_base;
          eom_crash_write(
                  "[DUMP] heap=%#llx-%#llx arena=%#llx used=%#llx "
                  "x21_in_heap=%d x10_in_heap=%d\n",
                  (unsigned long long)hb,
                  (unsigned long long)(hb + guest_heap_size),
                  (unsigned long long)(uintptr_t)guest_mmap_arena,
                  (unsigned long long)guest_mmap_used,
                  x10 - 0x10 >= hb && x10 - 0x10 < hb + guest_heap_size,
                  x10 >= hb && x10 < hb + guest_heap_size);
        }
        uint64_t tbl_buckets = 0;
        if (crash_read(x10 - 0x10, &tbl_buckets, sizeof(tbl_buckets)))
          eom_crash_write( "[DUMP] [x21]=%#llx x10==x21+0x10: %s\n",
                  (unsigned long long)tbl_buckets,
                  tbl_buckets == x10 ? "sim" : "nao");
        eom_crash_write( "[DUMP] x10=%#llx mod=%s+%#llx x2=%#llx mod=%s+%#llx\n",
                (unsigned long long)x10,
                eom_module_name(x10, &off) ? eom_module_name(x10, &off) : "?",
                (unsigned long long)off, (unsigned long long)x2,
                eom_module_name(x2, &off) ? eom_module_name(x2, &off) : "?",
                (unsigned long long)off);
        {
          uint64_t old = 0;
          if (crash_read(x10 - 0x10, &old, sizeof(old)) && old) {
            eom_crash_write( "[DUMP] old_buckets=%#llx:", (unsigned long long)old);
            for (int i = 0; i < 16; i++) {
              uint64_t v = 0;
              if (!crash_read(old + (uint64_t)i * 8, &v, sizeof(v)))
                break;
              eom_crash_write( " %#llx", (unsigned long long)v);
            }
            eom_crash_write( "\n");
          }
        }
        for (int row = 0; row < 2; row++) {
          uint64_t base = row ? x2 : (x10 - 0x40);
          eom_crash_write( "[DUMP] %#llx:", (unsigned long long)base);
          for (int i = 0; i < 24; i++) {
            uint64_t v = 0;
            if (!crash_read(base + (uint64_t)i * 8, &v, sizeof(v))) {
              eom_crash_write( " ??");
              continue;
            }
            eom_crash_write( " %#llx", (unsigned long long)v);
          }
          eom_crash_write( "\n");
        }
      }
      uint64_t fp = (uint64_t)uc->uc_mcontext->__ss.__fp;
      for (int d = 0; d < 16 && fp > 0x10000; d++) {
        uint64_t nfp = 0, nlr = 0;
        if (!crash_read(fp, &nfp, sizeof(nfp)) ||
            !crash_read(fp + 8, &nlr, sizeof(nlr)))
          break;
        uintptr_t boff = 0;
        const char *bm = nlr ? eom_module_name(nlr - 4, &boff) : NULL;
        eom_crash_write( "[CRASH] bt%d fp=%#llx lr=%s+%#llx\n", d,
                (unsigned long long)fp, bm ? bm : "?",
                (unsigned long long)boff);
        if (nfp <= fp || nfp - fp > (1ULL << 20))
          break;
        fp = nfp;
      }
    }
    {
      extern __thread int g_hw_watch_on;
      extern __thread uintptr_t g_hw_watch_at;
      extern int g_hw_watch_global_on;
      extern uintptr_t g_hw_watch_global_at;
      static int ss_pending, hits;
      static uintptr_t last_pc;
      static int suppressed;
      uintptr_t hw_at = g_hw_watch_on ? g_hw_watch_at : g_hw_watch_global_at;
      if (sig == SIGTRAP && (g_hw_watch_on || g_hw_watch_global_on)) {
        if (ss_pending) {
          /* The watched store executed with the watchpoint disarmed:
           * re-arm it and drop single step. */
          ss_pending = 0;
          eom_hw_singlestep(0);
          eom_hw_watch(hw_at);
          return;
        }
#if defined(__aarch64__) || defined(__arm64__)
        uintptr_t wpc = (uintptr_t)uc->uc_mcontext->__ss.__pc;
#else
        uintptr_t wpc = (uintptr_t)uc->uc_mcontext->__ss.__rip;
#endif
        uintptr_t woff = 0;
        const char *wmod = eom_module_name(wpc, &woff);
        if (wpc == last_pc) {
          /* Same instruction again (TLS-init memset loop): let it run
           * unwatched and re-arm at the next signal. */
          if (!suppressed++)
            eom_crash_write( "[HW-WATCH] repeat at %s+%#llx, disarmed\n",
                    wmod ? wmod : "?", (unsigned long long)woff);
          eom_hw_watch_clear();
          g_hw_watch_on = 0;
          g_hw_watch_global_on = 0;
          return;
        }
        last_pc = wpc;
        suppressed = 0;
        {
          uintptr_t loff = 0;
          uintptr_t glr = (uintptr_t)uc->uc_mcontext->__ss.__lr;
          uintptr_t gsp = (uintptr_t)uc->uc_mcontext->__ss.__sp;
          const char *lmod = glr ? eom_module_name(glr, &loff) : NULL;
          eom_crash_write( "[HW-WATCH] %d pc=%#llx at=%s+%#llx val=%#llx lr=%s+%#llx sp=%#llx\n",
                  hits++, (unsigned long long)wpc, wmod ? wmod : "?",
                  (unsigned long long)woff,
                  (unsigned long long)*(volatile uint64_t *)hw_at, lmod ? lmod : "?",
                  (unsigned long long)loff, (unsigned long long)gsp);
          /* Guest stack of the writer: walk the frame chain (x29) when it is
           * valid, else fall back to scanning the stack. */
          if (gsp > 0x10000) {
            char line[1024];
            size_t used = 0;
            int shown = 0;
            uintptr_t fp = (uintptr_t)uc->uc_mcontext->__ss.__fp;
            uintptr_t last = gsp;
            int frames = 0;
            for (; frames < 24 && fp >= last && fp - last < (16ULL << 20) && !(fp & 7); frames++) {
              uintptr_t next = 0, lr = 0;
              memcpy(&next, (void *)fp, sizeof(next));
              memcpy(&lr, (void *)(fp + 8), sizeof(lr));
              uintptr_t moff = 0;
              const char *m = lr > 0x10000 ? eom_module_name(lr, &moff) : NULL;
              used += eom_crash_format(line + used, sizeof(line) - used, " %s+%#llx",
                               m ? m : "?", (unsigned long long)(m ? moff : lr));
              last = fp;
              fp = next;
            }
            if (frames < 2) {
              /* No frame pointers: scan for values that resolve. */
              used = 0;
              for (int k = 0; k < 256 && shown < 12; k++) {
                uintptr_t v = 0;
                memcpy(&v, (void *)(gsp + (uintptr_t)k * 8), sizeof(v));
                uintptr_t moff = 0;
                const char *m = v > 0x10000 ? eom_module_name(v, &moff) : NULL;
                if (m) {
                  used += eom_crash_format(line + used, sizeof(line) - used, " %s+%#llx",
                                   m, (unsigned long long)moff);
                  shown++;
                }
              }
            }
            eom_crash_write( "[HW-WATCH]   %sstack:%s\n", frames >= 2 ? "fp " : "", line);
          }
        }
        ss_pending = 1;
        eom_hw_watch_clear();   /* arm the single step without the watchpoint */
        eom_hw_singlestep(1);
        return;
      }
    }
  if (g_crash_cfg.full) {
      /* Full register file: needed to trace a corrupted base register back
       * to the guest pointer it used to hold. Crash path only, opt-in. */
      for (int ri = 0; ri < 31; ri++) {
        if (ri % 8 == 0)
          eom_crash_write( "[CRASH] ");
        eom_crash_write( "x%d=0x%llx%s", ri,
                (unsigned long long)uc->uc_mcontext->__ss.__x[ri],
                (ri % 8 == 7 || ri == 30) ? "\n" : " ");
      }
      eom_crash_write( "[CRASH] sp=0x%llx pc=0x%llx cpsr=0x%x\n",
              (unsigned long long)uc->uc_mcontext->__ss.__sp,
              (unsigned long long)uc->uc_mcontext->__ss.__pc,
              uc->uc_mcontext->__ss.__cpsr);
      if (g_crash_cfg.stack) {
        uint64_t s = (uint64_t)uc->uc_mcontext->__ss.__sp;
        for (int wi = 0; wi < 64; wi++) {
          uint64_t w = 0;
          uint64_t a = s + (uint64_t)wi * 8;
          if (crash_address_mapped(a))
            memcpy(&w, (const void *)(uintptr_t)a, sizeof(w));
          else
            break;
          eom_crash_write( "[CRASH-STACK] sp+%#x = %#llx\n", wi * 8,
                  (unsigned long long)w);
        }
      }
    }
    if (g_crash_cfg.full) {
      /* dladdr/backtrace take libc locks: opt-in only. */
      Dl_info di;
      if (dladdr((void *)(uintptr_t)pc, &di) && di.dli_sname)
        eom_crash_write( "[CRASH] pc in %s (+0x%llx)\n", di.dli_sname,
                (unsigned long long)(pc - (uint64_t)(uintptr_t)di.dli_saddr));
      if (dladdr((void *)(uintptr_t)lr, &di) && di.dli_sname)
        eom_crash_write( "[CRASH] lr in %s (+0x%llx)\n", di.dli_sname,
                (unsigned long long)(lr - (uint64_t)(uintptr_t)di.dli_saddr));
      uintptr_t guest_off = 0;
      if (!eom_module_name(pc, &guest_off)) {
        void *host_bt[24];
        int host_n = backtrace(host_bt, 24);
        eom_crash_write( "[CRASH] native host backtrace:\n");
        backtrace_symbols_fd(host_bt, host_n, STDERR_FILENO);
      }
    }
    /* dump completo de registos com modulo+offset */
    if (g_crash_cfg.debug) {
      for (int i = 0; i < 29; i++) {
        uintptr_t v = (uintptr_t)uc->uc_mcontext->__ss.__x[i];
        uintptr_t off = 0;
        const char *mn = eom_module_name(v, &off);
        if (mn)
          eom_crash_write( "[CRASH] x%d=0x%llx in %s+0x%llx\n", i,
                  (unsigned long long)v, mn, (unsigned long long)off);
        else
          eom_crash_write( "[CRASH] x%d=0x%llx\n", i,
                  (unsigned long long)v);
      }
      uintptr_t v = (uintptr_t)uc->uc_mcontext->__ss.__sp;
      uintptr_t off = 0;
      const char *mn = eom_module_name(v, &off);
      if (mn) eom_crash_write( "[CRASH] sp in %s+0x%llx\n", mn, (unsigned long long)off);
      Dl_info self;
      if (dladdr((void *)(uintptr_t)&crash_handler_body, &self) && self.dli_fbase) {
        uint64_t tb = (uint64_t)(uintptr_t)self.dli_fbase;
        for (int i = 0; i < 512; i++) {
          uint64_t cand = 0;
          if (!crash_read(v + (uint64_t)i * 8, &cand, sizeof(cand)))
            continue;
          if (cand >= tb + 0x1000 && cand < tb + 0x70000)
            eom_crash_write( "[CRASH] host-cand sp+%#x = +%#llx\n", i * 8,
                    (unsigned long long)(cand - tb));
        }
      }
    }
    /* Scan the guest stack for return addresses in any loaded guest module.
     * Large tools such as cc1 exceed the main image's first 2 MiB. */
    {
      uint64_t hit = 0;
      eom_crash_write( "[CRASH] guest stack return candidates:");
      for (int i = 0; i < 1024 && hit < 24; i++) {
        uint64_t v = 0;
        uint64_t off = (uint64_t)sp + (uint64_t)i * 8;
        if ((off & 7) || off < sp || !crash_read(off, &v, sizeof(v)))
          break;
        uintptr_t module_off = 0;
        const char *module = eom_module_name((uintptr_t)v, &module_off);
        if (module) {
          eom_crash_write( " %s+0x%llx", module,
                  (unsigned long long)module_off);
          hit++;
        }
      }
      if (!hit) eom_crash_write( " none");
      eom_crash_write( "\n");
    }
    /* Frame-pointer chain: unlike the linear scan, this follows the real
     * call chain (musl and most guest code keep x29). */
    {
      uint64_t fp = (uint64_t)uc->uc_mcontext->__ss.__fp;
      int shown = 0;
      eom_crash_write( "[CRASH] guest frame chain:");
      for (int depth = 0; depth < 16 && fp; depth++) {
        uint64_t next = 0, lr = 0;
        if (!crash_read(fp, &next, sizeof(next)) || !crash_read(fp + 8, &lr, sizeof(lr)))
          break;
        uintptr_t module_off = 0;
        const char *module =
            lr ? eom_module_name((uintptr_t)(lr - 4), &module_off) : NULL;
        if (module)
          eom_crash_write( " %s+0x%llx", module, (unsigned long long)module_off);
        else
          eom_crash_write( " ?");
        shown++;
        if (next <= fp)
          break;
        fp = next;
      }
      if (!shown) eom_crash_write( " none");
      eom_crash_write( "\n");
    }
    uint32_t ins[4], fault_ins = 0;
    if (pc >= sizeof(ins) && crash_read(pc - sizeof(ins), ins, sizeof(ins)))
      eom_crash_write( "[CRASH] ins: %08x %08x %08x %08x\n", ins[0], ins[1],
              ins[2], ins[3]);
    if (crash_read(pc, &fault_ins, sizeof(fault_ins)))
      eom_crash_write( "[CRASH] fault ins: %08x\n", fault_ins);
    /* EOM_CRASH_SCAN: identify who transferred control to the faulting PC.
     * Scans every registered module for a direct branch whose target is PC
     * and for an 8-byte pointer equal to PC (GOT/literal slots). */
    if (g_crash_cfg.scan) {
      static int scan_done;
      if (!__atomic_exchange_n(&scan_done, 1, __ATOMIC_RELAXED)) {
        eom_crash_write( "[SCAN] pc=%#llx words:", (unsigned long long)pc);
        for (int i = 0; i < 32; i++) {
          uint32_t w = 0;
          if (!crash_read(pc + (uint64_t)i * 4, &w, sizeof(w))) break;
          eom_crash_write( " %08x", w);
        }
        eom_crash_write( "\n");
        {
          extern void eom_jit_pool_dump(uintptr_t);
          eom_jit_pool_dump((uintptr_t)pc);
        }
        for (int mi = 0; mi < g_eom_nmodules; mi++)
          eom_crash_write( "[SCAN] mod[%d] %#lx-%#lx %s\n", mi,
                  (unsigned long)g_eom_modules[mi].base,
                  (unsigned long)(g_eom_modules[mi].base + g_eom_modules[mi].size),
                  g_eom_modules[mi].name);
        for (int mi = 0; mi < g_eom_nmodules; mi++) {
          uintptr_t mb = g_eom_modules[mi].base;
          size_t ms = g_eom_modules[mi].size;
          const char *nm = g_eom_modules[mi].name;
          for (size_t off = 0; off < ms; off += 0x1000) {
            uint8_t page[0x1000];
            size_t n = ms - off < sizeof(page) ? ms - off : sizeof(page);
            if (!crash_read(mb + off, page, n)) continue;
            for (size_t j = 0; j + 8 <= n; j += 8) {
              uint64_t v;
              memcpy(&v, page + j, 8);
              if (v == pc)
                eom_crash_write( "[SCAN] ptr->pc at %s+%#lx\n", nm,
                        (unsigned long)(off + j));
            }
            for (size_t j = 0; j + 4 <= n; j += 4) {
              uint32_t w;
              memcpy(&w, page + j, 4);
              if ((w & 0xfc000000u) != 0x14000000u) continue;
              int64_t imm = (int64_t)((w & 0x03ffffffu) << 2);
              if (w & 0x02000000u) imm -= 0x08000000;
              if ((uint64_t)(mb + off + j) + (uint64_t)imm == pc)
                eom_crash_write( "[SCAN] branch->pc at %s+%#lx\n", nm,
                        (unsigned long)(off + j));
            }
          }
        }
        eom_crash_write( "[SCAN] done\n");
      }
    }
    if (fault_ins == 0xf842054bu || fault_ins == 0xf844054bu ||
        fault_ins == 0xfd435977u) {
      uintptr_t slots = eom_tp_slots_base();
      int used = 0;
      for (int i = 0; i < 1025; i++) {
        uintptr_t id = 0;
        if (crash_read(slots + (uintptr_t)i * 64, &id, sizeof(id)) && id)
          used++;
      }
      eom_crash_write( "[CRASH] tp_slots=%#llx used=%d walker_x10=%#llx delta=%#llx\n",
              (unsigned long long)slots, used,
              (unsigned long long)uc->uc_mcontext->__ss.__x[10],
              (unsigned long long)(uc->uc_mcontext->__ss.__x[10] - slots));
      eom_crash_write( "[CRASH] tramp words:");
      for (int i = -4; i < 20; i++) {
        uint32_t w = 0;
        if (!crash_read(pc + (uintptr_t)i * 4, &w, sizeof(w)))
          break;
        eom_crash_write( " %08x", w);
      }
      eom_crash_write( "\n");
    }
  }
#else
  eom_crash_write( "[CRASH] sig=%d addr=%p\n", sig, si->si_addr);
#endif
  eom_tty_restore(); /* best effort; the only unsafe call left on exit */
  _exit(128 + sig);
}

void eom_install_crash_handler(void) {
  /* fopen/freopen and getenv are not safe in a signal handler. Open
   * the optional log in ordinary host context instead. */
  const char *log_path = getenv("EOM_CRASH_LOG");
  if (crash_log_fd >= 0 && crash_log_fd != STDERR_FILENO)
    close(crash_log_fd);
  crash_log_fd = -1;
  if (log_path && *log_path) {
    crash_log_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (crash_log_fd < 0)
      perror("EOM_CRASH_LOG");
  }
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = crash_handler;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  crash_config_load();
  /* Run the crash handler on a private per-thread host altstack. */
  eom_crash_altstack_install();
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS, &sa, NULL);
  sigaction(SIGILL, &sa, NULL);
  sigaction(SIGFPE, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
#if defined(__x86_64__)
  /* Preserve the x86-64 TLS breakpoint handler across in-process exec.
   * Syscalls use direct JIT jumps and do not reserve a signal. */
  {
    extern int eom_x86_tls_trap_handler_active(void);
    if (!eom_x86_tls_trap_handler_active())
      sigaction(SIGTRAP, &sa, NULL);
  }
#else
  sigaction(SIGTRAP, &sa, NULL);
#endif
#ifdef SIGSYS
  sigaction(SIGSYS, &sa, NULL);
#endif
}

