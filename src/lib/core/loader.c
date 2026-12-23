/*
 * ElfOnMac — carregador de ELF64 Linux sem recompilacao e sem VM.
 * A unica diferenca em relacao ao Linux e a camada JIT que reescreve
 * cada instrucao `syscall' e transporta o contexto para o macOS.
 */
#define _XOPEN_SOURCE 700
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include "elf.h"
#include "elfonmac.h"
#include "guest_exec.h"
#include "linuxfs.h"
#include "src/lib/core/elf/dynamic_loader.h"
#include "src/lib/bind/libc/libc_stub.h"
#include "nethelper.h"
#include "guest_paths.h"
#include "gpu_interop.h"
#include "guest_vm.h"
#include "guest_limits.h"
#include "guest_root_session.h"

static uint64_t elf_undyn(uint64_t v, uint64_t lo, int64_t bias) {
  return v >= lo + (uint64_t)bias ? v - (uint64_t)bias : v;
}
#include <ctype.h>
#include <execinfo.h>
#include <signal.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <mach/mach_vm.h>
#include <mach/mach_port.h>
#include <mach/mach_init.h>
#include <mach/thread_act.h>
#include <mach/thread_info.h>
#include <mach/task.h>
#include <libkern/OSCacheControl.h>
#include "mach_demand.h"
#include "x18_rewrite.h"
#include "x18_abi.h"
#include <mach-o/dyld.h>
#include <pthread.h>
#include <pwd.h>
#include <termios.h>
#include <ucontext.h>
#include <sys/stat.h>
#include <libproc.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/file.h>
#include <spawn.h>
#include <errno.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <OpenGL/OpenGL.h>
#include "x11_window.h"

/* Thread-pointer access: the guest TP shadow exists only on ARM64. On
 * x86-64 the pointer is the host pthread one, for diagnostics only. */
#if defined(__aarch64__) || defined(__arm64__)
#define EOM_READ_TP(dst) __asm__ volatile("mrs %0, tpidr_el0" : "=r"(dst))
#define EOM_READ_TPRO(dst) __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(dst))
#define EOM_WRITE_TP(val) __asm__ volatile("msr tpidr_el0, %0" ::"r"(val) : "memory")
#else
#define EOM_READ_TP(dst) ((dst) = (uintptr_t)pthread_self())
#define EOM_READ_TPRO(dst) ((dst) = (uintptr_t)pthread_self())
#define EOM_WRITE_TP(val) ((void)(val))
#endif

#ifndef MAP_ANON
#define MAP_ANON 0x1000
#endif

extern int eom_main(int, const char **);
extern uintptr_t g_host_tp;
extern uintptr_t eom_tp_slots_base(void);
extern void eom_tp_slots_dump(void);
extern int g_virtual_tp;
extern uintptr_t g_guest_tp_good;
extern __thread uintptr_t g_thread_guest_tp_good;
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

/* O convidado pode deixar o terminal em modo raw (apt, ncurses) e morrer
 * antes de restaurar; devolve o termios original na saida e no crash. */
static struct termios g_saved_tty;
static int g_have_tty;
void eom_tty_restore(void) {
  if (g_have_tty)
    tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_tty);
}
void eom_tty_save(void) {
  if (isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &g_saved_tty) == 0) {
    g_have_tty = 1;
    atexit(eom_tty_restore);
  }
}

/* Diagnostic recoveries can return normally. If diagnostics themselves
 * fault, never recurse through stdio, malloc or the VM registry again.
 * This guard reduces damage; the legacy recovery body is not fully
 * async-signal-safe and must still be audited. */
static __thread volatile sig_atomic_t crash_depth;
static int crash_log_fd = -1;
static void crash_scope_leave(volatile sig_atomic_t **depth) { **depth = 0; }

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
  eom_tty_restore();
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
      fprintf(stderr, "[HW-WATCH] hit pc=%#llx at=%#llx val=%#llx phase=%s sig=%d\n",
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
  if (getenv("ELFONMAC_DEBUG"))
    {
      uint32_t ci = 0;
      int cr = crash_read(uc->uc_mcontext->__ss.__pc, &ci, sizeof(ci));
      fprintf(stderr, "[CRASH-HANDLER] pid=%d sig=%d addr=%p pc=%#llx ins=%s%08x\n",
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
    const char *sg = getenv("EOM_STEP_GUARD");
    if (sg && (sig == SIGSEGV || sig == SIGBUS)) {
      size_t pg = (size_t)sysconf(_SC_PAGESIZE);
      uintptr_t ga = (uintptr_t)strtoull(sg, NULL, 0) & ~(uintptr_t)(pg - 1);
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
  fprintf(stderr, "[CRASH] sig=%d addr=%p rip=0x%llx rsp=0x%llx\n", sig,
          si->si_addr,
          (unsigned long long)uc->uc_mcontext->__ss.__rip,
          (unsigned long long)uc->uc_mcontext->__ss.__rsp);
  if (getenv("ELFONMAC_DEBUG")) {
    Dl_info hi;
    uintptr_t rip = (uintptr_t)uc->uc_mcontext->__ss.__rip;
    if (dladdr((void *)rip, &hi) && hi.dli_fname)
      fprintf(stderr, "[CRASH] rip host %s+%#llx sym=%s\n", hi.dli_fname,
              (unsigned long long)(rip - (uintptr_t)hi.dli_fbase),
              hi.dli_sname ? hi.dli_sname : "?");
  }
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr,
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
      fprintf(stderr, "[CRASH] rip in %s+%#llx\n", mn,
              (unsigned long long)moff);
    /* Resolve guest return addresses on the stack: identifies who called
     * the failing libc function (e.g. free with an invalid pointer). */
    if (getenv("ELFONMAC_DEBUG")) {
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
            fprintf(stderr, "[CRASH] stk[%d]=%s+%#llx\n", k, sm,
                    (unsigned long long)soff);
          else if (sw[k] > 0x100000000ULL) {
            Dl_info hi;
            if (dladdr((void *)(uintptr_t)sw[k], &hi) && hi.dli_fname)
              fprintf(stderr, "[CRASH] stk[%d]=host %s+%#llx sym=%s\n", k,
                      hi.dli_fname,
                      (unsigned long long)(sw[k] - (uintptr_t)hi.dli_fbase),
                      hi.dli_sname ? hi.dli_sname : "?");
          } else if (sw[k] > 0x1000) {
            fprintf(stderr, "[CRASH] stk[%d]=%#llx\n", k,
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
        fprintf(stderr, "[CRASH] freed=%#llx in %s+%#llx\n",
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
            fprintf(stderr, "[CRASH] mem%+#x=", row - 32);
            for (int c = 0; c < 16; c++)
              fprintf(stderr, " %02x", mb[row + c]);
            fprintf(stderr, "\n");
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
      fprintf(stderr,
              "[CRASH] code@rip-2=%02x %02x %02x %02x %02x %02x %02x %02x "
              "%02x %02x %02x %02x %02x %02x %02x %02x\n",
              cb[0], cb[1], cb[2], cb[3], cb[4], cb[5], cb[6], cb[7],
              cb[8], cb[9], cb[10], cb[11], cb[12], cb[13], cb[14], cb[15]);
    if (cb[0] == 0xE9) {
      int32_t rel;
      memcpy(&rel, cb + 1, sizeof(rel));
      fprintf(stderr, "[CRASH] e9 tramp=%#llx\n",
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
    if (getenv("EOM_CRASH_SCAN")) {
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
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[MRSDBG] sig=%d pc=%#llx ins=%#x readable=%d op=%#x\n",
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
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[RECOVER] mrs x%u (sysreg %#x) -> %#llx\n", rt, op,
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
        !deliberate_trap && !getenv("EOM_NO_TP_RECOVER")) {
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
            if (getenv("ELFONMAC_DEBUG"))
              fprintf(stderr,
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
      if (getenv("ELFONMAC_DEBUG")) {
        uint64_t *dr = uc->uc_mcontext->__ss.__x;
        fprintf(stderr,
                "[RECOVER-DBG] prefer=%d b=%#llx vlo=%#llx vhi=%#llx far=%#llx raw=%d biased_map=%d\n",
                g_prefer_low_mmap, (unsigned long long)b, (unsigned long long)vlo,
                (unsigned long long)vhi, (unsigned long long)far, raw_va,
                b ? crash_address_mapped(far + b) : 0);
        for (int i = 0; i < 29; i++)
          if (dr[i] >= far - 0x1000 && dr[i] <= far + 0x1000)
            fprintf(stderr, "[RECOVER-DBG]   x%d=%#llx\n", i,
                    (unsigned long long)dr[i]);
      }
      if ((getenv("EOM_PTR_RECOVER") || in_image) && b && vlo &&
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
                if (getenv("ELFONMAC_DEBUG"))
                  fprintf(stderr, "[RECOVER] br far=%#llx x%d -> %#llx\n",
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
                if (getenv("ELFONMAC_DEBUG"))
                  fprintf(stderr,
                          "[RECOVER-STICKY] slot=%#llx %#llx->%#llx\n",
                          (unsigned long long)slot,
                          (unsigned long long)old,
                          (unsigned long long)biased);
              }
              if (sticky) {
                regs[i] = biased;
                recoveries++;
                arch_restore_x18_on_resume(uc);
                if (getenv("ELFONMAC_DEBUG"))
                  fprintf(stderr, "[RECOVER] far=%#llx x%d %#llx->%#llx\n",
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
            if (getenv("ELFONMAC_DEBUG"))
              fprintf(stderr, "[RECOVER] far=%#llx x%d %#llx->%#llx\n",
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
    fprintf(stderr,
            "[CRASH] tp=0x%llx tpro=0x%llx good=0x%llx host=0x%llx pid=%d\n",
            (unsigned long long)cur_tp, (unsigned long long)cur_tpro,
            (unsigned long long)g_guest_tp_good,
            (unsigned long long)g_host_tp, getpid());
    {
      uintptr_t site = 0, off = 0;
      int wp = eom_jit_protect_state(&site);
      const char *mod = site ? eom_module_name(site, &off) : NULL;
      fprintf(stderr, "[CRASH] jit_wp=%d last_enable=%#llx %s+%#llx\n", wp,
              (unsigned long long)site, mod ? mod : "?", (unsigned long long)off);
      uintptr_t hist[4];
      int hn = eom_jit_protect_history(hist, 4);
      for (int hi = 0; hi < hn; hi++)
        fprintf(stderr, "[CRASH] jit_wp_event[%d]=%s %#llx\n", hi,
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
          proc_regionfilename(getpid(), (uint64_t)probes[pi], rpath,
                              sizeof(rpath));
          fprintf(stderr,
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
              fprintf(stderr,
                      "[CRASH]   tag=%d share=%d resident=%d dirty=%d\n",
                      xi.user_tag, xi.share_mode, xi.pages_resident,
                      xi.pages_dirtied);
              mach_port_deallocate(mach_task_self(), xobj);
            }
          }
          mach_port_deallocate(mach_task_self(), robj);
        } else {
          fprintf(stderr, "[CRASH] %s %#llx: sem regiao\n", labels[pi],
                  (unsigned long long)probes[pi]);
        }
      }
      uintptr_t off = 0;
      const char *mn;
      mn = eom_module_name(pc, &off);
      if (mn) {
        fprintf(stderr, "[CRASH] pc in %s+0x%llx\n", mn, (unsigned long long)off);
        pc_guest = off;
      }
      mn = eom_module_name(lr, &off);
      if (mn) {
        fprintf(stderr, "[CRASH] lr in %s+0x%llx\n", mn, (unsigned long long)off);
        lr_guest = off;
      }
      mn = eom_module_name((uintptr_t)uc->uc_mcontext->__ss.__fp, &off);
      if (mn) fprintf(stderr, "[CRASH] fp in %s+0x%llx\n", mn,
                      (unsigned long long)off);
      if (!mn && getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[CRASH] %d modulos registados\\n", g_eom_nmodules);
    }
    fprintf(stderr,
            "[CRASH] sig=%d addr=%p pc=0x%llx (guest=0x%llx) lr=0x%llx "
            "(guest=0x%llx) sp=0x%llx far=0x%llx\n",
            sig, si->si_addr, (unsigned long long)pc,
            (unsigned long long)pc_guest, (unsigned long long)lr,
            (unsigned long long)lr_guest, (unsigned long long)sp,
            (unsigned long long)far);
    fprintf(stderr,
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
    if (getenv("ELFONMAC_DEBUG"))
      eom_tp_slots_dump();
    fprintf(stderr,
            "[CRASH] x19=0x%llx x20=0x%llx x21=0x%llx x29=0x%llx x30=0x%llx\n",
            (unsigned long long)uc->uc_mcontext->__ss.__x[19],
            (unsigned long long)uc->uc_mcontext->__ss.__x[20],
            (unsigned long long)uc->uc_mcontext->__ss.__x[21],
            (unsigned long long)uc->uc_mcontext->__ss.__fp,
            (unsigned long long)uc->uc_mcontext->__ss.__lr);
    if (getenv("ELFONMAC_DEBUG") && pc < 0x10000) {
      uint64_t table = uc->uc_mcontext->__ss.__x[19];
      fprintf(stderr,
              "[CRASH] low pc=%#llx x7=%#llx x18=%#llx x19=%#llx\n",
              (unsigned long long)pc,
              (unsigned long long)uc->uc_mcontext->__ss.__x[7],
              (unsigned long long)uc->uc_mcontext->__ss.__x[18],
              (unsigned long long)table);
      for (int i = 0; i < 16; i++) {
        uint64_t v = 0;
        if (!crash_read(table + (uint64_t)i * 8, &v, sizeof(v)))
          break;
        fprintf(stderr, "[CRASH]   [x19+%#x]=%#llx\n", i * 8,
                (unsigned long long)v);
      }
    }
    if (getenv("ELFONMAC_DEBUG")) {
      void *jt = eom_jit_stack_top();
      void *cf = eom_cur_frame();
      fprintf(stderr, "[CRASH] jit top=%p cur=%p used=%#llx clamp=%s\n", jt,
              cf, (unsigned long long)((uintptr_t)jt - (uintptr_t)cf),
              cf == (void *)((uintptr_t)jt - 0xF0000) ? "SIM" : "nao");
      fprintf(stderr,
              "[CRASH] x4=0x%llx x5=0x%llx x6=0x%llx x7=0x%llx "
              "x14=0x%llx x15=0x%llx x18=0x%llx\n",
              (unsigned long long)uc->uc_mcontext->__ss.__x[4],
              (unsigned long long)uc->uc_mcontext->__ss.__x[5],
              (unsigned long long)uc->uc_mcontext->__ss.__x[6],
              (unsigned long long)uc->uc_mcontext->__ss.__x[7],
              (unsigned long long)uc->uc_mcontext->__ss.__x[14],
              (unsigned long long)uc->uc_mcontext->__ss.__x[15],
              (unsigned long long)uc->uc_mcontext->__ss.__x[18]);
      fprintf(stderr,
              "[CRASH] x22=0x%llx x23=0x%llx x24=0x%llx x25=0x%llx "
              "x26=0x%llx x27=0x%llx x28=0x%llx\n",
              (unsigned long long)uc->uc_mcontext->__ss.__x[22],
              (unsigned long long)uc->uc_mcontext->__ss.__x[23],
              (unsigned long long)uc->uc_mcontext->__ss.__x[24],
              (unsigned long long)uc->uc_mcontext->__ss.__x[25],
              (unsigned long long)uc->uc_mcontext->__ss.__x[26],
              (unsigned long long)uc->uc_mcontext->__ss.__x[27],
              (unsigned long long)uc->uc_mcontext->__ss.__x[28]);
      if (getenv("EOM_CRASH_DUMP")) {
        uint64_t x10 = uc->uc_mcontext->__ss.__x[10];
        uint64_t x2 = uc->uc_mcontext->__ss.__x[2];
        uintptr_t off = 0;
        {
          extern void *guest_heap_base, *guest_mmap_arena;
          extern size_t guest_heap_size, guest_mmap_used;
          uintptr_t hb = (uintptr_t)guest_heap_base;
          fprintf(stderr,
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
          fprintf(stderr, "[DUMP] [x21]=%#llx x10==x21+0x10: %s\n",
                  (unsigned long long)tbl_buckets,
                  tbl_buckets == x10 ? "sim" : "nao");
        fprintf(stderr, "[DUMP] x10=%#llx mod=%s+%#llx x2=%#llx mod=%s+%#llx\n",
                (unsigned long long)x10,
                eom_module_name(x10, &off) ? eom_module_name(x10, &off) : "?",
                (unsigned long long)off, (unsigned long long)x2,
                eom_module_name(x2, &off) ? eom_module_name(x2, &off) : "?",
                (unsigned long long)off);
        {
          uint64_t old = 0;
          if (crash_read(x10 - 0x10, &old, sizeof(old)) && old) {
            fprintf(stderr, "[DUMP] old_buckets=%#llx:", (unsigned long long)old);
            for (int i = 0; i < 16; i++) {
              uint64_t v = 0;
              if (!crash_read(old + (uint64_t)i * 8, &v, sizeof(v)))
                break;
              fprintf(stderr, " %#llx", (unsigned long long)v);
            }
            fprintf(stderr, "\n");
          }
        }
        for (int row = 0; row < 2; row++) {
          uint64_t base = row ? x2 : (x10 - 0x40);
          fprintf(stderr, "[DUMP] %#llx:", (unsigned long long)base);
          for (int i = 0; i < 24; i++) {
            uint64_t v = 0;
            if (!crash_read(base + (uint64_t)i * 8, &v, sizeof(v))) {
              fprintf(stderr, " ??");
              continue;
            }
            fprintf(stderr, " %#llx", (unsigned long long)v);
          }
          fprintf(stderr, "\n");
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
        fprintf(stderr, "[CRASH] bt%d fp=%#llx lr=%s+%#llx\n", d,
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
            fprintf(stderr, "[HW-WATCH] repeat at %s+%#llx, disarmed\n",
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
          fprintf(stderr, "[HW-WATCH] %d pc=%#llx at=%s+%#llx val=%#llx lr=%s+%#llx sp=%#llx\n",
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
              used += snprintf(line + used, sizeof(line) - used, " %s+%#llx",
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
                  used += snprintf(line + used, sizeof(line) - used, " %s+%#llx",
                                   m, (unsigned long long)moff);
                  shown++;
                }
              }
            }
            fprintf(stderr, "[HW-WATCH]   %sstack:%s\n", frames >= 2 ? "fp " : "", line);
          }
        }
        ss_pending = 1;
        eom_hw_watch_clear();   /* arm the single step without the watchpoint */
        eom_hw_singlestep(1);
        return;
      }
    }
  if (getenv("EOM_CRASH_FULL")) {
      /* Full register file: needed to trace a corrupted base register back
       * to the guest pointer it used to hold. Crash path only, opt-in. */
      for (int ri = 0; ri < 31; ri++) {
        if (ri % 8 == 0)
          fprintf(stderr, "[CRASH] ");
        fprintf(stderr, "x%d=0x%llx%s", ri,
                (unsigned long long)uc->uc_mcontext->__ss.__x[ri],
                (ri % 8 == 7 || ri == 30) ? "\n" : " ");
      }
      fprintf(stderr, "[CRASH] sp=0x%llx pc=0x%llx cpsr=0x%x\n",
              (unsigned long long)uc->uc_mcontext->__ss.__sp,
              (unsigned long long)uc->uc_mcontext->__ss.__pc,
              uc->uc_mcontext->__ss.__cpsr);
      if (getenv("EOM_CRASH_STACK")) {
        uint64_t s = (uint64_t)uc->uc_mcontext->__ss.__sp;
        for (int wi = 0; wi < 64; wi++) {
          uint64_t w = 0;
          uint64_t a = s + (uint64_t)wi * 8;
          if (crash_address_mapped(a))
            memcpy(&w, (const void *)(uintptr_t)a, sizeof(w));
          else
            break;
          fprintf(stderr, "[CRASH-STACK] sp+%#x = %#llx\n", wi * 8,
                  (unsigned long long)w);
        }
      }
    }
    {
      Dl_info di;
      if (dladdr((void *)(uintptr_t)pc, &di) && di.dli_sname)
        fprintf(stderr, "[CRASH] pc in %s (+0x%llx)\n", di.dli_sname,
                (unsigned long long)(pc - (uint64_t)(uintptr_t)di.dli_saddr));
      if (dladdr((void *)(uintptr_t)lr, &di) && di.dli_sname)
        fprintf(stderr, "[CRASH] lr in %s (+0x%llx)\n", di.dli_sname,
                (unsigned long long)(lr - (uint64_t)(uintptr_t)di.dli_saddr));
      uintptr_t guest_off = 0;
      if (!eom_module_name(pc, &guest_off)) {
        void *host_bt[24];
        int host_n = backtrace(host_bt, 24);
        fprintf(stderr, "[CRASH] native host backtrace:\n");
        backtrace_symbols_fd(host_bt, host_n, STDERR_FILENO);
      }
    }
    /* dump completo de registos com modulo+offset */
    if (getenv("ELFONMAC_DEBUG")) {
      for (int i = 0; i < 29; i++) {
        uintptr_t v = (uintptr_t)uc->uc_mcontext->__ss.__x[i];
        uintptr_t off = 0;
        const char *mn = eom_module_name(v, &off);
        if (mn)
          fprintf(stderr, "[CRASH] x%d=0x%llx in %s+0x%llx\n", i,
                  (unsigned long long)v, mn, (unsigned long long)off);
        else
          fprintf(stderr, "[CRASH] x%d=0x%llx\n", i,
                  (unsigned long long)v);
      }
      uintptr_t v = (uintptr_t)uc->uc_mcontext->__ss.__sp;
      uintptr_t off = 0;
      const char *mn = eom_module_name(v, &off);
      if (mn) fprintf(stderr, "[CRASH] sp in %s+0x%llx\n", mn, (unsigned long long)off);
      Dl_info self;
      if (dladdr((void *)(uintptr_t)&crash_handler, &self) && self.dli_fbase) {
        uint64_t tb = (uint64_t)(uintptr_t)self.dli_fbase;
        for (int i = 0; i < 512; i++) {
          uint64_t cand = 0;
          if (!crash_read(v + (uint64_t)i * 8, &cand, sizeof(cand)))
            continue;
          if (cand >= tb + 0x1000 && cand < tb + 0x70000)
            fprintf(stderr, "[CRASH] host-cand sp+%#x = +%#llx\n", i * 8,
                    (unsigned long long)(cand - tb));
        }
      }
    }
    /* Scan the guest stack for return addresses in any loaded guest module.
     * Large tools such as cc1 exceed the main image's first 2 MiB. */
    {
      uint64_t hit = 0;
      fprintf(stderr, "[CRASH] guest stack return candidates:");
      for (int i = 0; i < 1024 && hit < 24; i++) {
        uint64_t v = 0;
        uint64_t off = (uint64_t)sp + (uint64_t)i * 8;
        if ((off & 7) || off < sp || !crash_read(off, &v, sizeof(v)))
          break;
        uintptr_t module_off = 0;
        const char *module = eom_module_name((uintptr_t)v, &module_off);
        if (module) {
          fprintf(stderr, " %s+0x%llx", module,
                  (unsigned long long)module_off);
          hit++;
        }
      }
      if (!hit) fprintf(stderr, " none");
      fprintf(stderr, "\n");
    }
    /* Frame-pointer chain: unlike the linear scan, this follows the real
     * call chain (musl and most guest code keep x29). */
    {
      uint64_t fp = (uint64_t)uc->uc_mcontext->__ss.__fp;
      int shown = 0;
      fprintf(stderr, "[CRASH] guest frame chain:");
      for (int depth = 0; depth < 16 && fp; depth++) {
        uint64_t next = 0, lr = 0;
        if (!crash_read(fp, &next, sizeof(next)) || !crash_read(fp + 8, &lr, sizeof(lr)))
          break;
        uintptr_t module_off = 0;
        const char *module =
            lr ? eom_module_name((uintptr_t)(lr - 4), &module_off) : NULL;
        if (module)
          fprintf(stderr, " %s+0x%llx", module, (unsigned long long)module_off);
        else
          fprintf(stderr, " ?");
        shown++;
        if (next <= fp)
          break;
        fp = next;
      }
      if (!shown) fprintf(stderr, " none");
      fprintf(stderr, "\n");
    }
    uint32_t ins[4], fault_ins = 0;
    if (pc >= sizeof(ins) && crash_read(pc - sizeof(ins), ins, sizeof(ins)))
      fprintf(stderr, "[CRASH] ins: %08x %08x %08x %08x\n", ins[0], ins[1],
              ins[2], ins[3]);
    if (crash_read(pc, &fault_ins, sizeof(fault_ins)))
      fprintf(stderr, "[CRASH] fault ins: %08x\n", fault_ins);
    /* EOM_CRASH_SCAN: identify who transferred control to the faulting PC.
     * Scans every registered module for a direct branch whose target is PC
     * and for an 8-byte pointer equal to PC (GOT/literal slots). */
    if (getenv("EOM_CRASH_SCAN")) {
      static int scan_done;
      if (!__atomic_exchange_n(&scan_done, 1, __ATOMIC_RELAXED)) {
        fprintf(stderr, "[SCAN] pc=%#llx words:", (unsigned long long)pc);
        for (int i = 0; i < 32; i++) {
          uint32_t w = 0;
          if (!crash_read(pc + (uint64_t)i * 4, &w, sizeof(w))) break;
          fprintf(stderr, " %08x", w);
        }
        fprintf(stderr, "\n");
        {
          extern void eom_jit_pool_dump(uintptr_t);
          eom_jit_pool_dump((uintptr_t)pc);
        }
        for (int mi = 0; mi < g_eom_nmodules; mi++)
          fprintf(stderr, "[SCAN] mod[%d] %#lx-%#lx %s\n", mi,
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
                fprintf(stderr, "[SCAN] ptr->pc at %s+%#lx\n", nm,
                        (unsigned long)(off + j));
            }
            for (size_t j = 0; j + 4 <= n; j += 4) {
              uint32_t w;
              memcpy(&w, page + j, 4);
              if ((w & 0xfc000000u) != 0x14000000u) continue;
              int64_t imm = (int64_t)((w & 0x03ffffffu) << 2);
              if (w & 0x02000000u) imm -= 0x08000000;
              if ((uint64_t)(mb + off + j) + (uint64_t)imm == pc)
                fprintf(stderr, "[SCAN] branch->pc at %s+%#lx\n", nm,
                        (unsigned long)(off + j));
            }
          }
        }
        fprintf(stderr, "[SCAN] done\n");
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
      fprintf(stderr, "[CRASH] tp_slots=%#llx used=%d walker_x10=%#llx delta=%#llx\n",
              (unsigned long long)slots, used,
              (unsigned long long)uc->uc_mcontext->__ss.__x[10],
              (unsigned long long)(uc->uc_mcontext->__ss.__x[10] - slots));
      fprintf(stderr, "[CRASH] tramp words:");
      for (int i = -4; i < 20; i++) {
        uint32_t w = 0;
        if (!crash_read(pc + (uintptr_t)i * 4, &w, sizeof(w)))
          break;
        fprintf(stderr, " %08x", w);
      }
      fprintf(stderr, "\n");
    }
  }
#else
  fprintf(stderr, "[CRASH] sig=%d addr=%p\n", sig, si->si_addr);
#endif
  _exit(128 + sig);
}

static char eom_altstack_main[1 << 16];
static void install_crash_handler(void) {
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
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
  /* Run the crash handler on a dedicated host altstack: guest thread
   * stacks can be tiny (128 KiB), and a handler fault on an exhausted
   * stack dies silently with no diagnostics. */
  {
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = eom_altstack_main;
    ss.ss_size = sizeof(eom_altstack_main);
    sigaltstack(&ss, NULL);
  }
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

/* One disassembly pass for both x86-64 fixup lists. No shell interpolation
 * or shared /tmp cache: neither guest names nor other users can inject
 * patch addresses through those paths. */
static size_t objdump_scan(const char *path, uint64_t vmin, uint64_t vmax,
                          int collect_imm, int use_range) {
  struct timespec began;
  clock_gettime(CLOCK_MONOTONIC, &began);
  int fds[2];
  if (pipe(fds) != 0)
    return 0;
  /* Make descriptors distinct from the standard streams even if the caller
   * closed stdin/stdout/stderr. */
  for (int i = 0; i < 2; i++) {
    if (fds[i] <= STDERR_FILENO) {
      int fd = fcntl(fds[i], F_DUPFD, STDERR_FILENO + 1);
      if (fd < 0) {
        close(fds[0]);
        close(fds[1]);
        return 0;
      }
      close(fds[i]);
      fds[i] = fd;
    }
  }
  posix_spawn_file_actions_t actions;
  int err = posix_spawn_file_actions_init(&actions);
  if (err) {
    close(fds[0]);
    close(fds[1]);
    return 0;
  }
  err = posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
  if (!err) err = posix_spawn_file_actions_addclose(&actions, fds[0]);
  if (!err) err = posix_spawn_file_actions_addclose(&actions, fds[1]);
  if (!err)
    err = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO,
                                          "/dev/null", O_WRONLY, 0);
  pid_t pid = 0;
  /* Disassemble only the requested virtual range: the parser discards
   * everything outside it, and a whole-module pass over a large library is
   * orders of magnitude more work. */
  char start_opt[48], stop_opt[48];
  snprintf(start_opt, sizeof(start_opt), "--start-address=%#llx",
           (unsigned long long)vmin);
  snprintf(stop_opt, sizeof(stop_opt), "--stop-address=%#llx",
           (unsigned long long)vmax);
  /* Prefer the Linux binutils objdump; fall back to the LLVM one that
   * ships with the Xcode toolchain (same AT&T syntax the parser expects). */
  char *const r0[] = {"x86_64-linux-objdump", "-d", start_opt, stop_opt, "--",
                      (char *)path, NULL};
  char *const r1[] = {"llvm-objdump", "-d", start_opt, stop_opt, (char *)path, NULL};
  char *const r2[] = {"objdump", "-d", start_opt, stop_opt, (char *)path, NULL};
  char *const r3[] = {"xcrun", "llvm-objdump", "-d", start_opt, stop_opt, (char *)path,
                      NULL};
  char *const n0[] = {"x86_64-linux-objdump", "-d", "--", (char *)path, NULL};
  char *const n1[] = {"llvm-objdump", "-d", (char *)path, NULL};
  char *const n2[] = {"objdump", "-d", (char *)path, NULL};
  char *const n3[] = {"xcrun", "llvm-objdump", "-d", (char *)path, NULL};
  char *const *with_range[] = {r0, r1, r2, r3};
  char *const *without_range[] = {n0, n1, n2, n3};
  char *const *const *variants = use_range ? with_range : without_range;
  extern char **environ;
  for (size_t vi = 0; !err && vi < sizeof(variants) / sizeof(variants[0]); vi++) {
    int spawn_err = posix_spawnp(&pid, variants[vi][0], &actions, NULL,
                                 variants[vi], environ);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[OBJDUMP-SPAWN] %s err=%d pid=%d\n", variants[vi][0],
              spawn_err, (int)pid);
    if (spawn_err)
      pid = 0;
  }
  posix_spawn_file_actions_destroy(&actions);
  close(fds[1]);
  if (!pid) {
    close(fds[0]);
    return 0;
  }
  size_t lines = 0;
  FILE *f = fdopen(fds[0], "r");
  if (f) {
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
      char *p = line;
      while (*p == ' ' || *p == '\t') p++;
      if (!isxdigit((unsigned char)*p)) continue;
      char *end = NULL;
      uint64_t addr = strtoull(p, &end, 16);
      if (!end || *end != ':' || addr < vmin || addr >= vmax) continue;
      lines++;
      if (strstr(end, "%fs:"))
        arch_add_fs_addr(addr);
      if (strstr(end, "%gs:")) {
        arch_add_gs_addr(addr);
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[OBJDUMP-GS] %#llx %s", (unsigned long long)addr, end);
      }
      if (!collect_imm) continue;
      char *d = strchr(end, '$');
      if (!d || d[1] != '0' || (d[2] != 'x' && d[2] != 'X')) continue;
      char *vend = NULL;
      uint64_t v = strtoull(d + 3, &vend, 16);
      if (vend != d + 3 && *vend == ',' && v >= vmin && v < vmax)
        arch_add_imm_addr(addr);
    }
    fclose(f);
  } else {
    close(fds[0]);
  }
  while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
  if (getenv("ELFONMAC_DEBUG")) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long ms = (long)(now.tv_sec - began.tv_sec) * 1000 +
              (long)(now.tv_nsec - began.tv_nsec) / 1000000;
    fprintf(stderr, "[OBJDUMP] %s [%#llx,%#llx) range=%d lines=%zu %ld ms\n", path,
            (unsigned long long)vmin, (unsigned long long)vmax, use_range, lines, ms);
  }
  return lines;
}

void eom_auto_instruction_lists(const char *path, uint64_t vmin,
                                uint64_t vmax, int collect_imm) {
  /* Apple's objdump prints nothing when the requested range overlaps no
   * section of the file, which silently left the ISA address lists empty.
   * The parser filters by address anyway, so retry over the whole file. */
  if (objdump_scan(path, vmin, vmax, collect_imm, 1))
    return;
  (void)objdump_scan(path, vmin, vmax, collect_imm, 0);
}

/* Coloca o processo no grupo de primeiro plano do terminal: com isso o
 * ash do convidado mantem job control e nao reimprime a linha digitada. */
static void setup_tty(void) {
  if (!isatty(0))
    return;
  pid_t fg = tcgetpgrp(0);
  if (fg > 0 && fg != getpgrp())
    setpgid(0, fg);
}

static int wait_graphics_probe(pid_t pid) {
  /* A stalled display or audio server must not hang guest startup. */
  const struct timespec pause = {0, 20 * 1000 * 1000};
  for (unsigned i = 0; i < 150; i++) {
    int status;
    pid_t result = waitpid(pid, &status, WNOHANG);
    if (result == pid) {
      if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return 0;
      errno = ECONNREFUSED;
      return -1;
    }
    if (result < 0 && errno != EINTR)
      return -1;
    nanosleep(&pause, NULL);
  }
  kill(pid, SIGKILL);
  while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
  errno = ETIMEDOUT;
  return -1;
}

/* Forward a host file into the guest under a fixed guest path. Binding to
 * the host path itself is not enough: /tmp and /Users are rewritten inside
 * the guest namespace, so the guest would look for the file elsewhere. */
static int forward_config_file(const char *name, const char *path, int rooted,
                               const char *guest_target) {
  if (!path || !*path)
    return 0;
  char resolved[EOM_PATH_CAP];
  if (!realpath(path, resolved) || access(resolved, R_OK))
    return -1;
  if (rooted) {
    struct stat st;
    if (stat(resolved, &st))
      return -1;
    if (!S_ISREG(st.st_mode) || !guest_target) {
      errno = EINVAL;
      return -1;
    }
    char spec[2 * EOM_PATH_CAP + 2];
    if (snprintf(spec, sizeof(spec), "%s:%s", resolved, guest_target) >=
        (int)sizeof(spec)) {
      errno = ENAMETOOLONG;
      return -1;
    }
    if (eom_bind_add(spec) != 0)
      return -1;
    return setenv(name, guest_target, 1);
  }
  return setenv(name, resolved, 1);
}

/* ---- Embedded X server (eomxserver) ---------------------------------
 * The MacXServer-derived eomxserver is started on demand and shared: the
 * first ElfOnMac binds /tmp/.X11-unix/XN, later runs connect to it, and the
 * server exits by itself once no client has been connected for a while
 * (--idle-exit, default 20s). The display number defaults to 9 so it never
 * fights XQuartz's :0; EOM_XSERVER_DISPLAY overrides it. */

static int sibling_shim_dir(char *out, size_t capacity, const char *name);

static int xserver_socket_ready(const char *path) {
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0)
    return 0;
  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  addr.sun_len = (unsigned char)sizeof(addr);
  int ready = 0;
  if (strlen(path) < sizeof(addr.sun_path)) {
    strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
    ready = connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0;
  }
  close(fd);
  return ready;
}

static int find_eomxserver(char *out, size_t capacity) {
  const char *env = getenv("EOM_XSERVER");
  if (env && *env) {
    if (snprintf(out, capacity, "%s", env) < (int)capacity && access(out, X_OK) == 0)
      return 0;
  }
  static const char *const beside[] = {"eomxserver", "modules/eomxserver"};
  for (size_t i = 0; i < sizeof(beside) / sizeof(beside[0]); i++) {
    if (!sibling_shim_dir(out, capacity, beside[i]) && access(out, X_OK) == 0)
      return 0;
  }
  /* App bundle: Contents/MacOS/ElfOnMac -> Contents/Resources/eomxserver. */
  const char *exe = g_loader_abs;
  const char *slash = exe ? strrchr(exe, '/') : NULL;
  if (slash &&
      snprintf(out, capacity, "%.*s/../Resources/eomxserver", (int)(slash - exe), exe) <
          (int)capacity &&
      access(out, X_OK) == 0)
    return 0;
  const char *path = getenv("PATH");
  while (path && *path) {
    const char *end = strchr(path, ':');
    size_t len = end ? (size_t)(end - path) : strlen(path);
    if (len && snprintf(out, capacity, "%.*s/eomxserver", (int)len, path) < (int)capacity &&
        access(out, X_OK) == 0)
      return 0;
    if (!end)
      break;
    path = end + 1;
  }
  errno = ENOENT;
  return -1;
}

static int start_eomxserver(const char *exe, int display, const char *socket_path) {
  if (mkdir("/tmp/.X11-unix", 0777) && errno != EEXIST)
    return -1;
  const char *tmp = eom_tmp_root();
  char log_path[EOM_PATH_CAP];
  if (tmp && *tmp) {
    if (snprintf(log_path, sizeof(log_path), "%s/eomxserver.log", tmp) >=
        (int)sizeof(log_path)) {
      errno = ENAMETOOLONG;
      return -1;
    }
  } else if (snprintf(log_path, sizeof(log_path), "/tmp/eomxserver.log") >=
             (int)sizeof(log_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  char display_string[16], idle_string[16];
  const char *idle = getenv("EOM_XSERVER_IDLE_EXIT");
  snprintf(display_string, sizeof(display_string), "%d", display);
  snprintf(idle_string, sizeof(idle_string), "%s", idle && *idle ? idle : "20");

  pid_t pid = fork();
  if (pid < 0)
    return -1;
  if (pid == 0) {
    setsid();
    /* Double fork: the server is reparented to launchd, so it outlives this
     * ElfOnMac process and never becomes a zombie in our process table. */
    pid_t grandchild = fork();
    if (grandchild < 0)
      _exit(127);
    if (grandchild > 0)
      _exit(0);
    int devnull = open("/dev/null", O_RDONLY);
    int log = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (devnull >= 0) {
      dup2(devnull, 0);
      if (devnull > 2)
        close(devnull);
    }
    if (log >= 0) {
      dup2(log, 1);
      dup2(log, 2);
      if (log > 2)
        close(log);
    }
    execl(exe, "eomxserver", "--unix", socket_path, "--display", display_string,
          "--idle-exit", idle_string, "--accessory", (char *)NULL);
    _exit(127);
  }
  int status;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  const struct timespec pause = {0, 20 * 1000 * 1000};
  for (int i = 0; i < 250; i++) {
    if (xserver_socket_ready(socket_path))
      return 0;
    nanosleep(&pause, NULL);
  }
  errno = ETIMEDOUT;
  return -1;
}

static int ensure_eomxserver(void) {
  /* One per-user SysV shm namespace for X11: the guest creates segments here
   * and eomxserver (a separate process, possibly shared by several guests)
   * attaches them through MIT-SHM. Path depends only on uid, so every
   * session and the server agree on it. */
  char ipc_root[128];
  if (snprintf(ipc_root, sizeof(ipc_root), "/tmp/.eom-x11-ipc-%u",
               (unsigned)getuid()) >= (int)sizeof(ipc_root)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (mkdir(ipc_root, 0700) && errno != EEXIST)
    return -1;
  if (setenv("EOM_IPC_ROOT", ipc_root, 1))
    return -1;
  int display = 9;
  const char *env = getenv("EOM_XSERVER_DISPLAY");
  if (env && *env) {
    char *end = NULL;
    long value = strtol(env, &end, 10);
    if (end && end != env && !*end && value >= 0 && value < 1024)
      display = (int)value;
  }
  char socket_path[64];
  if (snprintf(socket_path, sizeof(socket_path), "/tmp/.X11-unix/X%d", display) >=
      (int)sizeof(socket_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (mkdir("/tmp/.X11-unix", 0777) && errno != EEXIST)
    return -1;
  /* Serialize launchers: the stale-socket probe/unlink/bind sequence in
   * eomxserver is not atomic between processes. One lock per display. */
  char lock_path[96];
  if (snprintf(lock_path, sizeof(lock_path), "/tmp/.X11-unix/.eom-xserver-%d.lock",
               display) >= (int)sizeof(lock_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  int lock_fd = open(lock_path, O_RDWR | O_CREAT, 0600);
  if (lock_fd < 0)
    return -1;
  while (flock(lock_fd, LOCK_EX) < 0) {
    if (errno != EINTR) {
      int saved = errno;
      close(lock_fd);
      errno = saved;
      return -1;
    }
  }
  int result = 0;
  if (!xserver_socket_ready(socket_path)) {
    char exe[EOM_PATH_CAP];
    if (find_eomxserver(exe, sizeof(exe)) || start_eomxserver(exe, display, socket_path))
      result = -1;
  }
  char display_string[32];
  if (!result &&
      snprintf(display_string, sizeof(display_string), ":%d", display) >=
          (int)sizeof(display_string)) {
    errno = ENAMETOOLONG;
    result = -1;
  }
  if (!result && setenv("DISPLAY", display_string, 1))
    result = -1;
  int saved = errno;
  flock(lock_fd, LOCK_UN);
  close(lock_fd);
  errno = saved;
  return result;
}

static int enable_guest_x11(int rooted, int embedded) {
  if (embedded && ensure_eomxserver())
    return -1;
  const char *display = getenv("DISPLAY");
  if (!display || !*display) {
    errno = ENOENT;
    return -1;
  }
  char local[64];
  const char *number = NULL;
  if (display[0] == '/' || display[0] == ':' || !strncmp(display, "unix:", 5))
    number = strrchr(display, ':');
  if (number && number[1]) {
    int n = snprintf(local, sizeof(local), "unix/%s", number);
    if (n < 0 || (size_t)n >= sizeof(local)) {
      errno = EINVAL;
      return -1;
    }
    display = local;
  }
  pid_t probe = fork();
  if (probe < 0)
    return -1;
  if (probe == 0) {
    Display *connection = XOpenDisplay(display);
    _exit(connection ? 0 : 1);
  }
  if (wait_graphics_probe(probe))
    return -1;
  /* Open the host connection now: once the guest VFS is active its path
   * translation would hide /tmp/.X11-unix from host Xlib. */
  Display *host_display = NULL;
  if (rooted) {
    XInitThreads();
    host_display = XOpenDisplay(display);
  }
  /* The bind uses the original display socket path; the rewritten
   * unix/:N form is only for the host Xlib below. */
  if ((rooted && eom_x11_enable()) || setenv("DISPLAY", display, 1))
    return -1;
  if (!embedded) {
    const char *authority = getenv("XAUTHORITY");
    char default_authority[EOM_PATH_CAP];
    const char *home = getenv("HOME");
    if ((!authority || !*authority) && home) {
      int n = snprintf(default_authority, sizeof(default_authority), "%s/.Xauthority", home);
      if (n > 0 && (size_t)n < sizeof(default_authority) && !access(default_authority, R_OK))
        authority = default_authority;
    }
    if (rooted) {
      if (authority && *authority) {
        if (eom_x11_authority(authority) || setenv("XAUTHORITY", "/dev/x11/Xauthority", 1))
          return -1;
      }
    } else if (forward_config_file("XAUTHORITY", authority, 0, NULL)) {
      return -1;
    }
  }
  if (host_display)
    eom_gl_set_host_display(host_display);
  /* --x11 forwards X11: keep SDL from probing (and half-initializing)
   * Wayland first, which leaves some apps unable to create a window. */
  setenv("SDL_VIDEODRIVER", "x11", 0);
  setenv("SDL_VIDEO_DRIVER", "x11", 0);
  return setenv("EOM_X11", "1", 1);
}

static int enable_guest_pulseaudio(int rooted) {
  /* The native socket is exposed at /dev/pulseaudio in the guest VFS:
   * no network interface (not even loopback) has to be opened. */
  if (eom_pulseaudio_enable())
    return -1;
  const char *host_server = eom_pulseaudio_host_socket();
  char probe_server[EOM_PATH_CAP + 8];
  if (snprintf(probe_server, sizeof(probe_server), "unix:%s", host_server) >=
      (int)sizeof(probe_server)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (setenv("PULSE_SERVER", probe_server, 1))
    return -1;
  const char *cookie = getenv("PULSE_COOKIE");
  char default_cookie[EOM_PATH_CAP];
  if (!cookie || !*cookie) {
    const char *config = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    int n = config && *config
                ? snprintf(default_cookie, sizeof(default_cookie), "%s/pulse/cookie", config)
                : home ? snprintf(default_cookie, sizeof(default_cookie),
                                  "%s/.config/pulse/cookie", home) : -1;
    if (n > 0 && (size_t)n < sizeof(default_cookie) && !access(default_cookie, R_OK))
      cookie = default_cookie;
  }
  char *args[] = {"pactl", "get-default-sink", NULL};
  posix_spawn_file_actions_t actions;
  int err = posix_spawn_file_actions_init(&actions);
  if (err) {
    errno = err;
    return -1;
  }
  err = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
  pid_t probe;
  extern char **environ;
  if (!err)
    err = posix_spawnp(&probe, args[0], &actions, NULL, args, environ);
  posix_spawn_file_actions_destroy(&actions);
  if (err) {
    errno = err;
    return -1;
  }
  if (wait_graphics_probe(probe))
    return -1;
  /* The probe uses the host paths; only now point the guest variables at
   * the masked copies under /dev/pulseaudio. Without --root the guest runs
   * in the host namespace and child execs do not carry --pulseaudio, so the
   * real host paths are used instead. */
  const char *clientconf = getenv("PULSE_CLIENTCONFIG");
  if (!rooted)
    return forward_config_file("PULSE_COOKIE", cookie, 0, NULL) ||
                   forward_config_file("PULSE_CLIENTCONFIG", clientconf, 0, NULL)
               ? -1
               : setenv("PULSE_SERVER", probe_server, 1);
  if (cookie && *cookie) {
    if (eom_pulseaudio_forward_file("cookie", cookie) ||
        setenv("PULSE_COOKIE", "/dev/pulseaudio/cookie", 1) ||
        setenv("EOM_PULSE_HOST_COOKIE", cookie, 1))
      return -1;
  }
  if (clientconf && *clientconf) {
    if (eom_pulseaudio_forward_file("client.conf", clientconf) ||
        setenv("PULSE_CLIENTCONFIG", "/dev/pulseaudio/client.conf", 1) ||
        setenv("EOM_PULSE_HOST_CLIENTCONF", clientconf, 1))
      return -1;
  }
  return setenv("PULSE_SERVER", eom_pulseaudio_socket(), 1);
}

static int enable_guest_wayland(void) {
  if (eom_wayland_enable())
    return -1;
  const char *guest = eom_wayland_socket();
  if (!guest || !*guest)
    return errno = ENOENT, -1;
  /* WAYLAND_DISPLAY is an absolute guest path, so libwayland connects
   * without touching XDG_RUNTIME_DIR. */
  if (setenv("WAYLAND_DISPLAY", guest, 1))
    return -1;
  /* SDL2 has a Wayland video driver; keep an explicit user choice. */
  setenv("SDL_VIDEODRIVER", "wayland", 0);
  setenv("SDL_VIDEO_DRIVER", "wayland", 0);
  return setenv("EOM_WAYLAND", "1", 1);
}

static int prepend_guest_shims(const char *path, const char *mount, int rooted) {
  const char *guest = path;
  if (rooted) {
    char spec[2 * EOM_PATH_CAP + 2];
    if (snprintf(spec, sizeof(spec), "%s:%s", path, mount) >= (int)sizeof(spec)) {
      errno = ENAMETOOLONG;
      return -1;
    }
    if (eom_bind_add(spec))
      return -1;
    guest = mount;
  }
  const char *old = getenv("LD_LIBRARY_PATH");
  char joined[2 * EOM_PATH_CAP];
  if (snprintf(joined, sizeof(joined), "%s%s%s", guest,
               old && *old ? ":" : "", old ? old : "") >= (int)sizeof(joined)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return setenv("LD_LIBRARY_PATH", joined, 1);
}

static int shim_present(const char *directory, const char *name) {
  char file[EOM_PATH_CAP];
  struct stat st;
  if (snprintf(file, sizeof(file), "%s/%s", directory, name) >= (int)sizeof(file)) {
    errno = ENAMETOOLONG;
    return 0;
  }
  if (stat(file, &st))
    return 0;
  if (!S_ISREG(st.st_mode)) {
    errno = EINVAL;
    return 0;
  }
  return 1;
}

static int sibling_shim_dir(char *out, size_t capacity, const char *name) {
  const char *exe = g_loader_abs;
  const char *last_slash = exe ? strrchr(exe, '/') : NULL;
  if (!last_slash) {
    errno = ENOENT;
    return -1;
  }
  if (snprintf(out, capacity, "%.*s/%s", (int)(last_slash - exe), exe, name) >= (int)capacity) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return 0;
}

/* Create CGL contexts lazily, after guest exec, because CGL is not fork-safe. */
/* Guest modules live beside the launcher. The universal app bundle keeps one
 * set per guest ISA (modules/<isa>/<kind>); single-architecture builds use the
 * flat CMake output (modules/<kind>). */
static const char *guest_isa_name(void) {
#if defined(__aarch64__) || defined(__arm64__)
  return "aarch64";
#else
  return "x86_64";
#endif
}

static int find_module_dir(char *out, size_t capacity, const char *kind, const char *file) {
  char name[64];
  if (snprintf(name, sizeof(name), "modules/%s/%s", guest_isa_name(), kind) <
          (int)sizeof(name) &&
      !sibling_shim_dir(out, capacity, name) && shim_present(out, file))
    return 0;
  if (snprintf(name, sizeof(name), "modules/%s", kind) < (int)sizeof(name) &&
      !sibling_shim_dir(out, capacity, name) && shim_present(out, file))
    return 0;
  /* App bundle: Contents/MacOS/ElfOnMac -> Contents/Resources/modules. */
  const char *exe = g_loader_abs;
  const char *slash = exe ? strrchr(exe, '/') : NULL;
  char candidate[EOM_PATH_CAP];
  if (slash &&
      snprintf(candidate, sizeof(candidate), "%.*s/../Resources/modules/%s/%s",
               (int)(slash - exe), exe, guest_isa_name(), kind) < (int)sizeof(candidate)) {
    char resolved[EOM_PATH_CAP];
    if (realpath(candidate, resolved) && shim_present(resolved, file) &&
        snprintf(out, capacity, "%s", resolved) < (int)capacity)
      return 0;
  }
  return -1;
}

static int enable_guest_gpu(int rooted) {
  char sibling[EOM_PATH_CAP];
  const char *shim = getenv("ELFONMAC_LIB_PATH");
  if (!shim || !*shim) {
    if (find_module_dir(sibling, sizeof(sibling), "gpu", "libGL.so.1"))
      return -1;
    shim = sibling;
  }
  if (!shim_present(shim, "libGL.so.1") || prepend_guest_shims(shim, "/run/eom/gl", rooted))
    return -1;
  const char *mvk = getenv("ELFONMAC_VULKAN_LIBRARY");
  const char *icd_choice = getenv("VK_ICD_FILENAMES");
  if (!icd_choice || !*icd_choice)
    icd_choice = getenv("VK_DRIVER_FILES");
  /* An explicit ICD manifest (MoltenVK or KosmicKrisp) wins over the
   * default MoltenVK library; the shim reads the same variables. */
  if ((!mvk || !*mvk) && (!icd_choice || !*icd_choice)) {
    char candidate[EOM_PATH_CAP];
    const char *found = NULL;
    /* The bundle's copy wins over whatever is installed on the host, so
     * the shipped MoltenVK is what actually runs. */
    if (!sibling_shim_dir(candidate, sizeof(candidate), "libMoltenVK.dylib") &&
        access(candidate, R_OK) == 0) {
      found = candidate;
    } else {
      /* App bundle: Contents/MacOS/ElfOnMac -> Contents/Frameworks. */
      const char *exe = g_loader_abs;
      const char *slash = exe ? strrchr(exe, '/') : NULL;
      if (slash &&
          snprintf(candidate, sizeof(candidate), "%.*s/../Frameworks/libMoltenVK.dylib",
                   (int)(slash - exe), exe) < (int)sizeof(candidate) &&
          access(candidate, R_OK) == 0)
        found = candidate;
    }
    if (!found) {
      static const char *const host_paths[] = {
          "/opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib",
          "/usr/local/opt/molten-vk/lib/libMoltenVK.dylib",
          "/opt/local/lib/libMoltenVK.dylib"};
      for (size_t i = 0; i < sizeof(host_paths) / sizeof(host_paths[0]); i++) {
        if (access(host_paths[i], R_OK) == 0) {
          found = host_paths[i];
          break;
        }
      }
    }
    if (found)
      setenv("ELFONMAC_VULKAN_LIBRARY", found, 1);
  }
  /* Force the host GPU path in the OpenGL module. Vulkan (MoltenVK) and
   * GLES shims in the same directory are exposed to the guest by the
   * LD_LIBRARY_PATH entry above. */
  if (setenv("EOM_GL_HARDWARE", "1", 1) || setenv("EOM_GL", "1", 1))
    return -1;
  /* SDL defaults to EGL; the shim provides GLX, so let SDL use it unless the
   * caller asked for EGL explicitly. */
  if (!getenv("SDL_VIDEO_FORCE_EGL"))
    setenv("SDL_VIDEO_FORCE_EGL", "0", 1);
  return 0;
}

static int enable_guest_vaapi(int rooted) {
  static const char mount[] = "/run/eom/vaapi";
  char sibling[EOM_PATH_CAP];
  const char *shim = getenv("ELFONMAC_VAAPI_LIB_PATH");
  if (!shim || !*shim) {
    if (find_module_dir(sibling, sizeof(sibling), "va", "elfonmac_drv_video.so"))
      return -1;
    shim = sibling;
  }
  char absolute[EOM_PATH_CAP];
  if (!realpath(shim, absolute) || !shim_present(absolute, "elfonmac_drv_video.so") ||
      !shim_present(absolute, "libva-drm.so.2") || prepend_guest_shims(absolute, mount, rooted))
    return -1;
  if (setenv("LIBVA_DRIVERS_PATH", rooted ? mount : absolute, 1) ||
      setenv("LIBVA_DRIVER_NAME", "elfonmac", 1) || setenv("EOM_VAAPI", "1", 1))
    return -1;
  return 0;
}

static void die(const char *msg) {
  perror(msg);
  exit(1);
}

int elfonmac_verbose;
static uint64_t page_size;
uint64_t g_guest_page_size = 4096;

/* usados pelo hook de execve: reexecuta o loader com outro applet */
const char *g_loader_path;
const char *g_guest_elf;

/* estado arm64 compartilhado com os hooks (linux_syscalls.c) */
uintptr_t g_host_tp;
/* TPIDR_EL0 always keeps the host TP; guest TP accesses are patched to a
 * per-thread shadow, so signal delivery and sigreturn always see a valid
 * Darwin TP. Set to 0 only to reproduce the legacy switching design. */
int g_virtual_tp = 1;
uintptr_t g_guest_tp;
uintptr_t g_guest_tp_good;
/* auxv inicial do convidado, copiado por _run_linux_entry (arm64) */
const uint64_t *g_guest_auxv;
/* PT_GNU_STACK / PT_GNU_RELRO of the current executable. */
static int g_gnu_stack_exec;
static uint64_t g_gnu_stack_size;
static uint64_t g_gnu_relro_lo, g_gnu_relro_hi;
int eom_guest_stack_exec(void) { return g_gnu_stack_exec; }
size_t eom_guest_stack_bytes(size_t fallback) {
  uint64_t want = g_gnu_stack_size;
  if (want <= fallback)
    return fallback;
  if (want > 64ULL * 1024 * 1024)
    want = 64ULL * 1024 * 1024;
  return (size_t)want;
}
/* Build storage; file scope so the stack reservation can be filled after
 * the guest stack is mapped. */
static uint64_t g_auxv[80];
static unsigned char g_aux_random[16];
const char **g_guest_envp;
int g_guest_envc;
/* Owned copy of the environment handed to the next guest image. environ can
 * be reallocated by setenv/unsetenv between image setup and arch_enter (apk
 * triggers do exactly that), so a borrowed pointer is not safe. */
static const char **env_snapshot(const char *const *src, int count) {
  static const char *snap[4096];
  static char *owned[4096];
  static int owned_n;
  for (int i = 0; i < owned_n; i++)
    free(owned[i]);
  owned_n = 0;
  if (count > 4095)
    count = 4095;
  for (int i = 0; i < count; i++) {
    char *copy = src && src[i] ? strdup(src[i]) : NULL;
    snap[i] = copy ? copy : "";
    if (copy)
      owned[owned_n++] = copy;
  }
  snap[count] = NULL;
  return snap;
}

/* No chroot o ambiente do macOS nao atravessa para o Linux: so variaveis
 * neutras sobrevivem, listas de caminhos sao filtradas pela visao do convidado
 * e identidade/navegacao sao reconstruidas. */
static int guest_env_keep(const char *name) {
  static const char *const keep[] = {
      "TERM", "COLORTERM", "LANG", "LANGUAGE", "TZ", "LESS", "PAGER",
      "EDITOR", "VISUAL", "LP_NUM_THREADS",
      "http_proxy", "https_proxy", "ftp_proxy", "no_proxy", "all_proxy",
      "HTTP_PROXY", "HTTPS_PROXY", "FTP_PROXY", "NO_PROXY", "ALL_PROXY",
      "LD_PRELOAD",
      NULL};
  for (int i = 0; keep[i]; i++)
    if (!strcmp(name, keep[i]))
      return 1;
  if (!strncmp(name, "LC_", 3))
    return 1;
  /* ElfOnMac service markers must survive exec. */
  if (!strncmp(name, "EOM_", 4))
    return 1;
  /* Graphics debugging knobs (Mesa/Zink/GLX) requested by the user. */
  if (!strncmp(name, "MESA_", 5) || !strncmp(name, "GALLIUM_", 8) ||
      !strncmp(name, "ZINK_", 5) || !strncmp(name, "LIBGL_", 6) ||
      !strncmp(name, "EGL_", 4) || !strncmp(name, "SDL_", 4))
    return 1;
  return 0;
}
static int guest_env_path_visible(const char *path, size_t len) {
  char p[EOM_PATH_CAP];
  if (!len || len >= sizeof(p))
    return 0;
  memcpy(p, path, len);
  p[len] = 0;
  if (p[0] != '/')
    return 0;
  for (size_t i = 0; i < eom_bind_count(); i++) {
    const char *t = eom_bind_target(i);
    size_t l = t ? strlen(t) : 0;
    if (l && !strncmp(p, t, l) && (p[l] == '/' || p[l] == 0))
      return 1;
  }
  char host[EOM_PATH_CAP];
  const char *m = map_guest_path(p, host, sizeof(host));
  struct stat st;
  return m && stat(m, &st) == 0;
}
static int guest_env_path_list(const char *value, char *out, size_t cap) {
  size_t k = 0;
  for (const char *p = value; p && *p;) {
    const char *end = strchr(p, ':');
    size_t l = end ? (size_t)(end - p) : strlen(p);
    if (guest_env_path_visible(p, l)) {
      if (k && k + 1 < cap)
        out[k++] = ':';
      size_t c = l < cap - k - 1 ? l : cap - k - 1;
      memcpy(out + k, p, c);
      k += c;
    }
    p = end ? end + 1 : NULL;
  }
  out[k] = 0;
  return (int)k;
}
static int guest_env_add(char **items, int *n, int max, const char *name,
                         const char *value) {
  if (!value || !*value || *n >= max)
    return 0;
  size_t l = strlen(name) + strlen(value) + 2;
  char *s = malloc(l);
  if (!s)
    return -1;
  snprintf(s, l, "%s=%s", name, value);
  items[(*n)++] = s;
  return 0;
}
static const char **chroot_env_snapshot(int *count, int x11, int pulse,
                                        int wayland, int vaapi, int gpu) {
  extern char **environ;
  enum { ENV_MAX = 4096 };
  static char *items[ENV_MAX];
  int n = 0;
  char path_list[EOM_PATH_CAP] = "", ld_list[EOM_PATH_CAP] = "";
  for (int i = 0; environ && environ[i] && n < ENV_MAX - 16; i++) {
    const char *e = environ[i];
    const char *eq = strchr(e, '=');
    if (!eq)
      continue;
    size_t nl = (size_t)(eq - e);
    char name[64];
    if (nl >= sizeof(name))
      continue;
    memcpy(name, e, nl);
    name[nl] = 0;
    if (!strcmp(name, "PATH"))
      guest_env_path_list(eq + 1, path_list, sizeof(path_list));
    else if (!strcmp(name, "LD_LIBRARY_PATH"))
      guest_env_path_list(eq + 1, ld_list, sizeof(ld_list));
    else if (guest_env_keep(name))
      items[n++] = strdup(e);
  }
  if (!path_list[0])
    snprintf(path_list, sizeof(path_list),
             "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin");
  guest_env_add(items, &n, ENV_MAX, "PATH", path_list);
  guest_env_add(items, &n, ENV_MAX, "LD_LIBRARY_PATH", ld_list);
  guest_env_add(items, &n, ENV_MAX, "TMPDIR", "/tmp");
  const char *home = getenv("HOME");
  if (eom_guest_uid() == 0) {
    guest_env_add(items, &n, ENV_MAX, "HOME", "/root");
  } else {
    char hv[EOM_PATH_CAP] = "";
    if (home && !strncmp(home, "/Users", 6) && (!home[6] || home[6] == '/'))
      snprintf(hv, sizeof(hv), "/home%s", home + 6);
    else if (home && !eom_path_guest_view(g_chroot_dir, home, hv, sizeof(hv)) &&
             strcmp(hv, "/dev/eom")) {
      /* ja e um caminho visivel do convidado */
    } else {
      struct passwd *pw = getpwuid((uid_t)eom_guest_uid());
      if (pw && pw->pw_name)
        snprintf(hv, sizeof(hv), "/home/%s", pw->pw_name);
      else
        snprintf(hv, sizeof(hv), "/");
    }
    guest_env_add(items, &n, ENV_MAX, "HOME", hv);
  }
  {
    char cwd[EOM_PATH_CAP], pwd[EOM_PATH_CAP];
    if (getcwd(cwd, sizeof(cwd)) &&
        !eom_path_reverse(g_chroot_dir, NULL, cwd, pwd, sizeof(pwd)))
      guest_env_add(items, &n, ENV_MAX, "PWD", pwd);
    else
      guest_env_add(items, &n, ENV_MAX, "PWD", "/");
  }
  {
    struct passwd *pw = getpwuid((uid_t)eom_guest_uid());
    const char *name = pw ? pw->pw_name : (eom_guest_uid() == 0 ? "root" : "user");
    guest_env_add(items, &n, ENV_MAX, "USER", name);
    guest_env_add(items, &n, ENV_MAX, "LOGNAME", name);
  }
  if (x11) {
    const char *d = eom_x11_display();
    if (!d || !*d)
      d = eom_x11_socket();
    /* TCP displays (e.g. MacXServer on 127.0.0.1:0) have no unix socket:
     * eom_x11_enable() forwards the host display string unchanged. */
    if (!d || !*d)
      d = getenv("DISPLAY");
    guest_env_add(items, &n, ENV_MAX, "DISPLAY", d);
    const char *auth = getenv("XAUTHORITY");
    if (auth && *auth) {
      char view[EOM_PATH_CAP];
      if (!eom_path_guest_view(g_chroot_dir, auth, view, sizeof(view)) &&
          strcmp(view, "/dev/eom"))
        guest_env_add(items, &n, ENV_MAX, "XAUTHORITY", view);
    }
  }
  if (pulse) {
    guest_env_add(items, &n, ENV_MAX, "PULSE_SERVER", getenv("PULSE_SERVER"));
    guest_env_add(items, &n, ENV_MAX, "PULSE_COOKIE", getenv("PULSE_COOKIE"));
    guest_env_add(items, &n, ENV_MAX, "PULSE_CLIENTCONFIG", getenv("PULSE_CLIENTCONFIG"));
  }
  if (wayland)
    guest_env_add(items, &n, ENV_MAX, "WAYLAND_DISPLAY", getenv("WAYLAND_DISPLAY"));
  if (vaapi) {
    guest_env_add(items, &n, ENV_MAX, "LIBVA_DRIVERS_PATH", getenv("LIBVA_DRIVERS_PATH"));
    guest_env_add(items, &n, ENV_MAX, "LIBVA_DRIVER_NAME", getenv("LIBVA_DRIVER_NAME"));
  }
  if (gpu) {
    guest_env_add(items, &n, ENV_MAX, "ELFONMAC_VULKAN_LIBRARY",
                  getenv("ELFONMAC_VULKAN_LIBRARY"));
    /* Explicit ICD choice (MoltenVK or KosmicKrisp manifests) reaches the
     * Vulkan shim inside the guest. */
    guest_env_add(items, &n, ENV_MAX, "VK_ICD_FILENAMES", getenv("VK_ICD_FILENAMES"));
    guest_env_add(items, &n, ENV_MAX, "VK_DRIVER_FILES", getenv("VK_DRIVER_FILES"));
    guest_env_add(items, &n, ENV_MAX, "SDL_VIDEO_FORCE_EGL", getenv("SDL_VIDEO_FORCE_EGL"));
    guest_env_add(items, &n, ENV_MAX, "SDL_VIDEO_DRIVER", getenv("SDL_VIDEO_DRIVER"));
    guest_env_add(items, &n, ENV_MAX, "SDL_VIDEODRIVER", getenv("SDL_VIDEODRIVER"));
  }
  const char **snap = env_snapshot((const char *const *)items, n);
  for (int i = 0; i < n; i++)
    free(items[i]);
  *count = n;
  return snap;
}

/* Reentrada de exec num chroot: environ ja e o ambiente do convidado (o
 * adaptador de exec acrescentou so os controles EOM_* internos). Preserva o
 * que o proprio convidado definiu, sem reintroduzir variaveis do macOS. */
static const char **guest_env_reentry(int *count) {
  extern char **environ;
  const char *keep[4096];
  int n = 0;
  for (int i = 0; environ && environ[i] && n < 4095; i++) {
    const char *e = environ[i];
    if (!strncmp(e, "EOM_", 4) || !strncmp(e, "ELFONMAC_", 9) ||
        !strncmp(e, "DYLD_", 5))
      continue;
    keep[n++] = e;
  }
  const char **snap = env_snapshot(keep, n);
  *count = n;
  return snap;
}
void **g_applet_main;
const char *g_applet_names;
const char *g_applet_names_end;
void *jit_stack_top;

#define GUEST_HEAP_SIZE (64ULL * 1024 * 1024)
#define GUEST_MMAP_ARENA_SIZE_LOCAL (512ULL * 1024 * 1024)
void *guest_heap_base;
size_t guest_heap_size;
void *guest_brk_cur;
void *guest_mmap_arena;
size_t guest_mmap_used;
void *jit_region_external;
size_t jit_region_external_size;
void *g_guest_stack_top;
int jit_region_external_plain;

static uint64_t align_down(uint64_t x) { return x & ~(page_size - 1); }
static uint64_t align_up(uint64_t x) { return (x + page_size - 1) & ~(page_size - 1); }

/* Reject malformed headers before mapping or reading guest-controlled ranges. */
static int elf_file_size(int fd, uint64_t *size) {
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 0 || !S_ISREG(st.st_mode))
    return -1;
  *size = (uint64_t)st.st_size;
  return 0;
}

static int elf_range_ok(uint64_t off, uint64_t len, uint64_t size) {
  return off <= size && len <= size - off;
}

static int elf_header_ok(const Elf64_Ehdr *eh, uint64_t size) {
  return memcmp(eh->e_ident, ELFMAG, SELFMAG) == 0 &&
         eh->e_ident[EI_CLASS] == ELFCLASS64 &&
         eh->e_ident[EI_DATA] == ELFDATA2LSB &&
         eh->e_ident[EI_VERSION] == EV_CURRENT && eh->e_version == EV_CURRENT &&
         eh->e_ehsize == sizeof(*eh) &&
         (eh->e_type == ET_EXEC || eh->e_type == ET_DYN) &&
         eh->e_phnum != 0 && eh->e_phnum != PN_XNUM &&
         eh->e_phentsize == sizeof(Elf64_Phdr) &&
         elf_range_ok(eh->e_phoff,
                      (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr), size) &&
         (!eh->e_shnum ||
          (eh->e_shentsize == sizeof(Elf64_Shdr) &&
           elf_range_ok(eh->e_shoff,
                        (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr), size)));
}

static int elf_load_segment_ok(const Elf64_Phdr *ph, uint64_t size) {
  /* The ELF spec requires p_vaddr == p_offset (mod p_align) for PT_LOAD.
   * A violating segment cannot be mapped at both its file and virtual
   * alignment, and the dynamic loader rejects it too. */
  if (ph->p_align > 1 && (ph->p_align & (ph->p_align - 1)) == 0 &&
      ((ph->p_vaddr - ph->p_offset) & (ph->p_align - 1)) != 0)
    return 0;
  return ph->p_filesz <= ph->p_memsz &&
         elf_range_ok(ph->p_offset, ph->p_filesz, size) &&
         ph->p_vaddr <= UINT64_MAX - (page_size - 1) &&
         ph->p_memsz <= UINT64_MAX - (page_size - 1) - ph->p_vaddr;
}

/* Bound metadata independently of image size. Reject out-of-image sections
 * before any heuristic scan can read or modify unrelated host mappings. */
#define EOM_METADATA_MAX (16ULL * 1024 * 1024)
static int elf_metadata_ok(int fd,const Elf64_Ehdr *eh,uint64_t size,
                           uint64_t lo,uint64_t hi) {
  if(hi<=lo)return 0;
  for(unsigned i=0;i<eh->e_phnum;i++){
    Elf64_Phdr p;
    if(pread(fd,&p,sizeof(p),eh->e_phoff+i*sizeof(p))!=sizeof(p))return 0;
    if(p.p_filesz&&!elf_range_ok(p.p_offset,p.p_filesz,size))return 0;
    if(p.p_type==PT_DYNAMIC){
      if(p.p_filesz>p.p_memsz||p.p_memsz>EOM_METADATA_MAX||
         p.p_memsz%sizeof(Elf64_Dyn)||p.p_vaddr<lo||
         !elf_range_ok(p.p_vaddr-lo,p.p_memsz,hi-lo))return 0;
      int terminated=0;
      for(uint64_t k=0;k<p.p_filesz/sizeof(Elf64_Dyn);k++){
        Elf64_Dyn d;
        if(pread(fd,&d,sizeof(d),p.p_offset+k*sizeof(d))!=sizeof(d))return 0;
        if(d.d_tag==DT_NULL){terminated=1;break;}
        /* Large PIEs such as Chrome carry over a million RELA entries. */
        if (d.d_tag == DT_RELASZ &&
            (d.d_un.d_val > 64ULL * 1024 * 1024 || d.d_un.d_val > size ||
             d.d_un.d_val % sizeof(Elf64_Rela)))
          return 0;
        if ((d.d_tag == DT_PLTRELSZ || d.d_tag == DT_STRSZ) && d.d_un.d_val > EOM_METADATA_MAX)
          return 0;
        if(d.d_tag==DT_RELAENT&&d.d_un.d_val!=sizeof(Elf64_Rela))return 0;
      }
      if(!terminated)return 0;
    }
  }
  for(unsigned i=0;i<eh->e_shnum;i++){
    Elf64_Shdr sh;
    if(pread(fd,&sh,sizeof(sh),eh->e_shoff+i*sizeof(sh))!=sizeof(sh))return 0;
    if(sh.sh_type!=SHT_NOBITS&&sh.sh_size&&
       !elf_range_ok(sh.sh_offset,sh.sh_size,size))return 0;
    /* TLS NOBITS (.tbss) is allocated per thread, not inside a PT_LOAD:
     * its address range may sit in a hole or past the last segment. */
    if((sh.sh_flags&SHF_ALLOC)&&!(sh.sh_flags&SHF_TLS)&&sh.sh_size&&
       (sh.sh_addr<lo||!elf_range_ok(sh.sh_addr-lo,sh.sh_size,hi-lo)))return 0;
    if(sh.sh_type==SHT_DYNSYM&&sh.sh_size>EOM_METADATA_MAX)return 0;
  }
  return 1;
}

/* Aplica relocações R_AARCH64_RELATIVE de binários static-PIE (ET_DYN). */
static void apply_relocations(int fd, const Elf64_Ehdr *eh, void *base,
                              Elf64_Addr min) {
  for (int i = 0; i < eh->e_phnum; i++) {
    Elf64_Phdr ph;
    lseek(fd, eh->e_phoff + i * sizeof(ph), SEEK_SET);
    if (read(fd, &ph, sizeof(ph)) < 0) return;
    if (ph.p_type != PT_DYNAMIC) continue;

    uint64_t rela = 0, relasz = 0, relaent = sizeof(Elf64_Rela);
    size_t dynsz = ph.p_filesz;
    Elf64_Dyn *dyn = malloc(dynsz);
    if (!dyn) return;
    lseek(fd, ph.p_offset, SEEK_SET);
    if (read(fd, dyn, dynsz) < 0) { free(dyn); return; }
    for (size_t k = 0; k < dynsz / sizeof(*dyn); k++) {
      if (dyn[k].d_tag == DT_NULL) break;
      if (dyn[k].d_tag == DT_RELA) rela = dyn[k].d_un.d_ptr;
      if (dyn[k].d_tag == DT_RELASZ) relasz = dyn[k].d_un.d_val;
      if (dyn[k].d_tag == DT_RELAENT) relaent = dyn[k].d_un.d_val;
    }
    free(dyn);
    if (!rela || !relasz) return;

    /* vaddr -> file offset através dos PT_LOAD */
    size_t fileoff = 0;
    for (int j = 0; j < eh->e_phnum; j++) {
      Elf64_Phdr lp;
      lseek(fd, eh->e_phoff + j * sizeof(lp), SEEK_SET);
      read(fd, &lp, sizeof(lp));
      if (lp.p_type == PT_LOAD && rela >= lp.p_vaddr &&
          rela < lp.p_vaddr + lp.p_filesz) {
        fileoff = lp.p_offset + (rela - lp.p_vaddr);
        break;
      }
    }
    Elf64_Rela *r = malloc(relasz);
    if (!r) return;
    lseek(fd, fileoff, SEEK_SET);
    if (read(fd, r, relasz) < 0) { free(r); return; }
    int n = 0;
    for (size_t off = 0; off + relaent <= relasz; off += relaent) {
      Elf64_Rela *rel = (Elf64_Rela *)((char *)r + off);
      uint64_t type = rel->r_info & 0xffffffff;
      if (type != 1027) continue; /* R_AARCH64_RELATIVE */
      uint64_t where = rel->r_offset;
      uint64_t value = (uint64_t)base + rel->r_addend;
      uint8_t *p = (uint8_t *)base + (where - min);
      memcpy(p, &value, sizeof(value));
      n++;
    }
    EOM_LOG("[+] RELATIVE relocations applied: %d\n", n);
    free(r);
  }
}

/* ET_EXEC binaries carry absolute (link-time) addresses in .got.
 * We load the image at an arbitrary address, so those pointers must be
 * rebased by (base - min_vaddr). */
static void relocate_got(int fd, const Elf64_Ehdr *eh, void *base,
                         Elf64_Addr min, Elf64_Addr max) {
  if (!eh->e_shoff || !eh->e_shnum)
    return;

  Elf64_Shdr *shdr = malloc((size_t)eh->e_shnum * sizeof(*shdr));
  if (!shdr)
    die("malloc shdr");
  lseek(fd, eh->e_shoff, SEEK_SET);
  if (read(fd, shdr, (size_t)eh->e_shnum * sizeof(*shdr)) < 0)
    die("read shdr");

  Elf64_Shdr *shstr = &shdr[eh->e_shstrndx];
  char *names = malloc(shstr->sh_size);
  if (!names)
    die("malloc shstr");
  lseek(fd, shstr->sh_offset, SEEK_SET);
  if (read(fd, names, shstr->sh_size) < 0)
    die("read shstr");

  uint64_t delta = (uint64_t)base - min;
  int relocated = 0;

  for (int i = 0; i < eh->e_shnum; i++) {
    Elf64_Shdr *s = &shdr[i];
    const char *name = names + s->sh_name;
    if (getenv("ELFONMAC_DEBUG"))
      printf("[DBG] sec '%s' addr=%#llx size=%#llx\n", name,
             (unsigned long long)s->sh_addr, (unsigned long long)s->sh_size);
    /* Qualquer secção gravável pode conter ponteiros absolutos (tabelas
     * internas do glibc como __libc_IO_vtables, __libc_atexit, etc.). */
    int writable = (s->sh_flags & 0x1) != 0;
    if (!writable || s->sh_addr < min ||
        s->sh_addr + s->sh_size > max)
      continue;

    uint8_t *dst = (uint8_t *)base + (s->sh_addr - min);
    for (size_t off = 0; off + 8 <= s->sh_size; off += 8) {
      uint64_t v;
      memcpy(&v, dst + off, sizeof(v));
      if (getenv("ELFONMAC_DEBUG") && off < 0x40)
        printf("[DBG] got[%#zx]=%#llx\n", off, (unsigned long long)v);
      if (v >= min && v < max) {
        v += delta;
        memcpy(dst + off, &v, sizeof(v));
        relocated++;
      }
    }
  }

  EOM_LOG("[+] GOT relocations applied: %d (delta=%#llx)\n", relocated,
         (unsigned long long)delta);
  free(names);
  free(shdr);
}

#if defined(__aarch64__) || defined(__arm64__)
static void eom_segv(int sig, siginfo_t *info, void *ctx) {
  ucontext_t *uc = (ucontext_t *)ctx;
  fprintf(stderr, "[SEGV] addr=%p pc=%llx lr=%llx far=%llx\n", info->si_addr,
          (unsigned long long)uc->uc_mcontext->__ss.__pc,
          (unsigned long long)uc->uc_mcontext->__ss.__lr,
          (unsigned long long)uc->uc_mcontext->__es.__far);
  void *bt[40];
  int n = backtrace(bt, 40);
  backtrace_symbols_fd(bt, n, 2);
  _exit(128 + sig);
}
#endif

static int eom_cmp_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

/* Tamanho aproximado de uma tabela de saltos lida por carga estreita
 * indexada: usa o limite do `cmp wIndex, #N` que precede o adrp.
 * Retorna 0 quando nao ha limite identificavel. */
static size_t eom_jump_table_span(const uint32_t *code, size_t adrp_k,
                                  uint32_t load_ins) {
  unsigned rm = (load_ins >> 16) & 31;
  unsigned size = (load_ins & 0xFFE00000u) == 0x78600000u   ? 2u  /* ldrh */
                  : (load_ins & 0xFFE00000u) == 0x78A00000u ? 2u  /* ldrsh */
                  : (load_ins & 0xFFE00000u) == 0xB8A00000u ? 4u  /* ldrsw */
                                                           : 1u; /* ldrb */
  unsigned shift = ((load_ins >> 12) & 1) ? (size == 4 ? 2u : size == 2 ? 1u : 0u)
                                          : 0u;
  size_t scale = (size_t)1 << shift;
  for (size_t z = adrp_k; z-- > 0 && adrp_k - z <= 12;) {
    uint32_t ins = code[z];
    if ((ins & 0xFFC00000u) == 0x71000000u /* subs imediato */ &&
        ((ins >> 5) & 31) == rm && (ins & 31) == 31 /* cmp */)
      return ((size_t)((ins >> 10) & 0xFFFu) + 1) * scale;
  }
  return 0;
}

/* Registra [start, start+span) como regiao lida por cargas estreitas
 * indexadas (tabela de saltos ou similar). */
static void eom_note_narrow(uint64_t **arr, size_t *n, size_t *cap,
                            uint64_t start, size_t span) {
  if (*n + 2 > *cap) {
    size_t next = *cap ? *cap * 2 : 256;
    uint64_t *grown = realloc(*arr, next * sizeof(uint64_t));
    if (!grown)
      return;
    *arr = grown;
    *cap = next;
  }
  (*arr)[(*n)++] = start;
  (*arr)[(*n)++] = start + span;
}

/* Wall-clock watchdog (EOM_WALLCLOCK_LIMIT=seconds): self-terminates
 * this loader process after N seconds. Guest subprocesses spawned via
 * execve (zig cc1 workers, gcc cc1) are separate loader processes that
 * survive a timeout kill of the parent and can spin forever saturating
 * every core (observed machine freezes with load >80). Each loader
 * process arms its own watchdog from the inherited environment. */
/* Amostra o PC das threads do proprio processo (sem attach externo). */
#if defined(__aarch64__) || defined(__arm64__)
static void eom_sample_threads(void) {
  thread_act_array_t threads = NULL;
  mach_msg_type_number_t n = 0;
  if (task_threads(mach_task_self(), &threads, &n) != KERN_SUCCESS)
    return;
  for (mach_msg_type_number_t i = 0; i < n; i++) {
    arm_thread_state64_t st;
    mach_msg_type_number_t c = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(threads[i], ARM_THREAD_STATE64,
                         (thread_state_t)&st, &c) == KERN_SUCCESS) {
      uint64_t pc = arm_thread_state64_get_pc(st);
      uint64_t lr = arm_thread_state64_get_lr(st);
      uintptr_t off = 0, loff = 0;
      const char *mn = eom_module_name((uintptr_t)pc, &off);
      const char *lm = eom_module_name((uintptr_t)lr, &loff);
      if (lm && !strcmp(lm, "cc1")) {
        uintptr_t cbase = (uintptr_t)lr - loff;
        uint64_t bias = (uint64_t)cbase - 0x400000;
        int raw = 0, fixed = 0;
        for (int ei = 0; ei < 32; ei++) {
          uint64_t tv = 0;
          memcpy(&tv, (void *)(cbase + 0x2022fd0 + (uintptr_t)ei * 8),
                 sizeof(tv));
          if (tv == 0x2103788) raw++;
          if (tv == 0x2103788 + bias) fixed++;
        }
        fprintf(stderr, "[SAMPLE-TBL] crus=%d reparados=%d\n", raw, fixed);
        mach_vm_address_t ra = 0x2103788;
        mach_vm_size_t rs = 0;
        vm_region_basic_info_data_64_t ri;
        mach_port_t ro = MACH_PORT_NULL;
        mach_msg_type_number_t ric = VM_REGION_BASIC_INFO_COUNT_64;
        kern_return_t rk = mach_vm_region(mach_task_self(), &ra, &rs,
                                         VM_REGION_BASIC_INFO_64,
                                         (vm_region_info_t)&ri, &ric, &ro);
        if (ro != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), ro);
        fprintf(stderr, "[SAMPLE-REG] 0x2103788 kr=%d reg=%#llx size=%#llx prot=%d\n",
                (int)rk, (unsigned long long)ra,
                (unsigned long long)rs, rk == KERN_SUCCESS ? (int)ri.protection : -1);
      }
      fprintf(stderr,
              "[SAMPLE] pc=%s+%#llx (%#llx) lr=%s+%#llx (%#llx) "
              "x1=%#llx x20=%#llx\n",
              mn ? mn : "?", (unsigned long long)off,
              (unsigned long long)pc, lm ? lm : "?",
              (unsigned long long)loff, (unsigned long long)lr,
              (unsigned long long)st.__x[1],
              (unsigned long long)st.__x[20]);
    }
    mach_port_deallocate(mach_task_self(), threads[i]);
  }
  mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)threads,
                     n * sizeof(thread_t));
}
#else
static void eom_sample_threads(void) {}
#endif

static void *eom_progress_thread(void *arg) {
  pthread_setname_np("eom-progress");
  long secs = (long)(intptr_t)arg;
  unsigned long last_sys = 0, last_ro = 0, last_slot = 0;
  for (;;) {
    sleep((unsigned)secs);
    fprintf(stderr, "[PROGRESS] syscalls=%lu ro=%lu slot=%lu\n",
            g_eom_syscalls, g_eom_ro_repairs, g_eom_slot_repairs);
    eom_fault_summary();
    if (g_eom_syscalls == last_sys && g_eom_ro_repairs == last_ro &&
        g_eom_slot_repairs == last_slot)
      eom_sample_threads();
    last_sys = g_eom_syscalls;
    last_ro = g_eom_ro_repairs;
    last_slot = g_eom_slot_repairs;
  }
  return NULL;
}

/* Diagnostic: after @arg seconds dump the registers of every host thread
 * (the guest runs natively, so its state is a normal thread state). Useful
 * for spinning guests where a debugger's batch commands cannot read regs. */
static void spin_region(const char *tag, uintptr_t addr) {
  mach_vm_address_t ra = addr;
  mach_vm_size_t rs = 0;
  vm_region_basic_info_data_64_t ri;
  mach_port_t ro = MACH_PORT_NULL;
  mach_msg_type_number_t ric = VM_REGION_BASIC_INFO_COUNT_64;
  kern_return_t rk = mach_vm_region(mach_task_self(), &ra, &rs,
                                   VM_REGION_BASIC_INFO_64,
                                   (vm_region_info_t)&ri, &ric, &ro);
  if (ro != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), ro);
  if (rk != KERN_SUCCESS) {
    fprintf(stderr, "[SPIN]   %s=%#llx region error=%d\n", tag,
            (unsigned long long)addr, (int)rk);
    return;
  }
  char path[PATH_MAX] = "";
  proc_regionfilename(getpid(), (uint64_t)addr, path, sizeof(path));
  struct proc_regioninfo pri;
  int have_pri = proc_pidinfo(getpid(), PROC_PIDREGIONINFO, addr, &pri,
                              sizeof(pri)) == sizeof(pri);
  fprintf(stderr, "[SPIN]   %s=%#llx region=%#llx+%#llx prot=%d path=%s", tag,
          (unsigned long long)addr, (unsigned long long)ra,
          (unsigned long long)rs, (int)ri.protection, path);
  if (have_pri)
    fprintf(stderr, " fileoff=%#llx pri_addr=%#llx pri_size=%#llx",
            (unsigned long long)pri.pri_offset,
            (unsigned long long)pri.pri_address,
            (unsigned long long)pri.pri_size);
  fprintf(stderr, "\n");
}

static void spin_scan_stack(uint64_t sp, uint64_t fp) {
  size_t len = 0x4000;
  if (fp > sp && fp - sp < 0x200000)
    len = (size_t)(fp - sp) + 0x2000;
  uint64_t *words = calloc(1, len);
  if (!words)
    return;
  mach_vm_size_t got = 0;
  if (mach_vm_read_overwrite(mach_task_self(), sp, len,
                             (mach_vm_address_t)(uintptr_t)words,
                             &got) != KERN_SUCCESS) {
    free(words);
    return;
  }
  for (size_t i = 0; i < got / sizeof(uint64_t); i++) {
    uintptr_t off = 0;
    const char *mn = eom_module_name((uintptr_t)words[i], &off);
    if (mn)
      fprintf(stderr, "[SPIN]   stack[%zu] %#llx %s+%#llx\n", i,
              (unsigned long long)words[i], mn, (unsigned long long)off);
  }
  free(words);
}

static void *eom_spin_dump_thread(void *arg) {
#if defined(__aarch64__) || defined(__arm64__)
  pthread_setname_np("eom-spin");
  long secs = (long)(intptr_t)arg;
  struct timespec remaining = {.tv_sec = secs, .tv_nsec = 0};
  while (nanosleep(&remaining, &remaining) < 0 && errno == EINTR) {}
  /* Three samples: unchanged pcs across them mean no progress. */
  static uint64_t prev_cpu[4096];
  for (int round = 0; round < 3; round++) {
    thread_act_array_t ths = NULL;
    mach_msg_type_number_t nth = 0;
    if (task_threads(mach_task_self(), &ths, &nth) != KERN_SUCCESS)
      return NULL;
    fprintf(stderr, "[SPIN] === sample %d: %u threads ===\n", round, nth);
    for (mach_msg_type_number_t i = 0; i < nth; i++) {
      arm_thread_state64_t st;
      mach_msg_type_number_t cnt = ARM_THREAD_STATE64_COUNT;
      kern_return_t kr =
          thread_get_state(ths[i], ARM_THREAD_STATE64, (thread_state_t)&st, &cnt);
      thread_basic_info_data_t bi;
      mach_msg_type_number_t bic = THREAD_BASIC_INFO_COUNT;
      uint64_t cpu = 0;
      if (thread_info(ths[i], THREAD_BASIC_INFO, (thread_info_t)&bi, &bic) ==
          KERN_SUCCESS)
        cpu = (uint64_t)bi.user_time.seconds * 1000000 +
              bi.user_time.microseconds +
              (uint64_t)bi.system_time.seconds * 1000000 +
              bi.system_time.microseconds;
      uint64_t dcpu = (round && i < 4096 && cpu >= prev_cpu[i])
                          ? cpu - prev_cpu[i]
                          : 0;
      if (i < 4096)
        prev_cpu[i] = cpu;
      if (kr != KERN_SUCCESS) {
        fprintf(stderr, "[SPIN] thread %u state error=%d cnt=%u\n", i, (int)kr,
                (unsigned)cnt);
      } else {
        uintptr_t off = 0;
        const char *mn = eom_module_name((uintptr_t)st.__pc, &off);
        fprintf(stderr,
                "[SPIN] thread %u cpu=%llu dcpu=%llu pc=%#llx %s+%#llx sp=%#llx x0=%#llx x1=%#llx "
                "x28=%#llx\n",
                i, (unsigned long long)cpu, (unsigned long long)dcpu,
                (unsigned long long)st.__pc, mn ? mn : "?",
                (unsigned long long)off, (unsigned long long)st.__sp,
                (unsigned long long)st.__x[0], (unsigned long long)st.__x[1],
                (unsigned long long)st.__x[28]);
        if (!mn)
          spin_region("pc", (uintptr_t)st.__pc);
        if (dcpu > 100000)
          spin_scan_stack(st.__sp, st.__fp);
        if (dcpu > 100000) {
          fprintf(stderr, "[SPIN]   regs");
          for (int r = 2; r < 28; r++)
            fprintf(stderr, " x%d=%#llx", r,
                    (unsigned long long)st.__x[r]);
          fprintf(stderr, " fp=%#llx\n", (unsigned long long)st.__fp);
        }
        off = 0;
        mn = eom_module_name((uintptr_t)st.__lr, &off);
        fprintf(stderr, "[SPIN]   lr=%#llx %s+%#llx\n",
                (unsigned long long)st.__lr, mn ? mn : "?",
                (unsigned long long)off);
        if (!mn)
          spin_region("lr", (uintptr_t)st.__lr);
        uint64_t fp = st.__fp;
        for (int depth = 0; depth < 10 && fp; depth++) {
          uint64_t pair[2] = {0, 0};
          if (!crash_read(fp, pair, sizeof(pair)))
            break;
          off = 0;
          mn = pair[1] ? eom_module_name((uintptr_t)(pair[1] - 4), &off) : NULL;
          fprintf(stderr, "[SPIN]   #%d ret=%#llx %s+%#llx\n", depth + 1,
                  (unsigned long long)pair[1], mn ? mn : "?",
                  (unsigned long long)off);
          if (pair[0] <= fp)
            break;
          fp = pair[0];
        }
      }
      mach_port_deallocate(mach_task_self(), ths[i]);
    }
    mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)ths,
                       (mach_vm_size_t)nth * sizeof(*ths));
    if (round < 2) {
      struct timespec gap = {.tv_sec = 2, .tv_nsec = 0};
      while (nanosleep(&gap, &gap) < 0 && errno == EINTR) {}
    }
  }
  return NULL;
#else
  (void)arg;
  return NULL;
#endif
}

static void *eom_watchdog_thread(void *arg) {
  pthread_setname_np("eom-watchdog");
  long secs = (long)(intptr_t)arg;
  struct timespec remaining={.tv_sec=secs,.tv_nsec=0};
  while(nanosleep(&remaining,&remaining)<0&&errno==EINTR){}
  _exit(124);
  return NULL;
}

/* The rewrite implementation is selected by the strategy (--x18=rewrite or
 * EOM_X18_MODE/EOM_X18_REWRITE); it never runs under a native macOS ABI. */
static int x18_rewrite_enabled(void) {
  return eom_x18_rewrite_active();
}

/* The kernel reports a process's command line from the original argument
 * strings on the stack. Keep heap copies for the loader and the guest, and
 * overwrite that stack area with the Linux executable's name so `ps` and
 * similar listings show the guest program instead of ElfOnMac. */
static char *g_title_span;
static size_t g_title_span_len;
static char g_launcher_path[EOM_PATH_CAP];
static void title_prepare(int argc, const char **argv) {
  if (argc <= 0 || !argv[0] || !argv[argc - 1]) return;
  char *start = (char *)argv[0];
  char *end = (char *)argv[argc - 1] + strlen(argv[argc - 1]) + 1;
  if (end <= start) return;
  for (int i = 0; i < argc; i++) {
    if (!argv[i] || (char *)argv[i] < start || (char *)argv[i] >= end) return;
  }
  g_title_span = start;
  g_title_span_len = (size_t)(end - start);
  for (int i = 0; i < argc; i++) {
    const char *copy = strdup(argv[i]);
    if (!copy) { g_title_span = NULL; return; }
    argv[i] = copy;
  }
}
static void title_apply(const char *title) {
  if (!g_title_span || !title || !*title) return;
  memset(g_title_span, 0, g_title_span_len);
  size_t n = strlen(title);
  if (n >= g_title_span_len) n = g_title_span_len - 1;
  memcpy(g_title_span, title, n);
  setprogname(title);
  pthread_setname_np(title);
}

void eom_set_process_title(int argc, const char **argv, const char *guest_path) {
  if (!guest_path || !*guest_path) return;
  title_prepare(argc, argv);
  const char *name = strrchr(guest_path, '/');
  title_apply(name ? name + 1 : guest_path);
}

/* O p_comm do macOS (ps -o ucomm, Activity Monitor) vem do nome do arquivo
 * executado e nao pode ser trocado em processo. Reexecuta o launcher por um
 * hardlink com o nome do convidado, no mesmo diretorio para preservar
 * @loader_path. Best-effort: qualquer falha mantem o comportamento atual. */
void eom_title_reexec(const char *guest_path, int argc, const char **argv) {
  if (!guest_path || !*guest_path || argc <= 0 || !argv) return;
  if (getenv("EOM_NO_TITLE_REEXEC")) return;
  const char *marker = getenv("EOM_TITLE_REEXEC");
  if (marker) {
    unlink(marker);
    unsetenv("EOM_TITLE_REEXEC");
    const char *original = getenv("EOM_LAUNCHER_PATH");
    if (original) {
      snprintf(g_launcher_path, sizeof(g_launcher_path), "%s", original);
      unsetenv("EOM_LAUNCHER_PATH");
    }
    return;
  }
  char exe[EOM_PATH_CAP], real[EOM_PATH_CAP];
  uint32_t size = sizeof(exe);
  if (_NSGetExecutablePath(exe, &size) || !realpath(exe, real)) return;
  const char *base = strrchr(guest_path, '/');
  base = base ? base + 1 : guest_path;
  if (!*base || !strcmp(base, ".") || !strcmp(base, "..") ||
      strchr(base, ':')) return;
  struct stat self;
  if (stat(real, &self)) return;
  char dir[EOM_PATH_CAP];
  if (snprintf(dir, sizeof(dir), "%s", real) >= (int)sizeof(dir)) return;
  char *slash = strrchr(dir, '/');
  if (!slash) return;
  *slash = 0;
  char linkpath[EOM_PATH_CAP];
  if (snprintf(linkpath, sizeof(linkpath), "%s/%s", dir, base) >=
      (int)sizeof(linkpath))
    return;
  if (!strcmp(linkpath, real)) return;
  struct stat existing;
  if (!lstat(linkpath, &existing)) {
    if (existing.st_dev != self.st_dev || existing.st_ino != self.st_ino) return;
  } else if (link(real, linkpath)) {
    return;
  }
  if (setenv("EOM_TITLE_REEXEC", linkpath, 1)) return;
  setenv("EOM_LAUNCHER_PATH", real, 1);
  execv(linkpath, (char *const *)argv);
  unsetenv("EOM_TITLE_REEXEC");
  unsetenv("EOM_LAUNCHER_PATH");
}

const char *eom_launcher_path(void) {
  if (g_launcher_path[0])
    return g_launcher_path;
  static char path[EOM_PATH_CAP], real[EOM_PATH_CAP];
  uint32_t size = sizeof(path);
  if (_NSGetExecutablePath(path, &size))
    return NULL;
  if (!realpath(path, real))
    return path;
  snprintf(path, sizeof(path), "%s", real);
  return path;
}

#ifndef EOM_VERSION
#define EOM_VERSION "0.0.0"
#endif
#if defined(__aarch64__) || defined(__arm64__)
#define EOM_ARCH "arm64/aarch64"
#elif defined(__x86_64__)
#define EOM_ARCH "x86_64"
#else
#define EOM_ARCH "unknown"
#endif

static void print_version(void) {
  printf("ElfOnMac %s (%s)\n", EOM_VERSION, EOM_ARCH);
}

static void print_help(const char *prog) {
  printf(
"ElfOnMac %s (%s) - run Linux ELF binaries natively on macOS\n"
"\n"
"Usage:\n"
"  %s [options] <linux.elf> [args...]\n"
"\n"
"Options:\n"
"  --root DIR, --chroot DIR   emulate a chroot: DIR becomes the guest /\n"
"  --no-root                  forward the invoking user's uid/gid to the guest\n"
"                             instead of faking root inside --root\n"
"  --kill                     SIGKILL every process of the --root session\n"
"                             (all root sessions of this user without --root)\n"
"  --bind HOST:GUEST          mount HOST at GUEST inside the root (repeatable)\n"
"  --x11[=MODE]               verify and forward X11 (MODE: xquartz, embedded,\n"
"                             auto; default auto). auto starts or reuses the\n"
"                             custom eomxserver when available, else the host\n"
"                             display in DISPLAY; embedded forces it; sockets under\n"
"                             /dev/x11. Graphical apps default to the host GPU\n"
"                             shims (Apple CGL OpenGL, Vulkan over\n"
"                             MoltenVK/KosmicKrisp); EOM_NO_GPU=1 keeps the\n"
"                             guest Mesa stack\n"
"  --pulseaudio               verify and forward PulseAudio\n"
"                             (socket, cookie under /dev/pulseaudio)\n"
"  --wayland                  forward the running Wayland compositor\n"
"                             (Cocoa-Way socket under /dev/wayland)\n"
 "  --gpu                      expose host OpenGL/OpenCL plus Vulkan/GLES/OpenAL shims\n"
"                             (implied by --x11 unless EOM_NO_GPU=1)\n"
 "                             (ELFONMAC_LIB_PATH overrides the directory)\n"
 "  --vaapi                    enable the VideoToolbox VA-API shim\n"
 "  --sensors                  expose host sensors in /sys (battery, SMC\n"
 "                             temperature and fans via hwmon)\n"
"  --backend native|hvf      select the execution engine (hvf: experimental\n"
"                            ARM64 Hypervisor.framework runner)\n"
"  --net IFACE[,IFACE...]     expose only these host interfaces to the guest\n"
"                            (all, none; default: none inside --root)\n"
"  --block DEV[,DEV...]      expose only these block devices in /dev\n"
"                            (all, none; default: none inside --root)\n"
"  --chroot-hard MODE        isolation mode: one-shot (no chroot),\n"
"                            userland (emulated chroot) or macos (native\n"
"                            macOS chroot(2), requires root)\n"
"  --tmp DIR, --tmp_path DIR  force DIR as the guest /tmp (created if needed)\n"
"  --x18=MODE                x18 compatibility: auto (custom, legacy, rewrite),\n"
"                            custom, legacy, rewrite or off\n"
"  --libc-stub                force the libc bridge\n"
"  --no-libc-stub             disable the libc bridge\n"
"  -h, --help                 show this help\n"
"  -V, --version              show the version\n"
"  --                         end of options\n"
"\n"
"  --option=value is accepted for options that take a value.\n"
"\n"
"Environment (all optional):\n"
"\n"
" Guest behaviour:\n"
 "  ELFONMAC_LIB_PATH=DIR      guest .so shim lookup dir (default: modules/gpu)\n"
 "  ELFONMAC_VAAPI_LIB_PATH=DIR  guest VA-API shim directory (default: modules/va)\n"
"  ELFONMAC_VULKAN_LIBRARY=FILE  MoltenVK dylib for the Vulkan shim\n"
"  ELFONMAC_LIBC_STUB=1|0     force/disable the libc bridge\n"
"  ELFONMAC_GUEST_PAGE_SIZE=N page size reported to the guest (4096..65536)\n"
"  EOM_HWCAP=MASK            HWCAP reported to the guest\n"
"  EOM_LINUX_PERSONALITY=N    Linux personality (8 = armv8l)\n"
"  EOM_GUEST_IOPRIO=N         virtual ioprio of the guest process\n"
"  EOM_GUEST_NO_NEW_PRIVS=1   virtual no_new_privs state\n"
"  EOM_TMP_DIR=DIR           guest temp dir shared across execs\n"
"  EOM_NATIVE_HELPERS=1      native helpers outside a root\n"
"  EOM_INPROC_EXEC=1         force in-process exec\n"
"  EOM_NO_INPROC_EXEC=1      disable in-process exec (default ON in chroots)\n"
"  EOM_BLOCK_SIGCHLD=1       strict POSIX SIGCHLD mask semantics\n"
"  EOM_NO_SIGALTSTACK=1      do not expose the guest alternate signal stack\n"
"  EOM_SYS_EAGER=1          materialize /sys eagerly (default: on first access)\n"
"  EOM_DEMAND_STACK=1        demand-grown guest stacks\n"
"  EOM_JIT_WRITE_OPEN=1       keep the JIT writable\n"
"  ELFONMAC_NOBRK=1          disable heap growth via brk\n"
"  ELFONMAC_FIXADDR=ADDR     force the guest image base\n"
"  ELFONMAC_NO_IMM=1         skip absolute-address fixups\n"
"  ELFONMAC_IMM_ADDRS=LIST   extra absolute-address sites\n"
"  EOM_SCAN_DATA_ALL=1       scan all data segments for pointer fixups\n"
"\n"
" Limits and supervision:\n"
"  EOM_MAX_FORKS=N           max concurrent child processes (default 32)\n"
"  EOM_MAX_THREADS=N         max concurrent guest threads (default 1024)\n"
"  EOM_CPU_SECONDS=N         per-process CPU ceiling\n"
"  EOM_WALLCLOCK_LIMIT=N     wall-clock limit in seconds\n"
"  EOM_NICE=N                niceness applied to guest processes\n"
"  EOM_PROGRESS_REPORT=N    print a progress report every N seconds\n"
"  EOM_SUPERVISED=1          internal: running under the supervisor\n"
"  EOM_SESSION_FD=N          internal: shared session descriptor\n"
"\n"
" Logs and diagnostics:\n"
"  ELFONMAC_VERBOSE=1        loader/JIT progress, unmapped syscalls\n"
"  ELFONMAC_DEBUG=1          per-syscall and subsystem traces\n"
"  ELFONMAC_ALLDBG=1         all debug flags\n"
"  ELFONMAC_DYNDBG=1         dynamic-loader traces\n"
"  ELFONMAC_FIXDBG=1         address fixup traces\n"
"  ELFONMAC_IMMDBG=1         immediate fixup traces\n"
"  ELFONMAC_RELDBG=1         relocation traces\n"
"  ELFONMAC_NETDBG=1         network traces\n"
"  ELFONMAC_GLTEST=1         OpenGL test clear\n"
"  LFS_DEBUG=1               virtual filesystem traces\n"
"  EOM_DEBUG_SYS=1           syscall table traces\n"
"  EOM_DEBUG_EXEC=1          trace clone/execve/pipe2/dispatch\n"
"  EOM_DEBUG_ABORT=1         trace the guest abort() path\n"
"  EOM_DEBUG_MMAP=1          mmap bookkeeping traces\n"
"  EOM_DEBUG_REPAIR=1        pointer-repair traces\n"
"  EOM_DEBUG_SYMS=1          ELF symbol-table traces\n"
"  EOM_DEBUG_X18=1           x18 stub traces\n"
"  EOM_DEBUG_CC1SLOT=1       cc1 stack-slot traces\n"
"  EOM_DEMAND_DEBUG=1        demand-paging traces\n"
"  EOM_JITDBG=1              JIT slot traces\n"
"  EOM_FUTEX_DEBUG=1         futex waiter/wake traces\n"
"  EOM_TRACE_SYSCALL=1       trace every guest syscall\n"
"  EOM_TRACE_ALLOC=1         trace guest allocations\n"
"  EOM_SPIN_DUMP=N           dump spinning registers after N seconds\n"
"  EOM_CRASH_FULL=1          full register dump on crash\n"
"  EOM_CRASH_KEEP_SEGV=1     keep the loader handler for SEGV/BUS/ILL\n"
"  EOM_NO_CRASH_HANDLER=1    do not install the SEGV/BUS/ILL handler (for gdb)\n"
"  EOM_CRASH_LOG=FILE        append crash diagnostics to FILE\n"
"  EOM_VMDEBUG=1             virtual-memory registry traces\n"
"\n"
" Stability overrides (diagnostics):\n"
"  EOM_PTR_RECOVER=1        enable crash-handler pointer recovery (default off)\n"
"  EOM_NO_PTR_RECOVER=1     disable raw image-pointer recovery in the dispatcher\n"
"  EOM_NO_PTR_BOUND_FIXUP=1 disable bounded image-pointer fixup\n"
"  EOM_NO_TP_RECOVER=1       disable junk-TP recovery\n"
"  EOM_NO_BRIDGE=1           disable the guest signal bridge\n"
"  EOM_NO_ETEXEC_FIXUP=1     disable ET_EXEC relocation fixups\n"
"  EOM_PC_STREAK_CAP=N       cap of repeated faults at one PC\n"
"  EOM_NO_X18_STUB=1        disable the x18 resume stub\n"
"  EOM_NO_THREADS=1          make guest thread creation fail (EAGAIN)\n"
"  EOM_IGNORE_SIGCHLD=1      install SIG_IGN for SIGCHLD\n"
"\n"
" JIT / x18:\n"
"  EOM_X18_MODE=MODE         same as --x18 (default auto)\n"
"  EOM_X18_REWRITE=1         enable the legacy x18 register rewriter\n"
"  EOM_X18_SHADOW=0          disable x18 shadow trampolines\n"
"  EOM_X18_REWRITE_LIBS=1    apply the rewriter to libraries\n"
"  EOM_X18_REWRITE_DEBUG=1   rewriter traces\n"
"  EOM_X18_NO_CACHE=1        disable the rewriter patch-list cache\n"
"\n"
" Advanced layout/debug tools:\n"
"  EOM_FIXED_LAYOUT=1        deterministic guest address layout\n"
"  EOM_RO_GUARD_ADDR=ADDR    make the page at ADDR read-only (first-writer trap)\n"
"  EOM_GUARD_SEM=1           guard the sem_t field page (with SEM_ADDR)\n"
"  EOM_GUARD_SEM_ADDR=ADDR   absolute address of the guarded field\n"
"  EOM_GUARD_UCTX=1          guard ucontext pages during handlers\n"
"  EOM_HW_WATCH_ADDR=ADDR    arm a hardware write watchpoint from start\n"
"  EOM_HW_WATCH_TPOFF=OFF   arm it at TP+OFF (signed) at thread init\n"
"  EOM_HW_WATCH=1           arm it at the scanned field address\n"
"  EOM_HW_WATCH_ABS=OFF     arm a watchpoint at image offset OFF\n"
"  EOM_HW_WATCH_EXTRA=OFF   second watchpoint slot (x86-64 only)\n"
"  EOM_LOCK_REPAIR=1        release impossible INT_MIN lock state\n"
"  EOM_COND_POLL_MS=N       condvar waits return a spurious wakeup after N ms\n"
"  EOM_RESUME_CLOBBER_X16=1 resume signals sacrificing x16\n"
"  EOM_SKIP_HANDLER=1       skip running guest signal handlers\n"
"  EOM_SKIP_FUTEX_WAKE=1     ignore futex wake calls\n"
"  EOM_ALLOC_CHECK=1        allocation canaries\n"
"\n"
" Standard variables (inherit the host value): HOME, TMPDIR, DISPLAY,\n"
" LD_LIBRARY_PATH, LD_BIND_NOW, POSIXLY_CORRECT.\n"
"\n"
"Examples:\n"
"  %s --root ./rootfs /bin/sh\n"
"  %s --root ./rootfs --bind /tmp:/data /bin/sh\n"
"  %s ./busybox.elf uname -a\n",
      EOM_VERSION, EOM_ARCH, prog, prog, prog, prog);
}

/* Separa "--opcao=valor": devolve o valor e guarda o nome em name. */
static const char *opt_inline_value(const char *opt, char *name,
                                    size_t namesz) {
  if (opt[0] != '-' || opt[1] != '-') return NULL;
  const char *eq = strchr(opt, '=');
  if (!eq || eq == opt + 2) return NULL;
  size_t n = (size_t)(eq - opt);
  if (n >= namesz) return NULL;
  memcpy(name, opt, n);
  name[n] = 0;
  return eq + 1;
}

#if defined(__x86_64__)
/* Keep the usual Linux ET_EXEC range free while X11/CGL initialize. With a
 * small Mach-O PAGEZERO, their early allocations would otherwise occupy it. */
extern unsigned char *eom_x86_image_base;
static int x86_image_used;
static const size_t x86_image_reservation_size = 64ULL * 1024 * 1024;
#endif

int eom_main(int argc, const char **argv) {
  if (getenv("EOM_GPU_PROBE")) {
    void *probe_surface = eom_gpu_nv12_plane_surface(0, 64, 64);
    fprintf(stderr, "[LOADER-PROBE-START] thread=%d\n",
            eom_gpu_probe_thread(probe_surface, 64, 64));
  }
  eom_x18_capture_host();  if (getenv("ELFONMAC_DEBUG")) {
    Dl_info info;
    if (dladdr((void *)eom_main, &info) && info.dli_fbase)
      fprintf(stderr, "[BASE] ElfOnMac %p\n", info.dli_fbase);
  }
  title_prepare(argc, argv);
  eom_tty_save();
  /* Resolve the x18 strategy once (the CLI may already have done it). */
  if (eom_x18_configure(NULL) != 0) {
    fprintf(stderr, "[-] x18 strategy requested by EOM_X18_MODE is not available\n");
    return 1;
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  /* EOM_NO_CRASH_HANDLER leaves SEGV/BUS/ILL to an outer debugger. */
  if (!getenv("EOM_NO_CRASH_HANDLER"))
    install_crash_handler();
  /* Servidor de excecoes Mach ativo por padrao no arm64: demanda de
   * paginas e emulacao de instrucoes ilegais (MRS de ID regs).
   * EOM_NO_DEMAND desliga (diagnostico). */
  if (!getenv("EOM_NO_DEMAND"))
    eom_demand_start();
  {
    const char *pr = getenv("EOM_PROGRESS_REPORT");
    if (pr && *pr) {
      long secs = strtol(pr, NULL, 10);
      if (secs > 0) {
        pthread_t th;
        if (pthread_create(&th, NULL, eom_progress_thread,
                           (void *)(intptr_t)secs) == 0)
          pthread_detach(th);
      }
    }
    const char *sd = getenv("EOM_SPIN_DUMP");
    if (sd && *sd) {
      long secs = strtol(sd, NULL, 10);
      if (secs > 0) {
        pthread_t th;
        if (pthread_create(&th, NULL, eom_spin_dump_thread,
                           (void *)(intptr_t)secs) == 0)
          pthread_detach(th);
      }
    }
    const char *wl = getenv("EOM_WALLCLOCK_LIMIT");
    if (wl && *wl) {
      char *end = NULL;
      errno = 0;
      long secs = strtol(wl, &end, 10);
      if (!errno && end && !*end && secs > 0 && secs <= 86400) {
        pthread_t th;
        if (pthread_create(&th, NULL, eom_watchdog_thread,
                           (void *)(intptr_t)secs) == 0)
          pthread_detach(th);
      }
    }
  }
  /* --root DIR: chroot emulado antes de carregar o convidado */
  const char *loader_path_saved = argv[0];
  {
    char real[1024], exe[1024];
    uint32_t exe_len = sizeof(exe);
    if (realpath(argv[0], real) ||
        (_NSGetExecutablePath(exe, &exe_len) == 0 && realpath(exe, real)))
      g_loader_abs = strdup(real);
    else
      g_loader_abs = argv[0];
    eom_launcher_exec_set(g_loader_abs);
  }
  /* Opcoes do loader antes do binario do convidado. */
  int exec_mode = 0;
  int exec_argv0 = 0;
  int kill_mode = 0;
  int enable_x11 = 0;
  int x11_mode = 0; /* 0 = xquartz (host display), 1 = embedded eomxserver, 2 = auto */
  int enable_pulseaudio = 0;
  int enable_wayland = 0;
  int enable_gpu = 0;
  int enable_vaapi = 0;
  const char *tmp_dir = NULL;
  while (argc > 1) {
    const char *opt = argv[1];
    if (!strcmp(opt, "--")) { argv++; argc--; break; }
    if (opt[0] != '-') break;
    char name[64];
    const char *inline_val = opt_inline_value(opt, name, sizeof(name));
    if (inline_val) opt = name;

    if (!strcmp(opt, "-h") || !strcmp(opt, "--help")) {
      print_help(loader_path_saved);
      return 0;
    }
    if (!strcmp(opt, "-V") || !strcmp(opt, "--version")) {
      print_version();
      return 0;
    }
    if (!strcmp(opt, "--x18")) {
      const char *val = inline_val;
      if (!val) {
        if (argc < 3) {
          fprintf(stderr, "[-] %s requires an argument (try --help)\n", opt);
          return 1;
        }
        val = argv[2];
        argv += 2; argc -= 2;
      } else {
        argv++; argc--;
      }
      if (eom_x18_configure(val) != 0) {
        fprintf(stderr, "[-] x18 strategy '%s' is not available (try --x18=auto|off)\n", val);
        return 1;
      }
      continue;
    }
    if (!strcmp(opt, "--sensors")) {
      if (inline_val) {
        fprintf(stderr, "[-] %s takes no argument\n", opt);
        return 1;
      }
      /* Environment, not a local: execve reentry forwards environ only. */
      setenv("EOM_SENSORS", "1", 1);
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--x11")) {
      const char *mode = inline_val;
      if (!mode && argc >= 3 &&
          (!strcmp(argv[2], "xquartz") || !strcmp(argv[2], "embedded") ||
           !strcmp(argv[2], "auto"))) {
        mode = argv[2];
        argv++;
        argc--;
      }
      if (mode && strcmp(mode, "xquartz") && strcmp(mode, "embedded") &&
          strcmp(mode, "auto")) {
        fprintf(stderr, "[-] --x11: unknown mode '%s' (use xquartz, embedded or auto)\n", mode);
        return 1;
      }
      enable_x11 = 1;
      /* Bare --x11 prefers the custom eomxserver (shared, idle-exiting)
       * when it is available and falls back to the host XQuartz display.
       * --x11=xquartz forces the host display; --x11=embedded forces the
       * custom server. */
      x11_mode = !mode || !strcmp(mode, "auto")     ? 2
                 : !strcmp(mode, "embedded")       ? 1
                                                  : 0;
      argv++;
      argc--;
      continue;
    }
    if (!strcmp(opt, "--pulseaudio") ||
        !strcmp(opt, "--wayland") || !strcmp(opt, "--gpu") ||
        !strcmp(opt, "--vaapi")) {
      if (inline_val) {
        fprintf(stderr, "[-] %s takes no argument\n", opt);
        return 1;
      }
      if (!strcmp(opt, "--pulseaudio"))
        enable_pulseaudio = 1;
      else if (!strcmp(opt, "--wayland"))
        enable_wayland = 1;
      else if (!strcmp(opt, "--vaapi"))
        enable_vaapi = 1;
      else
        enable_gpu = 1;
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--root") || !strcmp(opt, "--chroot") ||
        !strcmp(opt, "--bind") || !strcmp(opt, "--net") ||
        !strcmp(opt, "--block") || !strcmp(opt, "--chroot-hard") ||
        !strcmp(opt, "--tmp") || !strcmp(opt, "--tmp_path")) {
      const char *val = inline_val;
      if (!val) {
        if (argc < 3) {
          fprintf(stderr, "[-] %s requires an argument (try --help)\n", opt);
          return 1;
        }
        val = argv[2];
        argv += 2; argc -= 2;
      } else {
        argv++; argc--;
      }
      if (!strcmp(opt, "--root") || !strcmp(opt, "--chroot")) {
        if (g_chroot_dir) {
          fprintf(stderr, "[-] --root given more than once\n");
          return 1;
        }
        char *real = realpath(val, NULL);
        struct stat st;
        if (!real || stat(real, &st) || !S_ISDIR(st.st_mode)) {
          fprintf(stderr, "[-] invalid root directory: %s\n", val);
          free(real);
          return 1;
        }
        g_chroot_dir = real;
      } else if (!strcmp(opt, "--bind")) {
        if (eom_bind_add(val)) { perror("--bind HOST:GUEST"); return 1; }
      } else if (!strcmp(opt, "--net")) {
        if (lfs_net_config(val)) {
          fprintf(stderr, "[-] invalid --net policy: %s\n", val);
          return 2;
        }
      } else if (!strcmp(opt, "--block")) {
        if (eom_block_add(val)) {
          fprintf(stderr, "[-] invalid --block list: %s\n", val);
          return 1;
        }
      } else if (!strcmp(opt, "--chroot-hard")) {
        if (eom_hard_mode_set(val)) {
          fprintf(stderr,
                  "[-] invalid --chroot-hard mode: %s (use one-shot, "
                  "userland or macos)\n",
                  val);
          return 1;
        }
      } else {
        tmp_dir = val;
      }
      continue;
    }
    if (!strcmp(opt, "--no-root")) {
      if (inline_val) {
        fprintf(stderr, "[-] %s takes no argument\n", opt);
        return 1;
      }
      g_guest_forward_user = 1;
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--kill")) {
      if (inline_val) {
        fprintf(stderr, "[-] --kill takes no argument\n");
        return 1;
      }
      kill_mode = 1;
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--libc-stub") || !strcmp(opt, "--no-libc-stub")) {
      if (inline_val) {
        fprintf(stderr, "[-] %s takes no argument\n", opt);
        return 1;
      }
      setenv("ELFONMAC_LIBC_STUB", !strcmp(opt, "--libc-stub") ? "1" : "0", 1);
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--exec") || !strcmp(opt, "--exec-argv0")) {
      /* Interno: reentrada do execve do convidado. */
      if (inline_val || argc < 4) return 1;
      exec_mode = 1;
      exec_argv0 = !strcmp(opt, "--exec-argv0");
      g_guest_elf = argv[2];
      argv += 2; argc -= 2;
      break;
    }
    fprintf(stderr, "[-] unknown option: %s (try --help)\n", opt);
    return 1;
  }
  if (kill_mode) {
    int killed = eom_root_session_kill(g_chroot_dir, SIGKILL);
    if (killed < 0) {
      fprintf(stderr, "[-] --kill: %s\n", strerror(errno));
      return 1;
    }
    printf("killed %d process(es)%s\n", killed,
           (g_chroot_dir && *g_chroot_dir) ? " in root" : "");
    return 0;
  }
  int rooted = g_chroot_dir && *g_chroot_dir;
  /* Forwarded services stage their mounts under the session tmp root. */
  if ((rooted || tmp_dir || getenv("EOM_TMP_DIR") || enable_x11 || enable_pulseaudio) &&
      eom_tmp_init(tmp_dir))
    die("init /tmp");
  if (getenv("EOM_GPU_PROBE")) {
    void *probe_surface = eom_gpu_nv12_plane_surface(0, 64, 64);
    fprintf(stderr, "[LOADER-PROBE-EARLY] thread=%d\n",
            eom_gpu_probe_thread(probe_surface, 64, 64));
  }
  /* Publish the cross-process memory service for this guest process. */
  eom_peer_server_start();
  if ((enable_x11 || enable_pulseaudio || enable_wayland || enable_gpu || enable_vaapi) &&
      eom_hard_mode() == EOM_HARD_MACOS) {
    fprintf(stderr, "[-] graphics forwarding requires an emulated root, not --chroot-hard macos\n");
    return 1;
  }
  /* Reexec of a guest: the forwarded-service masks lived in the previous
   * process image. Rebuild them from the EOM_* environment. */
  if (exec_mode && eom_forwarded_replay()) {
    fprintf(stderr, "[-] exec: cannot rebuild forwarded services: %s\n", strerror(errno));
    return 1;
  }
  /* X11 graphical apps default to the host GPU shims: Apple's CGL OpenGL
   * for GL/GLX/GLES and MoltenVK/KosmicKrisp for Vulkan. EOM_NO_GPU=1 keeps
   * the guest Mesa stack (llvmpipe/lavapipe). */
  int gpu_auto = 0;
  if (!enable_gpu && enable_x11 && !getenv("EOM_NO_GPU")) {
    enable_gpu = 1;
    gpu_auto = 1;
  }
  if (enable_gpu && enable_guest_gpu(rooted)) {
    if (!gpu_auto) {
      fprintf(stderr, "[-] --gpu: cannot expose the host GPU OpenGL: %s "
                      "(build the guest shims and point ELFONMAC_LIB_PATH at them)\n",
              strerror(errno));
      return 1;
    }
    /* No shims available: keep --x11 usable with the guest Mesa stack. */
    enable_gpu = 0;
  }
  if (enable_vaapi && enable_guest_vaapi(rooted)) {
    fprintf(stderr, "[-] --vaapi: %s (run cmake --build build --target modules-va "
                    "or set ELFONMAC_VAAPI_LIB_PATH)\n", strerror(errno));
    return 1;
  }
  int x11_embedded = 0;
  if (enable_x11) {
    x11_embedded = x11_mode == 1;
    if (x11_mode == 2) {
      char xserver[EOM_PATH_CAP];
      x11_embedded = find_eomxserver(xserver, sizeof(xserver)) == 0;
    }
  }
  if (enable_x11 && enable_guest_x11(rooted, x11_embedded)) {
    fprintf(stderr, "[-] --x11%s: cannot use DISPLAY=%s: %s (%s)\n",
            x11_embedded ? "=embedded" : "",
            getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)", strerror(errno),
            x11_embedded ? "check eomxserver/EOM_XSERVER"
                         : "check XQuartz and XAUTHORITY");
    return 1;
  }
  if (enable_pulseaudio && enable_guest_pulseaudio(rooted)) {
    fprintf(stderr, "[-] --pulseaudio: %s (check pactl, PULSE_COOKIE and PULSE_SERVER)\n",
            strerror(errno));
    return 1;
  }
  if (enable_wayland && enable_guest_wayland()) {
    fprintf(stderr, "[-] --wayland: cannot find a running Wayland compositor: %s "
                    "(start Cocoa-Way or set WAYLAND_DISPLAY)\n", strerror(errno));
    return 1;
  }
  /* Sem chroot o convidado acessa tudo como um processo macOS normal: /dev,
   * /tmp, mounts, pids e rede do host. No chroot, /dev e /tmp passam a ser
   * mapeados (--tmp/--tmp_path forcam um diretorio fixo). */
  int hard = eom_hard_mode();
  if (hard == EOM_HARD_MACOS) {
    if (eom_bind_count()) {
      fprintf(stderr, "[-] --chroot-hard macos cannot be combined with --bind\n");
      return 1;
    }
    if (!g_chroot_dir || !*g_chroot_dir) {
      fprintf(stderr, "[-] --chroot-hard macos requires --root DIR\n");
      return 1;
    }
    /* chroot(2) nativo: depois dele o /dev do host deixa de existir, por
     * isso preparamos device nodes reais dentro da raiz. Numa reentrada
     * em processo o chroot ja esta ativo. */
    if (!eom_hard_entered()) {
      if (eom_hard_prepare(g_chroot_dir, hard)) {
        fprintf(stderr, "[-] chroot-hard (macos) prepare: %s\n",
                strerror(errno));
        return 1;
      }
      if (eom_hard_enter(g_chroot_dir)) {
        fprintf(stderr, "[-] chroot-hard (macos) enter: %s\n",
                strerror(errno));
        return 1;
      }
    }
    g_chroot_dir = "/"; /* daqui em diante a traducao e identidade */
  } else if (hard == EOM_HARD_USERLAND) {
    if (!g_chroot_dir || !*g_chroot_dir) {
      fprintf(stderr, "[-] --chroot-hard userland requires --root DIR\n");
      return 1;
    }
  } else if (hard == EOM_HARD_ONESHOT) {
    if (g_chroot_dir && *g_chroot_dir) {
      fprintf(stderr,
              "[-] --chroot-hard one-shot runs without a chroot; remove "
              "--root\n");
      return 1;
    }
  }
  if (hard == EOM_HARD_MACOS && !exec_mode) {
    /* Modo macOS: binario nativo da raiz e execv direto; um ELF segue para
     * o carregador do ElfOnMac (exec em processo para os filhos). */
    const char *cmd = (argc > 1 && argv[1]) ? argv[1] : "/bin/sh";
    int is_elf = 0;
    if (argc > 1) {
      int fd = open(cmd, O_RDONLY);
      unsigned char magic[4] = {0};
      int n = fd >= 0 ? (int)read(fd, magic, 4) : 0;
      if (fd >= 0) close(fd);
      is_elf = n == 4 && !memcmp(magic, ELFMAG, SELFMAG);
    }
    if (!is_elf) {
      if (argc > 1)
        execv(cmd, (char *const *)(argv + 1));
      else {
        char *def[] = {"/bin/sh", NULL};
        execv(def[0], def);
      }
      fprintf(stderr, "[-] chroot-hard macos exec %s: %s\n", cmd,
              strerror(errno));
      return 1;
    }
  }
  if (rooted && eom_dev_init(g_chroot_dir))
    die("init /dev");
  if (getenv("EOM_GPU_PROBE")) {
    void *probe_surface = eom_gpu_nv12_plane_surface(0, 64, 64);
    fprintf(stderr, "[LOADER-PROBE-LATE] thread=%d\n",
            eom_gpu_probe_thread(probe_surface, 64, 64));
  }
  if (g_chroot_dir) {
    char cwd[EOM_PATH_CAP], guest_cwd[EOM_PATH_CAP];
    /* A cwd inside a bind source is still a guest cwd, so ask the path
     * resolver instead of comparing against the root prefix only. */
    int inside = getcwd(cwd, sizeof(cwd)) &&
                 !eom_path_reverse(g_chroot_dir, NULL, cwd, guest_cwd,
                                   sizeof(guest_cwd));
    /* Exec preserves the guest cwd, but a host cwd outside the root must not
     * leak (or become a chroot escape): fall back to the guest /. */
    if ((!exec_mode || !inside) && chdir(g_chroot_dir) != 0)
      die("chdir root");
  }
  /* Nao alterar o grupo de processo do terminal: isso faz o zsh suspender
   * o loader quando o shell convidado manipula o foreground. */
  elfonmac_verbose = getenv("ELFONMAC_VERBOSE") != NULL;
#if defined(__aarch64__) || defined(__arm64__)
  /* Captura o TP do host antes de construir trampolines: o valor e injetado
   * como imediato absoluto em cada trampoline para trocar o TLS. */
  {
    pthread_key_t hk;
    pthread_key_create(&hk, NULL);
    pthread_setspecific(hk, (void *)1);
    EOM_READ_TP(g_host_tp);

  }
#endif
  /* AArch64 uses TLS above TP; x86-64 Variant II uses TLS below TP.
   * Both stub paths share the centered 1 MiB reservation. */
  {
    void *tls = mmap(NULL, 1ULL << 20, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
    if (tls == MAP_FAILED)
      die("mmap guest tls");
    g_guest_tp = (uintptr_t)tls + (1ULL << 19);
    g_guest_tp_good = g_guest_tp;
#if defined(__x86_64__)
    *(uintptr_t *)g_guest_tp=g_guest_tp;
#endif
  }
  g_loader_path = loader_path_saved;
  if (argc > 1 && !exec_mode)
    g_guest_elf = argv[1];
  if (g_guest_elf && !(g_chroot_dir && g_chroot_dir[0])) {
    char guest_real[1024];
    if (realpath(g_guest_elf, guest_real))
      g_guest_elf = strdup(guest_real);
  }
  /* A child re-exec'd through /proc/self/exe: resolve it now, while the
   * inherited VFS context still knows the real executable path. Storing
   * /proc/self/exe as the new context would make the next resolution loop. */
  if (g_guest_elf && !strcmp(g_guest_elf, "/proc/self/exe")) {
    char exe[EOM_PATH_CAP];
    int n = lfs_readlink(g_guest_elf, exe, sizeof(exe) - 1);
    if (n > 0 && strcmp(exe, "/proc/self/exe")) {
      exe[n] = '\0';
      g_guest_elf = strdup(exe);
    }
  }
  init_proc_fs();
  /* Applets de dump de bytes: implementacao nativa no host (o caminho
   * readv/TLS do musl nao e suportado pelo Darwin). */
  if (argc > 2 && getenv("EOM_NATIVE_HELPERS") && !g_chroot_dir && !eom_bind_count()) {
    extern int dumphelper(const char *, int, char **);
    const char *base = strrchr(argv[2], '/');
    base = base ? base + 1 : argv[2];
    if (!strcmp(base, "xxd") || !strcmp(base, "hexdump") ||
        !strcmp(base, "od")) {
      dumphelper(base, argc - 2, (char **)(argv + 2));
      return 0;
    }
  }
  if (argc < 2) {
    fprintf(stderr,
            "usage: %s [options] <linux.elf> [args...]\n"
            "try '%s --help' for more information\n",
            loader_path_saved, loader_path_saved);
    return 1;
  }

  if (eom_session_init()) die("guest session limits");
  /* llvmpipe's multi-worker pool deadlocks under the guest threading
   * emulation (futex/pthread lock cycle), so default to a single worker
   * unless the user asked for another value. */
  if (!getenv("LP_NUM_THREADS"))
    setenv("LP_NUM_THREADS", "1", 1);
  if (g_chroot_dir && *g_chroot_dir &&
      eom_root_session_open(g_chroot_dir))
    die("root process registry");
  eom_guest_threads_init();
  eom_guest_cred_init();
  page_size = (uint64_t)sysconf(_SC_PAGESIZE);
  g_guest_page_size = page_size;
  {
    const char *guest_ps = getenv("ELFONMAC_GUEST_PAGE_SIZE");
    if (guest_ps && *guest_ps) {
      char *end = NULL;
      unsigned long long requested = strtoull(guest_ps, &end, 0);
      if (end && !*end && requested >= 4096 && requested <= 65536 &&
          (requested & (requested - 1)) == 0)
        g_guest_page_size = (uint64_t)requested;
    }
  }

  /* Com chroot/binds, um caminho absoluto do convidado normalmente e
   * relativo a raiz; se so existir no host, mantem o caminho como veio (o
   * argumento costuma ser o caminho do binario no host). */
  char elf_host_path[EOM_PATH_CAP];
  const char *elf_path = g_guest_elf ? g_guest_elf : argv[1];
  /* ps/Activity Monitor mostram o binario do convidado, nao o loader.
   * Usa o nome visivel ao convidado: /bin/sleep continua "sleep" mesmo
   * quando o host resolve o symlink para busybox. */
  const char *guest_title = strrchr(elf_path, '/');
  guest_title = guest_title ? guest_title + 1 : elf_path;
  title_apply(guest_title);
  if ((g_chroot_dir && g_chroot_dir[0]) || eom_bind_count()) {
    const char *mapped =
        map_guest_path(elf_path, elf_host_path, sizeof(elf_host_path));
    struct stat st;
    if (exec_mode) {
      if (!mapped) {
        fprintf(stderr, "[-] resolve guest exec path '%s': %s\n", elf_path, strerror(errno));
        exit(1);
      }
      elf_path = mapped;
    } else if (mapped && (stat(mapped, &st) == 0 || stat(elf_path, &st) != 0))
      elf_path = mapped;
  }
  if (!elf_path) die("resolve ELF path");
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[DBG] elf_path='%s'\n", elf_path);
  int fd = open(elf_path, O_RDONLY);
  if (fd < 0) {
    fprintf(stderr, "[-] cannot open guest ELF '%s'%s%s\n", elf_path,
            g_chroot_dir && g_chroot_dir[0] ? " under root " : "",
            g_chroot_dir && g_chroot_dir[0] ? g_chroot_dir : "");
    perror(elf_path);
    return 1;
  }

  /* Dispatcher: ELF Linux -> ElfOnMac; qualquer outro -> loader do macOS */
  unsigned char magic[4];
  ssize_t magic_len = pread(fd, magic, sizeof(magic), 0);
  eom_exec_plan script;
  int is_script = !exec_mode && (g_chroot_dir || eom_bind_count()) && magic_len >= 2 &&
                  magic[0] == '#' && magic[1] == '!';
  if (is_script) {
    close(fd);
    if (eom_exec_prepare(&script, g_guest_elf, argv + 1, arch_machine(), map_guest_path)) {
      fprintf(stderr, "[-] cannot launch guest script '%s': %s\n", g_guest_elf, strerror(errno));
      return 126;
    }
    elf_path = map_guest_path(script.target, elf_host_path, sizeof(elf_host_path));
    if (!elf_path || (fd = open(elf_path, O_RDONLY)) < 0)
      die("open guest script interpreter");
    g_guest_elf = script.target;
  } else if (magic_len != sizeof(magic) || memcmp(magic, ELFMAG, SELFMAG) != 0) {
    close(fd);
    if (exec_mode || g_chroot_dir || eom_bind_count()) {
      fprintf(stderr,"[-] guest exec target is not ELF64\n");return 126;
    }
    execv(elf_path, (char *const *)&argv[1]);
    perror("execv");
    return 127;
  }

  Elf64_Ehdr eh;
  uint64_t elf_size;
  if (elf_file_size(fd, &elf_size) != 0 ||
      pread(fd, &eh, sizeof(eh), 0) != sizeof(eh) ||
      !elf_header_ok(&eh, elf_size)) {
    fprintf(stderr, "[-] invalid or unsupported ELF64 header\n");
    close(fd);
    return 1;
  }
  if (eh.e_machine != arch_machine()) {
    fprintf(stderr, "[-] wrong architecture: expected %d, got %d\n",
            arch_machine(), eh.e_machine);
    return 1;
  }
  if (elfonmac_verbose)
    fprintf(stderr, "[+] ELF64 %s OK (entry=0x%llx)\n",
            eh.e_machine == EM_X86_64 ? "x86-64" : "AArch64",
            (unsigned long long)eh.e_entry);

  /* Intervalo virtual ocupado pelo binario (ET_EXEC: enderecos absolutos) */
  uint64_t vmin = UINT64_MAX, vmax = 0;
  uint64_t seg_lo[64], seg_hi[64];
  int nseg = 0;
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    if (pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph)) != sizeof(ph))
      die("read phdr");
    if (ph.p_type != PT_LOAD)
      continue;
    if (!elf_load_segment_ok(&ph, elf_size)) {
      fprintf(stderr, "[-] invalid ELF load segment %d\n", i);
      close(fd);
      return 1;
    }
    if (ph.p_memsz == 0)
      continue;
    if (ph.p_vaddr < vmin) vmin = ph.p_vaddr;
    if (ph.p_vaddr + ph.p_memsz > vmax) vmax = ph.p_vaddr + ph.p_memsz;
    if (nseg < 64) {
      seg_lo[nseg] = ph.p_vaddr;
      seg_hi[nseg] = ph.p_vaddr + ph.p_memsz;
      nseg++;
    }
  }
  if (vmin == UINT64_MAX)
    die("no PT_LOAD segments");

  uint64_t lo = align_down(vmin), hi = align_up(vmax);
  g_main_image_vmin = lo;
  g_main_image_vmax = hi;
  if (hi <= lo || hi - lo > EOM_VM_MAX_MAIN_IMAGE) {
    fprintf(stderr, "[-] invalid ELF image span\n");
    close(fd);
    return 1;
  }
  /* Page-aligned holes between PT_LOAD segments: unused address space inside
   * the image that the ARM64 JIT can use for near trampolines. */
  for (int i = 1; i < nseg; i++) {
    uint64_t l = seg_lo[i], h = seg_hi[i];
    int j = i - 1;
    while (j >= 0 && seg_lo[j] > l) {
      seg_lo[j + 1] = seg_lo[j];
      seg_hi[j + 1] = seg_hi[j];
      j--;
    }
    seg_lo[j + 1] = l;
    seg_hi[j + 1] = h;
  }
  uint64_t gap_lo[64], gap_hi[64];
  int ngap = 0;
  for (int i = 1; i < nseg; i++) {
    uint64_t a = align_up(seg_hi[i - 1]), b = align_down(seg_lo[i]);
    if (b >= a + page_size) {
      gap_lo[ngap] = a;
      gap_hi[ngap] = b;
      ngap++;
    }
  }
  /* Page-aligned holes between allocated sections: linker padding inside a
   * PT_LOAD that no section uses. The ARM64 shadow trampoline must stay
   * within +/-128 MiB of its site, so an oversized image needs these. */
  uint64_t hole_lo[32], hole_hi[32];
  int nhole = 0;
  if (eh.e_machine == EM_AARCH64 && eh.e_shoff &&
      eh.e_shentsize == sizeof(Elf64_Shdr) && eh.e_shnum) {
    struct sec_span { uint64_t lo, hi; } *ss = calloc(eh.e_shnum, sizeof(*ss));
    size_t ns = 0;
    if (ss) {
      for (int i = 0; i < eh.e_shnum; i++) {
        Elf64_Shdr sh;
        if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
          continue;
        if (!(sh.sh_flags & SHF_ALLOC) || !sh.sh_size || sh.sh_addr < lo ||
            sh.sh_addr >= hi || sh.sh_size > hi - sh.sh_addr)
          continue;
        size_t j = ns++;
        while (j > 0 && ss[j - 1].lo > sh.sh_addr) {
          ss[j] = ss[j - 1];
          j--;
        }
        ss[j].lo = sh.sh_addr;
        ss[j].hi = sh.sh_addr + sh.sh_size;
      }
      uint64_t run = ns ? ss[0].hi : 0;
      for (size_t i = 1; i < ns && nhole < 32; i++) {
        if (ss[i].lo > run) {
          uint64_t a = align_up(run), b = align_down(ss[i].lo);
          if (b >= a + 4096) {
            hole_lo[nhole] = a;
            hole_hi[nhole] = b;
            nhole++;
          }
        }
        if (ss[i].hi > run)
          run = ss[i].hi;
      }
      free(ss);
    }
  }
  /*
   * MAP_FIXED e rejeitado em alguns macOS recentes. Pedimos o endereco
   * original como dica e aceitamos qualquer base: o bias resultante e
   * aplicado a segmentos e entry point. Binarios PIE/ET_DYN (e o teste
   * sem libc, que so usa enderecamento relativo ao RIP) funcionam assim.
   */
  if (!elf_metadata_ok(fd, &eh, elf_size, lo, hi)) {
    fprintf(stderr, "[-] invalid ELF metadata\n");
    close(fd); return 1;
  }
  void *desired = eh.e_type == ET_EXEC ? (void *)lo : NULL;
  void *base = MAP_FAILED;
  void *arm_arena = MAP_FAILED;
  size_t arm_arena_size = 512ULL * 1024 * 1024;
  size_t arm_prefix = 0;
  if (eh.e_type == ET_EXEC) {
    /* Try the link address first on every host: a biased ET_EXEC has no
     * relocations for its absolute references. macOS/arm64 refuses low
     * mappings (fallback below); macOS/x86_64 accepts them. */
    /* ET_EXEC nao tem relocacoes: os ponteiros absolutos do binario
     * apontam para os enderecos de link, por isso a imagem tem de ser
     * carregada exatamente onde o kernel Linux a colocaria. */
    /* Never replace an unknown host mapping just to obtain a guest VA. */
#if defined(__x86_64__)
    uintptr_t image_base = (uintptr_t)eom_x86_image_base;
    if (!x86_image_used && lo >= image_base &&
        hi <= image_base + x86_image_reservation_size) {
      if (mprotect(desired, hi - lo, PROT_READ | PROT_WRITE) == 0) {
        base = desired;
        x86_image_used = 1;
      }
    }
#endif
    if (base == MAP_FAILED)
      base = mmap(desired, hi - lo, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANON, -1, 0);
    if (base != MAP_FAILED && base != desired) {
      munmap(base, hi - lo);
      base = MAP_FAILED;
    }
    if (base == MAP_FAILED && elfonmac_verbose) {
      mach_vm_address_t ra = (mach_vm_address_t)(uintptr_t)desired;
      mach_vm_size_t rsz = 0;
      vm_region_basic_info_data_64_t ri;
      mach_port_t robj = MACH_PORT_NULL;
      mach_msg_type_number_t ric = VM_REGION_BASIC_INFO_COUNT_64;
      /* macOS/arm64 keeps user mappings above ~4 GiB, so an ET_EXEC guest
       * cannot run at its link address; the arena+bias path is required. */
      if (mach_vm_region(mach_task_self(), &ra, &rsz, VM_REGION_BASIC_INFO_64,
                         (vm_region_info_t)&ri, &ric, &robj) == KERN_SUCCESS) {
        fprintf(stderr,
                "[!] preferred mapping at %p unavailable (next region %#llx); "
                "using arena\n",
                desired, (unsigned long long)ra);
        mach_port_deallocate(mach_task_self(), robj);
      } else
        fprintf(stderr, "[!] preferred mapping at %p unavailable; using arena\n", desired);
    }
  }
  if (base == MAP_FAILED) {
    if (eh.e_machine == EM_AARCH64) {
      /* arena reservada mantem imagem + trampolines a alcance de branch */
      if (hi - lo > 127ULL * 1024 * 1024) {
        /* The image is wider than the branch window: keep free arena space
         * before it so early sites still get near trampolines. */
        arm_prefix = 16ULL * 1024 * 1024;
        arm_arena_size = arm_prefix + (size_t)(hi - lo) + 64ULL * 1024 * 1024;
        arm_arena = mmap(NULL, arm_arena_size, PROT_NONE,
                         MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        if (arm_arena == MAP_FAILED)
          die("mmap arena");
        desired = (uint8_t *)arm_arena + arm_prefix;
        if (mprotect(desired, hi - lo, PROT_READ | PROT_WRITE) != 0)
          die("mprotect load image");
        base = desired;
        arch_set_arena_range((uint64_t)(uintptr_t)arm_arena, arm_arena_size);
        elf_dyn_set_map_hint((uintptr_t)arm_arena + arm_arena_size + 0x1000000);
        if (elfonmac_verbose)
          fprintf(stderr, "[+] large image (%llu MB) in arena @ %p\n",
                  (unsigned long long)((hi - lo) >> 20), arm_arena);
      } else {
        const char *fixed_arena = getenv("EOM_FIXED_LAYOUT");
        if (fixed_arena && fixed_arena[0] == '1') {
          /* Diagnostico: quem ocupa a ancora deterministica? */
          mach_vm_address_t qa = 0x140000000ULL;
          mach_vm_size_t qsz = 0;
          vm_region_basic_info_data_64_t qi;
          mach_msg_type_number_t qc = VM_REGION_BASIC_INFO_COUNT_64;
          mach_port_t qo = MACH_PORT_NULL;
          if (mach_vm_region(mach_task_self(), &qa, &qsz, VM_REGION_BASIC_INFO_64,
                             (vm_region_info_t)&qi, &qc, &qo) == KERN_SUCCESS)
            fprintf(stderr, "[FIXED] %#llx ocupado: regiao %#llx-%#llx prot=%d\n",
                    (unsigned long long)0x140000000ULL, (unsigned long long)qa,
                    (unsigned long long)(qa + qsz), qi.protection);
          if (qo != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), qo);
          /* Deterministic anchor for debugging guest layouts: the hint is
           * honoured only when the range is free, and we verify it. */
          arm_arena = mmap((void *)(uintptr_t)0x140000000ULL, arm_arena_size,
                           PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        }
        else
          arm_arena = mmap(NULL, arm_arena_size, PROT_NONE,
                           MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        if (arm_arena == MAP_FAILED) die("mmap arena");
        if (fixed_arena && fixed_arena[0] == '1' &&
            (uintptr_t)arm_arena != 0x140000000ULL)
          die("EOM_FIXED_LAYOUT: arena hint not honoured");
        desired = (uint8_t *)arm_arena + 0x100000;
        if (mprotect(desired, hi - lo, PROT_READ | PROT_WRITE) != 0)
          die("mprotect load image");
        base = desired;
        /* Let the ARM64 JIT carve near pools from the arena above the image. */
        arch_set_arena_range((uint64_t)(uintptr_t)arm_arena, arm_arena_size);
        /* Cluster guest modules near the arena: the ARM64 JIT patches a
         * syscall site in each of them and needs to branch there. */
        elf_dyn_set_map_hint((uintptr_t)arm_arena + arm_arena_size + 0x1000000);
      }
    } else {
      base = mmap(desired, hi - lo, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANON, -1, 0);
    }
  }
  if (base == MAP_FAILED)
    die("mmap load image");
  if (eom_vm_register_image(base, hi - lo)) die("register guest image");
  /* EOM_PATCH_FDCHECK: replace the call to CrashOnFdOwnershipViolation in
   * ScopedFDCloseTraits::Acquire with a diagnostic brk, so the registers at
   * the check (not after the crash printer clobbered them) identify the
   * colliding descriptor and its owner. Single-threaded at this point. */
  if (getenv("EOM_PATCH_FDCHECK") && (uint64_t)(hi - lo) > 0x8ad0e68 + 4) {
    uint32_t *site = (uint32_t *)((uintptr_t)base + 0x8ad0e68);
    if (*site == 0x9400005bu) { /* bl CrashOnFdOwnershipViolation */
      size_t pg = (size_t)sysconf(_SC_PAGESIZE);
      uintptr_t page = (uintptr_t)site & ~(uintptr_t)(pg - 1);
      if (mprotect((void *)page, pg, PROT_READ | PROT_WRITE) == 0) {
        *site = 0xd4202460u; /* brk #0x123 */
        __builtin___clear_cache((char *)site, (char *)site + 4);
        mprotect((void *)page, pg, PROT_READ | PROT_EXEC);
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[FDCHECK] patched %p in %s\n", (void *)site, elf_path);
      }
    } else if (getenv("ELFONMAC_DEBUG")) {
      fprintf(stderr, "[FDCHECK] unexpected word %#x at %p\n", *site, (void *)site);
    }
  }
  int64_t bias = (int64_t)base - (int64_t)lo;
  arch_set_load_info(vmin, vmax, bias, eh.e_type == ET_DYN);
  {
    const char *nm = strrchr(elf_path, '/');
    eom_add_module((uintptr_t)base, (size_t)(hi - lo), nm ? nm + 1 : elf_path);
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[LOAD] pid=%d base=%#lx span=%#lx vmin=%#lx %s\n", (int)getpid(),
              (unsigned long)(uintptr_t)base, (unsigned long)(hi - lo), (unsigned long)vmin,
              nm ? nm + 1 : elf_path);
  }

  /* A fresh main image: drop executable ranges left by a previous image
   * (in-process exec) before adding this one's. Otherwise a static binary
   * without section headers inherits stale ranges and every svc site is
   * skipped as "not code". */
  arch_reset_exec_ranges();
  /* Secoes executaveis: usadas pelo JIT para nao confundir dados com code */
  if (eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_flags & SHF_EXECINSTR)
        arch_add_exec_range(sh.sh_addr, sh.sh_size);
    }
  }
  if (elfonmac_verbose)
    fprintf(stderr, "[+] mapped 0x%llx-0x%llx @ %p (bias=%lld)\n",
            (unsigned long long)lo, (unsigned long long)hi, base,
            (long long)bias);

  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    if (pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph)) != sizeof(ph))
      die("read load phdr");
    if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
      continue;

    void *seg = (uint8_t *)base + (ph.p_vaddr - lo);
    if (pread(fd, seg, ph.p_filesz, ph.p_offset) != (ssize_t)ph.p_filesz)
      die("read segment");
    if (ph.p_memsz > ph.p_filesz)
      memset((uint8_t *)seg + ph.p_filesz, 0, ph.p_memsz - ph.p_filesz);

  }
  /* Remove guest x18 uses before the svc sites are patched: Darwin restores
   * x18 from the thread's platform state on exception returns. */
  if (eh.e_machine == EM_AARCH64 && x18_rewrite_enabled()) {
    int rewritten = eom_x18_rewrite_image(fd, &eh, base, lo, hi);
    if (elfonmac_verbose || getenv("EOM_X18_REWRITE_DEBUG"))
      fprintf(stderr, "[+] x18 rewrite: %d instruction(s)\n", rewritten);
  }
  /* Reserve JIT pages without replacing arbitrary host mappings. MAP_FIXED
   * is used only inside the PROT_NONE arena owned by this loader. */
  if (eh.e_machine == EM_AARCH64) {
    /* Cada imagem tem a sua reserva JIT: em reentrada de exec a anterior
     * nao esta mais ao alcance dos novos sites de syscall. */
    arch_reset_jit_region();
#ifdef __aarch64__
    if (arm_prefix) {
      extern void arch_reserve_pool(uintptr_t, size_t);
      arch_reserve_pool((uintptr_t)arm_arena, arm_prefix);
      for (int g = 0; g < (nhole ? nhole : ngap); g++) {
        uint64_t a = nhole ? hole_lo[g] : gap_lo[g];
        uint64_t b = nhole ? hole_hi[g] : gap_hi[g];
        arch_reserve_pool((uintptr_t)((int64_t)a + bias), (size_t)(b - a));
      }
    }
#endif
    jit_region_external = NULL;
    jit_region_external_size = 0;
    jit_region_external_plain = 0;
    size_t span = (size_t)(hi - lo);
    jit_region_external_size = 16ULL * 1024 * 1024;
    uintptr_t image_end = (uintptr_t)base + span;
    if (arm_arena != MAP_FAILED) {
      /* The main trampoline pool occupies the first 16 MiB beyond the
       * image. Never carve a near pool out of those pages. */
      arch_set_arena_floor(image_end + jit_region_external_size);
      uintptr_t arena_end = (uintptr_t)arm_arena + arm_arena_size;
      /* The arena is not part of the guest VM registry, so a guest MAP_FIXED
       * can land inside it. Never release or re-protect pages the guest owns:
       * a raw munmap here would leave the registry claiming a mapping that
       * no longer exists. */
      int guest_owned = eom_vm_overlaps_registered_except(
          image_end, image_end + jit_region_external_size, 0, 0);
      if (!guest_owned && image_end <= arena_end &&
          jit_region_external_size <= arena_end - image_end) {
        /* MAP_JIT cannot be combined with MAP_FIXED (EINVAL). The arena is
         * this loader's own PROT_NONE reservation, so release the range and
         * re-map it as MAP_JIT with the address as a hint. MAP_JIT matters:
         * it lets W^X toggling be per-thread, while the mprotect fallback is
         * process-wide and races with threads executing trampolines. */
        int released = munmap((void *)image_end, jit_region_external_size) == 0;
        void *j = MAP_FAILED;
        if (released)
          j = mmap((void *)image_end, jit_region_external_size,
                   PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        if (j == (void *)image_end)
          jit_region_external = j;
        else {
          if (j != MAP_FAILED)
            munmap(j, jit_region_external_size);
          if (released)
            (void)mmap((void *)image_end, jit_region_external_size, PROT_NONE,
                       MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
          if (mprotect((void *)image_end, jit_region_external_size,
                       PROT_READ | PROT_WRITE) == 0 &&
              mprotect((void *)image_end, page_size, PROT_READ | PROT_EXEC) == 0) {
            jit_region_external = (void *)image_end;
            jit_region_external_plain = 1;
          }
        }
      }
    } else {
      arch_set_arena_range(0, 0);
      arch_set_arena_floor(0);
    }
    for (int t = 0; t < 32 && !jit_region_external; t++) {
      uintptr_t hint = image_end + page_size + (uintptr_t)t * 0x400000;
      void *j = mmap((void *)hint, jit_region_external_size,
                     PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
      int plain = 0;
      if (j == MAP_FAILED) {
        j = mmap((void *)hint, jit_region_external_size,
                 PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (j != MAP_FAILED && mprotect(j, page_size, PROT_READ | PROT_EXEC)) {
          munmap(j, jit_region_external_size);
          j = MAP_FAILED;
        }
        plain = 1;
      }
      if (j == MAP_FAILED) continue;
      uintptr_t addr = (uintptr_t)j;
      uintptr_t dist = addr > image_end ? addr - image_end : image_end - addr;
      if (dist < 0x6000000) {
        jit_region_external = j;
        jit_region_external_plain = plain;
      } else
        munmap(j, jit_region_external_size);
    }
    if (!jit_region_external && elfonmac_verbose)
      fprintf(stderr, "[!] near JIT reservation unavailable; retry at patch sites\n");
    if (elfonmac_verbose)
      fprintf(stderr, "[+] JIT trampolines @ %p\n", jit_region_external);
  }

  /* ------------------------------------------------------------------
   * Interprete dinamico (PT_INTERP): ld-linux do rootfs.
   * O kernel Linux mapeia o interprete e entra na entrada DELE, passando
   * AT_PHDR/AT_BASE/AT_ENTRY do executavel principal via auxv.
   * ------------------------------------------------------------------ */
  const char *interp_path = NULL;
  char interp_name[1024];
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    if (pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph)) != sizeof(ph))
      die("read interp phdr");
    if (ph.p_type != PT_INTERP)
      continue;
    if (interp_path || ph.p_filesz < 2 || ph.p_filesz > sizeof(interp_name) ||
        !elf_range_ok(ph.p_offset, ph.p_filesz, elf_size) ||
        pread(fd, interp_name, ph.p_filesz, ph.p_offset) != (ssize_t)ph.p_filesz ||
        interp_name[ph.p_filesz - 1] != '\0' || interp_name[0] != '/') {
      fprintf(stderr, "[-] invalid ELF interpreter path\n");
      close(fd);
      return 1;
    }
    interp_path = interp_name;
  }
  int use_libc_stub = eom_libc_missing(fd, &eh, interp_path, g_guest_elf ? g_guest_elf : elf_path);
  int has_interp = 0;
  void *interp_base = NULL;
  int64_t interp_bias = 0;
  uint64_t interp_entry = 0;
  if (interp_path && !use_libc_stub &&
      (eh.e_machine == EM_AARCH64 || eh.e_machine == EM_X86_64)) {
    char ipath[EOM_PATH_CAP];
    const char *root = (g_chroot_dir && g_chroot_dir[0]) ? g_chroot_dir : "";
    const char *interp_host = map_guest_path(interp_path, ipath, sizeof(ipath));
    int ifd = interp_host ? open(interp_host, O_RDONLY) : -1;
    if (ifd < 0) {
      /* Mesmo loader em outro diretorio padrao (multiarch, /usr/lib, ou o
       * diretorio de shims do convidado). Nunca troca glibc por musl. */
      static const char *loader_dirs[] = {
          "/lib", "/lib64", "/usr/lib", "/usr/lib64",
          "/lib/aarch64-linux-gnu", "/usr/lib/aarch64-linux-gnu",
          "/lib64/aarch64-linux-gnu"};
      const char *want = strrchr(interp_path, '/');
      want = want ? want + 1 : interp_path;
      const char *libdir = getenv("ELFONMAC_LIB_PATH");
      char cand[1024];
      for (size_t d = 0;
           ifd < 0 && d < sizeof(loader_dirs) / sizeof(loader_dirs[0]); d++) {
        if (snprintf(cand, sizeof(cand), "%s%s/%s", root, loader_dirs[d],
                     want) >= (int)sizeof(cand))
          continue;
        ifd = open(cand, O_RDONLY);
        if (ifd >= 0) {
          snprintf(ipath, sizeof(ipath), "%s", cand);
          if (elfonmac_verbose)
            fprintf(stderr, "[+] interp fallback %s -> %s\n", interp_path,
                    ipath);
        }
      }
      if (ifd < 0 && libdir && *libdir) {
        if (snprintf(cand, sizeof(cand), "%s/%s", libdir, want) <
            (int)sizeof(cand)) {
          ifd = open(cand, O_RDONLY);
          if (ifd >= 0) {
            snprintf(ipath, sizeof(ipath), "%s", cand);
            if (elfonmac_verbose)
              fprintf(stderr, "[+] interp fallback %s -> %s\n", interp_path,
                      ipath);
          }
        }
      }
    }
    if (ifd < 0) {
      int err = errno;
      fprintf(stderr, "[-] ELF interpreter '%s' not found (looked for %s)\n",
              interp_path, ipath);
      if (root[0] && strstr(interp_path, "ld-linux")) {
        char alt[1024];
        if (snprintf(alt, sizeof(alt), "%s/lib/ld-musl-aarch64.so.1", root) <
                (int)sizeof(alt) &&
            access(alt, R_OK) == 0)
          fprintf(stderr,
                  "[-] rootfs has the musl loader /lib/ld-musl-aarch64.so.1: "
                  "this binary is glibc-linked; use a glibc rootfs (or a "
                  "musl build of the program)\n");
      }
      if (!root[0])
        fprintf(stderr,
                "[-] no rootfs configured: pass --root <linux rootfs> or put "
                "the loader in ELFONMAC_LIB_PATH\n");
      fprintf(stderr, "[-] %s: %s\n", ipath, strerror(err));
      return 1;
    }
    Elf64_Ehdr ieh;
    uint64_t interp_size;
    if (elf_file_size(ifd, &interp_size) != 0 ||
        pread(ifd, &ieh, sizeof(ieh), 0) != sizeof(ieh) ||
        !elf_header_ok(&ieh, interp_size) || ieh.e_machine != eh.e_machine ||
        ieh.e_type != ET_DYN) {
      fprintf(stderr, "[-] invalid ELF interpreter header\n");
      close(ifd);
      return 1;
    }
    size_t phsize = ieh.e_phnum * sizeof(Elf64_Phdr);
    Elf64_Phdr *iph = malloc(phsize);
    if (!iph || pread(ifd, iph, phsize, ieh.e_phoff) != (ssize_t)phsize) {
      fprintf(stderr, "[-] cannot read ELF interpreter program headers\n");
      free(iph);
      close(ifd);
      return 1;
    }
    uint64_t ivmin = UINT64_MAX, ivmax = 0;
    for (int i = 0; i < ieh.e_phnum; i++) {
      if (iph[i].p_type != PT_LOAD)
        continue;
      if (!elf_load_segment_ok(&iph[i], interp_size)) {
        fprintf(stderr, "[-] invalid interpreter load segment %d\n", i);
        free(iph);
        close(ifd);
        return 1;
      }
      if (!iph[i].p_memsz)
        continue;
      if (iph[i].p_vaddr < ivmin) ivmin = iph[i].p_vaddr;
      if (iph[i].p_vaddr + iph[i].p_memsz > ivmax)
        ivmax = iph[i].p_vaddr + iph[i].p_memsz;
    }
    if (ivmin == UINT64_MAX || align_up(ivmax) <= align_down(ivmin)) {
      fprintf(stderr, "[-] invalid ELF interpreter image span\n");
      free(iph);
      close(ifd);
      return 1;
    }
    uint64_t ilo = align_down(ivmin);
    uint64_t ispan = align_up(ivmax) - ilo;
    if (ispan > EOM_VM_MAX_IMAGE) {
      fprintf(stderr, "[-] interpreter image exceeds memory limit\n");
      free(iph); close(ifd); close(fd); return 1;
    }
    if (!elf_metadata_ok(ifd, &ieh, interp_size, ilo, ilo + ispan)) {
      fprintf(stderr, "[-] invalid ELF interpreter metadata\n");
      free(iph); close(ifd); close(fd); return 1;
    }
    /* The old fixed 64 MiB offset could overwrite the image or JIT.
     * Prefer unused pages in our arena; otherwise request a non-fixed hint. */
    uintptr_t iwant = (uintptr_t)base + 0x4000000;
    uintptr_t image_end = (uintptr_t)base + (hi - lo);
    uintptr_t jit_start = (uintptr_t)jit_region_external;
    uintptr_t jit_end = jit_start + jit_region_external_size;
    if (iwant < image_end) iwant = image_end;
    void *ib = MAP_FAILED;
    if (arm_arena != MAP_FAILED) {
      uintptr_t arena_end = (uintptr_t)arm_arena + arm_arena_size;
      if (jit_start >= (uintptr_t)arm_arena && jit_start < arena_end &&
          iwant < jit_end)
        iwant = jit_end;
      if (iwant <= arena_end && ispan <= arena_end - iwant &&
          mprotect((void *)iwant, ispan, PROT_READ | PROT_WRITE) == 0)
        ib = (void *)iwant;
    }
    if (ib == MAP_FAILED)
      ib = mmap((void *)iwant, ispan, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANON, -1, 0);
    if (ib == MAP_FAILED)
      die("mmap interp");
#ifdef __aarch64__
    if (arm_arena != MAP_FAILED) {
      uintptr_t end = (uintptr_t)arm_arena + arm_arena_size;
      size_t bytes = 16*1024*1024;
      for (unsigned i=0; i<2; i++) {
        uintptr_t pool = end - bytes - i*80ULL*1024*1024;
        if (image_end <= pool && (jit_end <= pool || jit_start >= pool+bytes) &&
            ((uintptr_t)ib + ispan <= pool || (uintptr_t)ib >= pool+bytes)) {
          extern void arch_reserve_pool(uintptr_t, size_t);
          arch_reserve_pool(pool, bytes);
        }
      }
    }
#endif
    if (eom_vm_register_image(ib, ispan)) die("register interpreter image");
    for (int i = 0; i < ieh.e_phnum; i++) {
      if (iph[i].p_type != PT_LOAD || !iph[i].p_memsz)
        continue;
      uint8_t *seg = (uint8_t *)ib + (iph[i].p_vaddr - ilo);
      if (pread(ifd, seg, iph[i].p_filesz, iph[i].p_offset) !=
          (ssize_t)iph[i].p_filesz)
        die("read interp segment");
      if (iph[i].p_memsz > iph[i].p_filesz)
        memset(seg + iph[i].p_filesz, 0, iph[i].p_memsz - iph[i].p_filesz);
    }
    /* so codigo real: secoes SHF_EXECINSTR do interprete */
    arch_reset_exec_ranges();
    if (ieh.e_shoff && ieh.e_shentsize == sizeof(Elf64_Shdr)) {
      for (int i = 0; i < ieh.e_shnum; i++) {
        Elf64_Shdr ish;
        if (pread(ifd, &ish, sizeof(ish),
                  ieh.e_shoff + (off_t)i * sizeof(ish)) != sizeof(ish))
          break;
        if (ish.sh_flags & SHF_EXECINSTR)
          arch_add_exec_range(ish.sh_addr, ish.sh_size);
      }
    }
#if defined(__x86_64__)
    /* The interpreter is a separate image: rescan it so `%fs:` sites in
     * the guest loader are patched too (the main image was patched above). */
    arch_reset_isa_lists();
    eom_auto_instruction_lists(ipath, ilo, ilo + ispan, 0);
#endif
    /* Compat: o resolver de simbolos da musl mantem o nome em x18, mas o
     * Darwin reserva x18 (o kernel o zera na entrega de sinais). Troca os
     * usos pelo slot livre [sp,#0x38], somente na assinatura exata. */
    if (ilo == 0 && ispan > 0x6a800) {
      uint32_t *code = (uint32_t *)ib;
      if (code[0x6a708 / 4] == 0xaa0103f2 &&
          code[0x6a768 / 4] == 0xaa1203e0 &&
          code[0x6a794 / 4] == 0xaa1203e0 &&
          code[0x6a7fc / 4] == 0xaa1203e3) {
        code[0x6a708 / 4] = 0xf9001fe1; /* str x1, [sp,#0x38] */
        code[0x6a768 / 4] = 0xf9401fe0; /* ldr x0, [sp,#0x38] */
        code[0x6a794 / 4] = 0xf9401fe0;
        code[0x6a7fc / 4] = 0xf9401fe3; /* ldr x3, [sp,#0x38] */
        __builtin___clear_cache((char *)&code[0x6a708 / 4],
                                (char *)&code[0x6a800 / 4]);
      }
    }
    /* General x18 elimination for the interpreter image (the guest libc
     * carries most of the code that must not depend on x18). */
    if (x18_rewrite_enabled()) {
      int rewritten = eom_x18_rewrite_image(ifd, &ieh, ib, ilo, ilo + ispan);
      if (elfonmac_verbose || getenv("EOM_X18_REWRITE_DEBUG"))
        fprintf(stderr, "[+] x18 rewrite (interp): %d instruction(s)\n",
                rewritten);
    }
    /* Dedicated trampoline area adjacent to the interpreter image: every
     * svc site stays inside branch range, so no near pool is needed. The
     * pages are RWX because MAP_JIT enforces W^X through the per-thread
     * toggle, not through PROT flags. */
    uintptr_t itramp = 0;
    if (arm_arena != MAP_FAILED) {
      const size_t itramp_size = 4ULL << 20;
      uintptr_t cand = (uintptr_t)align_up((uint64_t)((uintptr_t)ib + ispan));
      uintptr_t arena_end = (uintptr_t)arm_arena + arm_arena_size;
      if (cand + itramp_size <= arena_end &&
          mprotect((void *)cand, itramp_size,
                   PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        itramp = cand;
#if defined(__aarch64__) || defined(__arm64__)
        arch_set_module_jit((void *)cand, itramp_size);
#endif
        if (elfonmac_verbose)
          fprintf(stderr, "[+] interp trampoline area @ %p\n", (void *)cand);
      }
      if ((uintptr_t)ib >= (uintptr_t)arm_arena && (uintptr_t)ib < arena_end)
        arch_set_arena_floor(cand + (itramp ? itramp_size : 0));
    }
    /* patch dos svc do interprete e protecoes por segmento */
    for (int i = 0; i < ieh.e_phnum; i++) {
      if (iph[i].p_type != PT_LOAD || !iph[i].p_memsz)
        continue;
      uint8_t *seg = (uint8_t *)ib + (iph[i].p_vaddr - ilo);
      if (iph[i].p_flags & PF_X) {
#if defined(__aarch64__) || defined(__arm64__)
        arch_patch_module_sections(seg, iph[i].p_vaddr, iph[i].p_memsz);
#else
        arch_patch_module(seg, iph[i].p_vaddr, iph[i].p_memsz);
#endif
      }
      int prot = 0;
      if (iph[i].p_flags & PF_R) prot |= PROT_READ;
      if (iph[i].p_flags & PF_W) prot |= PROT_WRITE;
      if (iph[i].p_flags & PF_X) prot |= PROT_EXEC;
      uint64_t ms = align_down((uint64_t)seg);
      uint64_t me = align_up((uint64_t)seg + iph[i].p_memsz);
      if (eom_vm_protect((void *)ms, me - ms, prot) < 0)
        die("mprotect interp");
    }
#if defined(__aarch64__) || defined(__arm64__)
    if (itramp)
      arch_set_module_jit(NULL, 0);
#else
    (void)itramp;
#endif
    arch_reset_exec_ranges();
    free(iph);
    if (getenv("ELFONMAC_FIXDBG")) {
      uint32_t *gh = (uint32_t *)((uint8_t *)ib + 0x1f0);
      fprintf(stderr, "[FIX] ld.so gnu.hash @%p: %08x %08x %08x %08x (ib=%p)\n",
              (void *)gh, gh[0], gh[1], gh[2], gh[3], ib);
    }
    interp_base = ib;
    eom_add_module((uintptr_t)ib, ispan, "ld-linux");
    interp_bias = (int64_t)ib - (int64_t)ilo;
    interp_entry = (uint64_t)ib + (ieh.e_entry - ilo);
    has_interp = 1;
#if defined(__x86_64__)
    /* Diagnostic: trap one musl relocation store and log the value it writes
     * to a chosen guest slot (EOM_TRACE_GOT=<guest vaddr>). */
    if (getenv("EOM_TRACE_GOT")) {
      extern void eom_x86_trace_got(uintptr_t site, uintptr_t slot);
      uint64_t sv = strtoull(getenv("EOM_TRACE_GOT"), NULL, 0);
      if (sv >= lo && sv < hi)
        eom_x86_trace_got((uintptr_t)ib + 0x3a094,
                          (uintptr_t)base + (sv - lo));
    }
    if (getenv("EOM_TRACE_R12")) {
      extern void eom_x86_debug_trap(uintptr_t site, int id, int mode);
      eom_x86_debug_trap((uintptr_t)ib + 0x3babb, 0, 0);
      eom_x86_debug_trap((uintptr_t)ib + 0x3baea, 1, 0);
      eom_x86_debug_trap((uintptr_t)ib + 0x3bb10, 2, 0);
      eom_x86_debug_trap((uintptr_t)ib + 0x3bb31, 3, 0);
    }
    if (getenv("EOM_TRACE_LONGOPTS")) {
      extern void eom_x86_debug_trap(uintptr_t site, int id, int mode);
      eom_x86_debug_trap((uintptr_t)ib + 0x56764, 0, 1); /* getopt_long */
    }
#endif
    g_prefer_low_mmap = 1; /* bibliotecas junto da imagem para o JIT */
    if (elfonmac_verbose)
      fprintf(stderr,
              "[+] interp %s @ %p entry=0x%llx lo=%#llx span=%#llx bias=%lld\n",
              interp_path, ib, (unsigned long long)interp_entry,
              (unsigned long long)ilo, (unsigned long long)ispan,
              (long long)interp_bias);
  }

  /*
   * ET_EXEC nao tem relocacoes: ponteiros para dados/code ficam com os
   * enderecos virtuais originais. Aplicamos o bias a todo qword que aponta
   * para dentro da imagem (segmentos gravaveis).
   */
  if (getenv("ELFONMAC_FIXDBG") && eh.e_type == ET_EXEC) {
    uint32_t *gh = (uint32_t *)((uint8_t *)base + 0x2d0);
    fprintf(stderr, "[FIX] gnu.hash mem: %08x %08x %08x %08x\n", gh[0], gh[1],
            gh[2], gh[3]);
  }
  size_t fixed_up = 0;
  /* Simbolos definidos do .dynsym (para o scan saber quais qwords em
   * secoes gravaveis sao ponteiros de verdade, sem tocar em dados
   * empacotados que apenas parecem enderecos). */
  uint64_t *sym_vas = NULL;
  size_t n_sym_vas = 0;
  uint64_t *obj8_vas = NULL;
  size_t n_obj8_vas = 0;
  uint64_t *obj_va = NULL, *obj_sz = NULL;
  size_t n_obj = 0;
  uint64_t nobits_va[64], nobits_sz[64];
  size_t n_nobits = 0;
  uint64_t *sym_tab_val = NULL; /* per-index defined sym VA (0=undef) */
  size_t n_sym_tab = 0;
  uint64_t *reloc_slots = NULL; /* r_offsets cobertos por DT_RELA */
  size_t n_reloc_slots = 0;
  if (has_interp && eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_type != SHT_DYNSYM)
        continue;
      size_t cnt = sh.sh_size / sizeof(Elf64_Sym);
      sym_vas = malloc(cnt * sizeof(uint64_t));
      obj8_vas = malloc(cnt * sizeof(uint64_t));
      obj_va = malloc(cnt * sizeof(uint64_t));
      obj_sz = malloc(cnt * sizeof(uint64_t));
      if (!sym_vas || !obj8_vas || !obj_va || !obj_sz)
        break;
      sym_tab_val = calloc(cnt, sizeof(uint64_t));
      n_sym_tab = cnt;
      if (getenv("EOM_DEBUG_SYMS"))
        fprintf(stderr,
                "[SYMS] cnt=%zu sym_vas=%p obj8=%p obj=%p sz=%p pid=%d\n", cnt,
                (void *)sym_vas, (void *)obj8_vas, (void *)obj_va,
                (void *)obj_sz, getpid());
      for (size_t j = 0; j < cnt; j++) {
        Elf64_Sym sym;
        if (pread(fd, &sym, sizeof(sym), sh.sh_offset + j * sizeof(sym)) !=
            sizeof(sym))
          continue;
        if (sym.st_shndx == SHN_UNDEF || !sym.st_value)
          continue;
        if (sym_tab_val)
          sym_tab_val[j] = sym.st_value;
        sym_vas[n_sym_vas++] = sym.st_value;
        unsigned char type = ELF64_ST_TYPE(sym.st_info);
        if (type == STT_OBJECT) {
          if (sym.st_size == 8)
            obj8_vas[n_obj8_vas++] = sym.st_value;
          if (sym.st_size > 8) {
            if (n_obj >= cnt || (uintptr_t)obj_va < 0x10000 ||
                (uintptr_t)obj_sz < 0x10000) {
              fprintf(stderr,
                      "[SYMS] reject cnt=%zu n_obj=%zu va=%p sz=%p val=%#llx\n",
                      cnt, n_obj, (void *)obj_va, (void *)obj_sz,
                      (unsigned long long)sym.st_value);
              break;
            }
            obj_va[n_obj] = sym.st_value;
            obj_sz[n_obj] = sym.st_size;
            n_obj++;
          }
        }
      }
      break;
    }
    for (int i = 0; i < eh.e_shnum && n_nobits < 64; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_type == SHT_NOBITS && (sh.sh_flags & SHF_ALLOC) && sh.sh_size) {
        nobits_va[n_nobits] = sh.sh_addr;
        nobits_sz[n_nobits] = sh.sh_size;
        n_nobits++;
      }
    }
    /* Aplica as relocacoes do proprio binario (ABS64/RELATIVE definidos):
     * o ld.so as refara depois por cima, mas registrar os r_offsets
     * permite ao scan nao biasar duas vezes slots ja cobertos. */
    {
      uint64_t rela_va = 0, relasz = 0, jmprel_va = 0, pltrelsz = 0;
      for (int i = 0; i < eh.e_phnum; i++) {
        Elf64_Phdr ph;
        if (pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph)) != sizeof(ph))
          continue;
        if (ph.p_type != PT_DYNAMIC)
          continue;
        for (uint64_t off = 0; off + 16 <= ph.p_filesz; off += 16) {
          Elf64_Dyn dyn;
          if (pread(fd, &dyn, sizeof(dyn), ph.p_offset + off) != sizeof(dyn))
            break;
          if (dyn.d_tag == DT_RELA) rela_va = dyn.d_un.d_ptr;
          else if (dyn.d_tag == DT_RELASZ) relasz = dyn.d_un.d_val;
          else if (dyn.d_tag == DT_JMPREL) jmprel_va = dyn.d_un.d_ptr;
          else if (dyn.d_tag == DT_PLTRELSZ) pltrelsz = dyn.d_un.d_val;
          if (dyn.d_tag == DT_NULL) break;
        }
        break;
      }
      if ((rela_va && relasz) || (jmprel_va && pltrelsz)) {
        /* VA -> offset no ficheiro via PT_LOAD */
        int64_t rela_off = -1, plt_off = -1;
        for (int i = 0; i < eh.e_phnum; i++) {
          Elf64_Phdr ph;
          if (pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph)) != sizeof(ph))
            continue;
          if (ph.p_type != PT_LOAD)
            continue;
          if (rela_va >= ph.p_vaddr && rela_va < ph.p_vaddr + ph.p_filesz)
            rela_off = (int64_t)(ph.p_offset + (rela_va - ph.p_vaddr));
          if (jmprel_va >= ph.p_vaddr && jmprel_va < ph.p_vaddr + ph.p_filesz)
            plt_off = (int64_t)(ph.p_offset + (jmprel_va - ph.p_vaddr));
        }
        if (rela_off >= 0 || plt_off >= 0) {
          size_t nrel = rela_off >= 0 ? relasz / sizeof(Elf64_Rela) : 0;
          /* JUMP_SLOTs do .rela.plt: o ld.so faz *slot += l_addr no lazy
           * binding, por isso o scan nao pode biasar estes slots antes. */
          size_t nplt = plt_off >= 0 ? pltrelsz / sizeof(Elf64_Rela) : 0;
          reloc_slots = malloc((nrel + nplt) * sizeof(uint64_t));
          if (reloc_slots) {
            size_t applied = 0;
            for (size_t j = 0; j < nrel; j++) {
              Elf64_Rela rel;
              if (pread(fd, &rel, sizeof(rel), rela_off + j * sizeof(rel)) !=
                  sizeof(rel))
                break;
              reloc_slots[n_reloc_slots++] = rel.r_offset;
              uint32_t type = (uint32_t)rel.r_info;
              uint64_t *slot = (uint64_t *)((uint8_t *)base + (rel.r_offset - lo));
              if (rel.r_offset < lo || !elf_range_ok(rel.r_offset-lo,8,hi-lo))
                continue;
              if (type == 1027) { /* R_AARCH64_RELATIVE */
                *slot = (uint64_t)bias + (uint64_t)rel.r_addend;
                applied++;
              } else if (type == 1024) { /* R_AARCH64_ABS64 */
                uint64_t si = rel.r_info >> 32;
                if (si < n_sym_tab && sym_tab_val && sym_tab_val[si]) {
                  *slot = (uint64_t)bias + sym_tab_val[si] +
                          (uint64_t)rel.r_addend;
                  applied++;
                }
              }
            }
            for (size_t j = 0; j < nplt; j++) {
              Elf64_Rela rel;
              if (pread(fd, &rel, sizeof(rel), plt_off + j * sizeof(rel)) !=
                  sizeof(rel))
                break;
              reloc_slots[n_reloc_slots++] = rel.r_offset;
            }
            /* ordena para busca binaria no scan (insercao, n pequeno) */
            for (size_t a = 1; a < n_reloc_slots; a++) {
              uint64_t key = reloc_slots[a];
              size_t b = a;
              while (b > 0 && reloc_slots[b - 1] > key) {
                reloc_slots[b] = reloc_slots[b - 1];
                b--;
              }
              reloc_slots[b] = key;
            }
            if (getenv("ELFONMAC_FIXDBG"))
              fprintf(stderr, "[FIX] DT_RELA applied=%zu slots=%zu (plt=%zu)\n",
                      applied, n_reloc_slots, nplt);
          }
        }
      }
    }
    if (getenv("ELFONMAC_FIXDBG"))
      fprintf(stderr, "[FIX] dynsym defined=%zu obj8=%zu objs=%zu nobits=%zu\n", n_sym_vas,
              n_obj8_vas, n_obj, n_nobits);
  }
  /* O patch do interprete esvaziou os intervalos executaveis (reset em
   * 982): recoloca os do executavel principal antes do scan, senao
   * arch_is_exec_addr() aceita qualquer valor e o scan corrompe qwords
   * de dados que apenas parecem enderecos de codigo. */
  if (has_interp && eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_flags & SHF_EXECINSTR)
        arch_add_exec_range(sh.sh_addr, sh.sh_size);
    }
  }
  /* Slots referenciados pelo codigo (adrp+ldr e adrp+add+ldr nas secoes
   * executaveis): evidencia de uso real como ponteiro, sem depender de
   * heuristicas de valor. */
  uint64_t *ref_slots = NULL;
  size_t n_ref_slots = 0, cap_ref_slots = 0;
  /* Regioes de dados acessadas por cargas estreitas indexadas (ldrh/ldrsh/
   * ldrsw). Tabelas de saltos guardam deslocamentos de 16/32 bits, nao
   * ponteiros: um qword com duas entradas pode parecer um endereco da
   * imagem e ser biasado por engano. */
  uint64_t *narrow_tables = NULL;
  size_t n_narrow_tables = 0, cap_narrow_tables = 0;
  size_t narrow_skipped = 0;
#define EOM_NARROW_INDEXED(ins)                                      \
  ((((ins) & 0xFFE00000u) == 0x78600000u) /* ldrh  reg */            \
   || (((ins) & 0xFFE00000u) == 0x78A00000u) /* ldrsh reg */         \
   || (((ins) & 0xFFE00000u) == 0xB8A00000u)) /* ldrsw reg */
  if (has_interp && eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (!(sh.sh_flags & SHF_EXECINSTR) || sh.sh_size < 8)
        continue;
      const uint32_t *code =
          (const uint32_t *)((uint8_t *)base + (sh.sh_addr - lo));
      size_t nins = sh.sh_size / 4;
      for (size_t k = 0; k + 1 < nins; k++) {
        uint32_t ins = code[k];
        if ((ins & 0x9F000000u) != 0x90000000u)
          continue; /* nao ADRP */
        uint64_t va = sh.sh_addr + k * 4;
        int64_t imm21 = (int64_t)(((ins >> 5) & 0x7FFFFu) << 2) |
                        ((ins >> 29) & 3u);
        if (imm21 & (1 << 20))
          imm21 -= (1 << 21);
        uint64_t page = (va & ~0xfffULL) + (uint64_t)(imm21 * 4096);
        unsigned rd = ins & 31;
        for (size_t j = k + 1; j < nins && j <= k + 6; j++) {
          uint32_t n2 = code[j];
          uint64_t slot = 0;
          int have = 0;
          if (EOM_NARROW_INDEXED(n2) && ((n2 >> 5) & 31) == rd && j == k + 1) {
            int has_br = 0;
            for (size_t z = j + 1; z < nins && z <= j + 4; z++)
              if ((code[z] & 0xFFFFFC1Fu) == 0xD61F0000u) {
                has_br = 1;
                break;
              }
            size_t span = has_br ? eom_jump_table_span(code, k, n2) : 0;
            if (span)
              eom_note_narrow(&narrow_tables, &n_narrow_tables,
                              &cap_narrow_tables, page, span);
          }
          if ((n2 & 0xFFC00000u) == 0xF9400000u && ((n2 >> 5) & 31) == rd) {
            slot = page + (uint64_t)((n2 >> 10) & 0xFFF) * 8; /* ldr direto */
            have = 1;
          } else if ((n2 & 0xFF800000u) == 0x91000000u &&
                     ((n2 >> 5) & 31) == rd) {
            unsigned rd2 = n2 & 31;
            uint64_t imm12 = (n2 >> 10) & 0xFFF;
            if ((n2 >> 22) & 1)
              imm12 <<= 12;
            uint64_t tgt = page + imm12;
            for (size_t m = j + 1; m < nins && m <= j + 6; m++) {
              uint32_t n3 = code[m];
              if (EOM_NARROW_INDEXED(n3) && ((n3 >> 5) & 31) == rd2) {
                /* So trate como tabela de saltos se o valor lido virar
                 * alvo de um salto indireto logo em seguida (idioma
                 * adr/add sbfm/br). */
                int has_br = 0;
                for (size_t z = m + 1; z < nins && z <= m + 4; z++)
                  if ((code[z] & 0xFFFFFC1Fu) == 0xD61F0000u) {
                    has_br = 1;
                    break;
                  }
                size_t span =
                    has_br ? eom_jump_table_span(code, k, n3) : 0;
                if (span)
                  eom_note_narrow(&narrow_tables, &n_narrow_tables,
                                  &cap_narrow_tables, tgt, span);
                if (span && getenv("ELFONMAC_FIXDBG"))
                  fprintf(stderr,
                          "[FIX] narrow-mark base=%#llx span=%#zx code=%#llx\n",
                          (unsigned long long)tgt, span,
                          (unsigned long long)va);
              }
              if ((n3 & 0xFFC00000u) == 0xF9400000u &&
                  ((n3 >> 5) & 31) == rd2) {
                slot = tgt + (uint64_t)((n3 >> 10) & 0xFFF) * 8;
                have = 1;
                break;
              }
            }
          }
          if (!have)
            continue;
          if (slot < vmin || slot >= vmax)
            continue;
          if (n_ref_slots == cap_ref_slots) {
            if (cap_ref_slots >= EOM_METADATA_MAX / sizeof(uint64_t)) break;
            size_t next = cap_ref_slots ? cap_ref_slots * 2 : 4096;
            uint64_t *grown = realloc(ref_slots, next * sizeof(uint64_t));
            if (!grown) break;
            ref_slots = grown;
            cap_ref_slots = next;
          }
          ref_slots[n_ref_slots++] = slot;
          break;
        }
      }
    }
    if (ref_slots && n_ref_slots > 1)
      qsort(ref_slots, n_ref_slots, sizeof(uint64_t), eom_cmp_u64);
    if (getenv("ELFONMAC_FIXDBG"))
      fprintf(stderr, "[FIX] referenced slots=%zu\n", n_ref_slots);
  }
  /* ET_EXEC nao e relocalizavel pelo ld.so: com bias forcado (macOS exige
   * enderecos altos), corrigimos os ponteiros absolutos. Secoes que o
   * proprio ld.so interpreta como vaddrs (.dynamic, tabelas dyn) ficam
   * intactas. Para ET_DYN com interprete, o ld.so faz tudo. */
  /* O scan so faz sentido para ET_EXEC: binarios ET_DYN sao relocados
   * pelo proprio ld.so (inclusive quando ele e o programa principal,
   * caso em que varrer .dynamic corromperia os d_tag). ET_EXEC nao tem
   * relocacoes RELATIVE para os ponteiros absolutos, entao o scan e a
   * unica correcao possivel (com ou sem interprete). */
  int do_fixup = (eh.e_type == ET_EXEC &&
                  !getenv("EOM_NO_ETEXEC_FIXUP"));
  if (do_fixup && eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    /* intervalos executaveis (para nao tocar em dados que parecem
     * ponteiros quando ha interprete) */
    struct { uint64_t a, s; } exr[64];
    int nexr = 0;
    for (int i = 0; i < eh.e_shnum && nexr < 64; i++) {
      Elf64_Shdr xs;
      if (pread(fd, &xs, sizeof(xs), eh.e_shoff + i * sizeof(xs)) != sizeof(xs))
        continue;
      if (xs.sh_flags & SHF_EXECINSTR) {
        exr[nexr].a = xs.sh_addr;
        exr[nexr].s = xs.sh_size;
        nexr++;
      }
    }
    /* Intervalos gravaveis da imagem: alvos plausiveis de ponteiros
     * absolutos guardados em .data (tabelas de specs, vtables estaticas). */
    struct { uint64_t a, s; } wrr[8];
    int nwrr = 0;
    for (int i = 0; i < eh.e_phnum && nwrr < 8; i++) {
      Elf64_Phdr wp;
      if (pread(fd, &wp, sizeof(wp), eh.e_phoff + i * sizeof(wp)) != sizeof(wp))
        continue;
      if (wp.p_type == PT_LOAD && (wp.p_flags & PF_W)) {
        wrr[nwrr].a = wp.p_vaddr;
        wrr[nwrr].s = wp.p_memsz;
        nwrr++;
      }
    }
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (!(sh.sh_flags & SHF_ALLOC) || (sh.sh_flags & SHF_EXECINSTR) ||
          sh.sh_size < 8)
        continue;
      /* so secoes de dados: nunca .interp/.dynamic/.hash/.dynsym... */
      char name[64] = {0};
      /* e_shstrndx pode vir como SHN_XINDEX (0xffff): o indice real
       * esta em sh_link da secao 0. */
      unsigned shstrndx = eh.e_shstrndx;
      if (shstrndx == 0xffff && eh.e_shnum > 0) {
        Elf64_Shdr s0;
        pread(fd, &s0, sizeof(s0), eh.e_shoff);
        shstrndx = s0.sh_link;
      }
      if (shstrndx < eh.e_shnum) {
        Elf64_Shdr strsh;
        pread(fd, &strsh, sizeof(strsh),
              eh.e_shoff + shstrndx * sizeof(strsh));
        pread(fd, name, sizeof(name) - 1, strsh.sh_offset + sh.sh_name);
      }
      int writable = (sh.sh_flags & SHF_WRITE) != 0;
      /* ld.so of the guest relocates the main image with l_addr = bias, so
       * R_AARCH64_RELATIVE writes bias + addend. Biasing the addend here
       * would apply the bias twice. */
      if (has_interp && !strcmp(name, ".rela.dyn"))
        continue;
      int is_data = writable || !strncmp(name, ".rodata", 7) ||
                    !strncmp(name, ".data.rel.ro", 12);
      if (!is_data)
        continue;
      if (has_interp &&
          (!strncmp(name, ".dynamic", 8) || !strncmp(name, ".dyn", 4) ||
           !strncmp(name, ".hash", 5) || !strncmp(name, ".gnu", 4) ||
           !strncmp(name, ".rel", 4) || !strncmp(name, ".eh_frame", 9)))
        continue;
      /* .got NAO e excluido: para ET_EXEC com bias forcado, slots GOT que
       * apontam para dados do proprio binario (sem relocacao) contem VAs
       * absolutos que so o nosso scan corrige; slots geridos pelo ld.so
       * via relocacoes sao sobrescritos depois, sem dano. */
      uint8_t *seg = (uint8_t *)base + (sh.sh_addr - lo);
      /* Coleta os qwords de .rodata que apontam para a imagem: sao os
       * candidatos a ponteiro absoluto nao rebaseado que a recuperacao
       * em runtime pode corrigir com mprotect temporario. */
      if (!writable && !strncmp(name, ".rodata", 7)) {
        static size_t cap;
        for (size_t off = 0; off + 8 <= sh.sh_size; off += 8) {
          uint64_t v;
          memcpy(&v, seg + off, 8);
          if (v < vmin || v >= vmax)
            continue;
          if (g_ro_ptr_count == cap) {
            size_t ncap = cap ? cap * 2 : 4096;
            eom_ro_ptr_t *np = realloc(g_ro_ptrs, ncap * sizeof(*np));
            if (!np)
              break;
            g_ro_ptrs = np;
            cap = ncap;
          }
          g_ro_ptrs[g_ro_ptr_count].value = v;
          g_ro_ptrs[g_ro_ptr_count].slot = (uintptr_t)(seg + off);
          g_ro_ptr_count++;
        }
      }
      size_t data_slots = sh.sh_size / sizeof(uint64_t);
      uint8_t *array_ptr_slots = NULL;
      if (has_interp && writable && !strcmp(name, ".data") &&
          ref_slots && n_ref_slots) {
        array_ptr_slots = calloc(data_slots, 1);
        if (array_ptr_slots) {
          /* Stripped ET_EXEC files can keep pointer tables in .data without
           * relocations or local symbols. Recognize repeated pointer fields
           * only when code references their table base and at least five
           * entries at a regular stride contain in-image addresses. */
          for (size_t start = 0; start < data_slots; start++) {
            uint64_t first = 0;
            memcpy(&first, seg + start * sizeof(uint64_t), sizeof(first));
            if (first < vmin || first >= vmax)
              continue;
            uint64_t slot_va = sh.sh_addr + start * sizeof(uint64_t);
            size_t lo_i = 0, hi_i = n_ref_slots;
            while (lo_i < hi_i) {
              size_t mid = (lo_i + hi_i) / 2;
              if (ref_slots[mid] + 0x20 < slot_va)
                lo_i = mid + 1;
              else
                hi_i = mid;
            }
            if (lo_i >= n_ref_slots || ref_slots[lo_i] > slot_va + 0x20)
              continue;
            for (size_t stride = 8; stride <= 0x100; stride += 8) {
              size_t count = 0;
              for (size_t j = start; j < data_slots; j += stride / 8) {
                uint64_t value = 0;
                memcpy(&value, seg + j * sizeof(uint64_t), sizeof(value));
                if (value < vmin || value >= vmax)
                  break;
                count++;
              }
              if (count >= 5)
                for (size_t j = start; j < data_slots; j += stride / 8) {
                  uint64_t value = 0;
                  memcpy(&value, seg + j * sizeof(uint64_t), sizeof(value));
                  if (value < vmin || value >= vmax)
                    break;
                  array_ptr_slots[j] = 1;
                }
              }
          }
        }
      }
      if (getenv("ELFONMAC_FIXDBG"))
        fprintf(stderr, "[FIX] secao %s @%llx size=%llu base=%p\n", name,
                (unsigned long long)sh.sh_addr, (unsigned long long)sh.sh_size,
                base);
      for (size_t off = 0; off + 8 <= sh.sh_size; off += 8) {
        uint64_t v;
        memcpy(&v, seg + off, 8);
        if (reloc_slots && n_reloc_slots) {
          uint64_t sva = sh.sh_addr + off;
          size_t lo_i = 0, hi_i = n_reloc_slots;
          while (lo_i < hi_i) {
            size_t mid = (lo_i + hi_i) / 2;
            if (reloc_slots[mid] < sva) lo_i = mid + 1; else hi_i = mid;
          }
          if (lo_i < n_reloc_slots && reloc_slots[lo_i] == sva)
            continue; /* ld.so (ou nos) ja tratou este slot */
        }
        if (v >= vmin && v < vmax) {
          int narrow = 0;
          for (size_t k = 0; k + 1 < n_narrow_tables; k += 2)
            if (sh.sh_addr + off >= narrow_tables[k] &&
                sh.sh_addr + off < narrow_tables[k + 1]) {
              narrow = 1;
              break;
            }
          if (narrow) {
            narrow_skipped++;
            if (getenv("ELFONMAC_FIXDBG"))
              fprintf(stderr, "[FIX] narrow-skip %s+%#llx %#llx\n", name, off,
                      (unsigned long long)v);
            continue; /* tabela lida em pedacos estreitos: nao e ponteiro */
          }
          /* Densidade de ponteiros na vizinhanca do slot: distingue uma
           * tabela de ponteiros de bytes empacotados que apenas parecem um
           * endereco. */
          int neighbor_ptr = 0, isolated = 0;
          if (!writable) {
            for (int q = -4; q <= 4; q++) {
              if (q == 0) continue;
              int64_t no = (int64_t)off + (int64_t)q * 8;
              if (no < 0 || (uint64_t)no + 8 > sh.sh_size) continue;
              uint64_t nv;
              memcpy(&nv, seg + no, 8);
              /* Slots anteriores ja foram biasados nesta varredura: aceite
               * os dois estados, senao a ultima entrada de um bloco de
               * ponteiros fica sem vizinhos e e pulada. */
              if ((nv >= vmin && nv < vmax) ||
                  (nv >= vmin + (uint64_t)bias &&
                   nv < vmax + (uint64_t)bias)) {
                neighbor_ptr = 1;
                break;
              }
            }
            isolated = !neighbor_ptr;
          }
          /* Packed, NUL-padded literals can numerically resemble a low
           * ET_EXEC address (for example the qword "GiB"). Isso vale
           * tambem quando ha vizinhos-ponteiro: so um alvo executavel
           * pode ser um ponteiro de verdade nesse caso (uma string como
           * "FLT\\0" aponta para .rodata e nao pode ser endereco de codigo). */
          if ((!neighbor_ptr || !arch_is_exec_addr(v)) && !writable &&
              !strncmp(name, ".rodata", 7)) {
            /* Se o valor aponta para uma string imprimivel valida, ele e um
             * ponteiro para string, nao um literal empacotado tipo "GiB". */
            int target_string = 0;
            if (v >= vmin && v < vmax) {
              const unsigned char *tp =
                  (const unsigned char *)((uint8_t *)base + (v - lo));
              int tn = 0;
              while (tn < 48 && tp[tn] >= 0x20 && tp[tn] <= 0x7e) tn++;
              if (tn > 1 && tn < 48 && tp[tn] == 0) target_string = 1;
            }
            const unsigned char *bytes = (const unsigned char *)&v;
            size_t n = 0;
            while (n < sizeof(v) && bytes[n] >= 0x20 && bytes[n] <= 0x7e)
              n++;
            if (!target_string && n >= 2 && n < sizeof(v) && bytes[n] == 0) {
              size_t tail = n + 1;
              while (tail < sizeof(v) && bytes[tail] == 0)
                tail++;
              if (tail == sizeof(v))
                continue;
            }
          }
          /* Com interprete, so corrige ponteiros para codigo em secoes
           * genericas: valores em .rodata que apenas parecem enderecos
           * (strings, tabelas) ficariam corrompidos. Mas .data.rel.ro e
           * .got sao tabelas de ponteiros por construcao: ai biasamos
           * tambem ponteiros para dados (sem relocacao em ET_EXEC, o
           * ld.so nao os corrige). */
          if (has_interp) {
            int ptr_section =
                !strncmp(name, ".data.rel.ro", 12) || !strncmp(name, ".got", 4);
            /* Um alvo executavel desalinhado nunca e ponteiro de codigo:
             * instrucoes sao 4-alinhadas. Campos empacotados em tabelas de
             * .data.rel.ro (ex.: flags|len da tabela de diretivas do libcpp)
             * caem na faixa de .text e seriam biasados por engano. */
            if (ptr_section && arch_is_exec_addr(v) && (v & 3))
              continue;
            /* Descritor {nome, flags|len, handler}: o qword anterior aponta
             * para um identificador curto e os 16 bits baixos de v sao o
             * comprimento desse identificador. E um campo empacotado (ex.:
             * 0x1000004 para "else"), nao um ponteiro de codigo. */
            if (ptr_section && arch_is_exec_addr(v) && off >= 8) {
              uint64_t prev = 0;
              memcpy(&prev, seg + off - 8, 8);
              /* O slot do nome pode ja ter sido biasado nesta varredura. */
              if (prev >= vmin + (uint64_t)bias &&
                  prev < vmax + (uint64_t)bias)
                prev -= (uint64_t)bias;
              if (prev >= vmin && prev + 24 <= vmax) {
                const unsigned char *pn =
                    (const unsigned char *)((uint8_t *)base + (prev - lo));
                size_t pl = 0;
                while (pl < 24 && pn[pl] &&
                       ((pn[pl] >= 'a' && pn[pl] <= 'z') ||
                        (pn[pl] >= 'A' && pn[pl] <= 'Z') ||
                        (pn[pl] >= '0' && pn[pl] <= '9') || pn[pl] == '_'))
                  pl++;
                if (pl > 0 && pl < 24 && pn[pl] == 0 && (v & 0xffff) == pl)
                  continue;
              }
            }
            /* Ponteiro exato para simbolo definido, ou valor inicial de
             * um objeto global de 8 bytes (variavel ponteiro em .data):
             * so nesses casos biasamos em secoes gravaveis genericas. */
            int sym_ptr = array_ptr_slots && off / sizeof(uint64_t) < data_slots &&
                          array_ptr_slots[off / sizeof(uint64_t)];
            /* Simbolo definido exato identifica um ponteiro em qualquer
             * secao (inclusive .rodata com vtables/tabelas const). */
            int dyn_ptr = 0;
            if (!ptr_section) {
              for (size_t k = 0; k < n_sym_vas; k++)
                if (v == sym_vas[k]) { dyn_ptr = 1; break; }
            }
            if (dyn_ptr)
              sym_ptr = 1;
            if (writable && !ptr_section) {
              uint64_t slot_va = sh.sh_addr + off;
              if (!sym_ptr)
                for (size_t k = 0; k < n_obj8_vas; k++)
                  if (slot_va == obj8_vas[k]) { sym_ptr = 1; break; }
              if (!sym_ptr) {
                /* Campo ponteiro dentro de objeto global definido cujo
                 * alvo cai em .bss: padrao de variaveis ponteiro para
                 * objetos estaticos (ex.: contexto de diagnostico). */
                int in_obj = 0, in_bss = 0;
                for (size_t k = 0; k < n_obj; k++)
                  if (slot_va >= obj_va[k] &&
                      slot_va < obj_va[k] + obj_sz[k]) { in_obj = 1; break; }
                if (in_obj)
                  for (size_t k = 0; k < n_nobits; k++)
                    if (v >= nobits_va[k] && v < nobits_va[k] + nobits_sz[k]) {
                      in_bss = 1;
                      break;
                    }
                if (in_obj && in_bss)
                  sym_ptr = 1;
              }
            }
            /* A code reference identifies pointer slots in read-only tables
             * too (e.g. .rodata pointer arrays); use it for data and text
             * targets without scanning unrelated aligned constants. */
            if (!sym_ptr && ref_slots && n_ref_slots) {
              uint64_t slot_va = sh.sh_addr + off;
              size_t lo_i = 0, hi_i = n_ref_slots;
              while (lo_i < hi_i) {
                size_t mid = (lo_i + hi_i) / 2;
                if (ref_slots[mid] < slot_va) lo_i = mid + 1;
                else hi_i = mid;
              }
              if (lo_i < n_ref_slots && ref_slots[lo_i] == slot_va)
                sym_ptr = 1;
            }
            /* Legacy fallback: bias every in-image qword in .data. This can
             * corrupt integer state that merely resembles an image VA, so
             * keep it opt-in; symbol and instruction-referenced slots above
             * remain the default targeted fixups. */
            int data_all = getenv("EOM_SCAN_DATA_ALL") != NULL;
            /* Tabelas de ponteiros em .rodata (const com enderecos
             * absolutos, ex.: static_spec_functions): o alvo e 8-alinhado,
             * ao contrario das strings - literais empacotados ja foram
             * filtrados acima. */
            if (!sym_ptr && !writable && (v & 7) == 0)
              sym_ptr = 1;
            int code_ptr = arch_is_exec_addr(v) &&
                           (writable || ((v & 3) == 0 && neighbor_ptr));
            if (!ptr_section && !sym_ptr && !data_all && !code_ptr) {
              /* Ponteiro em secao gravavel para outro objeto gravavel da
               * imagem (.bss/.data: variavel global estatica nao
               * exportada). Inteiros raramente caem nesse intervalo. */
              int data_ptr = 0;
              {
                for (size_t k = 0; k < n_nobits && !data_ptr; k++)
                  if (v >= nobits_va[k] && v < nobits_va[k] + nobits_sz[k])
                    data_ptr = 1;
                for (int k = 0; k < nwrr && !data_ptr; k++)
                  if (v >= wrr[k].a && v < wrr[k].a + wrr[k].s)
                    data_ptr = 1;
              }
              /* Nome de spec/string: aponta para um identificador C curto em
               * .rodata (ex.: tabelas {nome, funcao}). Inteiros que caem
               * exatamente num inicio de string valida sao raros. */
              int str_ptr = 0;
              if (!data_ptr) {
                const unsigned char *sp =
                    (const unsigned char *)((uint8_t *)base + (v - lo));
                int n = 0;
                while (n < 32) {
                  unsigned char ch = sp[n];
                  if (!ch) break;
                  if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' ||
                        ch == '.'))
                    break;
                  n++;
                }
                if (n > 0 && n < 32 && sp[n] == 0)
                  str_ptr = 1;
              }
              if (!data_ptr && !str_ptr)
                continue;
            }
            /* Descritor de opcao de linha de comando (cl_option):
             * {neg_index=-1, bitfields|flag_var_offset|var_enum, var_type=0}.
             * O qword do meio e um campo u16 empacotado, nao um ponteiro,
             * mesmo com vizinhos-ponteiro da entrada seguinte da tabela. */
            if (!writable && arch_is_exec_addr(v) && off >= 8 &&
                off + 16 <= sh.sh_size) {
              uint64_t prev, next;
              memcpy(&prev, seg + off - 8, 8);
              memcpy(&next, seg + off + 8, 8);
              if (prev >= (uint64_t)bias &&
                  prev < (uint64_t)bias + vmax)
                prev -= (uint64_t)bias;
              if ((prev & 0xffffffffu) == 0xffffffffu && next < 0x100 &&
                  (v >> 32) == 0 && (v & 0xffff) < 0x400)
                continue;
            }
            /* Um valor de .text isolado em .rodata (sem vizinhos que sejam
             * ponteiros da imagem) e tipicamente um campo empacotado, nao um
             * ponteiro de codigo. */
            if (!writable && (isolated || arch_is_exec_addr(v)) &&
                !code_ptr && !dyn_ptr)
              continue;
          }
          v += (uint64_t)bias;
          if (getenv("ELFONMAC_FIXDBG"))
            fprintf(stderr, "[FIX] bias %s+%#llx %#llx base=%p\n", name,
                    (unsigned long long)off,
                    (unsigned long long)(v - (uint64_t)bias), base);
          memcpy(seg + off, &v, 8);
          fixed_up++;
        }
      }
      free(array_ptr_slots);
    }
    if (getenv("ELFONMAC_FIXDBG"))
      fprintf(stderr, "[FIX] narrow tables=%zu skipped=%zu base=%p bias=%#llx\n",
              n_narrow_tables / 2, narrow_skipped, base,
              (unsigned long long)bias);
    free(narrow_tables);
    narrow_tables = NULL;
    n_narrow_tables = cap_narrow_tables = 0;
    free(ref_slots);
    ref_slots = NULL;
    n_ref_slots = cap_ref_slots = 0;
  } else if (do_fixup) {
    for (int i = 0; i < eh.e_phnum; i++) {
      Elf64_Phdr ph;
      pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
      if (ph.p_type != PT_LOAD || (ph.p_flags & PF_X))
        continue;
      uint8_t *seg = (uint8_t *)base + (ph.p_vaddr - lo);
      for (size_t off = 0; off + 8 <= ph.p_memsz; off += 8) {
        uint64_t v;
        memcpy(&v, seg + off, 8);
        if (v >= vmin && v < vmax) {
          if (has_interp && !arch_is_exec_addr(v))
            continue;
          v += (uint64_t)bias;
          memcpy(seg + off, &v, 8);
          fixed_up++;
        }
      }
    }
  }
  if (elfonmac_verbose && fixed_up)
    fprintf(stderr, "[+] fixed up %zu absolute pointer(s)\n", fixed_up);
  if (getenv("ELFONMAC_DEBUG")) {
    size_t near = 0;
    for (size_t i = 0; i < g_ro_ptr_count; i++)
      if (g_ro_ptrs[i].value >= 0x1f00000 && g_ro_ptrs[i].value < 0x1f60000)
        near++;
    fprintf(stderr, "[FIX] candidatos .rodata=%zu (~0x1fxxxxx=%zu)\n",
            g_ro_ptr_count, near);
    if (vmin <= 0x2422fe0 && 0x2422fe0 < vmax) {
      uintptr_t want_slot = (uintptr_t)((uint8_t *)base + (0x2422fe0 - lo));
      uint64_t mem = 0;
      memcpy(&mem, (void *)want_slot, sizeof(mem));
      long found = -1;
      for (size_t i = 0; i < g_ro_ptr_count; i++)
        if (g_ro_ptrs[i].slot == want_slot) { found = (long)i; break; }
      fprintf(stderr, "[FIX] slot-0x2422fe0 host=%p mem=%#llx cand=%ld",
              (void *)want_slot, (unsigned long long)mem, found);
      if (found >= 0)
        fprintf(stderr, " candval=%#llx",
                (unsigned long long)g_ro_ptrs[found].value);
      fputc('\n', stderr);
    }
  }
  {
    const char *fa = getenv("ELFONMAC_FIXADDR");
    if (fa) {
      uint64_t a = strtoull(fa, NULL, 0);
      uint64_t *slot = (uint64_t *)((uint8_t *)base + (a - lo));
      fprintf(stderr, "[FIXADDR] slot %#llx = %#llx (base=%p lo=%#llx)\n",
              (unsigned long long)a, (unsigned long long)*slot, base,
              (unsigned long long)lo);
    }
  }

  /*
   * Program headers carregam p_vaddr/p_paddr absolutos: o proprio glibc
   * le a sua tabela atraves de AT_PHDR, entao precisam do nosso bias.
   */
  if (bias && eh.e_type == ET_EXEC && !has_interp && !use_libc_stub) {
    uint64_t *e = (uint64_t *)base;
    e[3] += (uint64_t)bias; /* e_entry */
    Elf64_Phdr *ph = (Elf64_Phdr *)((uint8_t *)base + eh.e_phoff);
    for (int i = 0; i < eh.e_phnum; i++) {
      ph[i].p_vaddr += (uint64_t)bias;
      ph[i].p_paddr += (uint64_t)bias;
    }
  }

  /* Relocations such as R_AARCH64_COPY for __environ need the guest
   * environment before the libc stub links the image. */
  {
    extern char **environ;
    extern void eom_libc_set_invocation(char *);
    if (g_chroot_dir && *g_chroot_dir) {
      /* Ambiente do Linux dentro do chroot: nada do macOS atravessa. Os
       * servicos encaminhados sobrevivem ao exec pelos marcadores EOM_*. */
      if (getenv("EOM_GUEST_ENV")) {
        g_guest_envp = guest_env_reentry(&g_guest_envc);
      } else {
        g_guest_envp = chroot_env_snapshot(
            &g_guest_envc, enable_x11 || getenv("EOM_X11"),
            enable_pulseaudio || getenv("EOM_PULSE_HOST_SOCKET"),
            enable_wayland || getenv("EOM_WAYLAND"),
            enable_vaapi || getenv("EOM_VAAPI"), enable_gpu || getenv("EOM_GL"));
        setenv("EOM_GUEST_ENV", "1", 1);
      }
    } else {
      int ne = 0;
      while (environ && environ[ne]) ne++;
      g_guest_envp = env_snapshot((const char *const *)environ, ne);
      g_guest_envc = ne;
      /* TMPDIR do host aponta para fora da visao do convidado (chroot) ou para
       * um /tmp compartilhado; /tmp do convidado e sempre o diretorio gerado.
       * HOME em /Users/<user> vira /home/<user> dentro do chroot. */
      {
        const char *tmpdir = getenv("TMPDIR");
        const char *home = getenv("HOME");
        const char *x11 = NULL;
        if (getenv("EOM_X11")) {
          x11 = eom_x11_display();
          if (!x11 || !*x11)
            x11 = eom_x11_socket();
        }
        int fix_tmp = tmpdir && strcmp(tmpdir, "/tmp") != 0;
        int fix_home = 0;
        static char fixed_home[EOM_PATH_CAP];
        static char fixed_display[EOM_PATH_CAP];
        if (g_chroot_dir && g_chroot_dir[0] && home &&
            !strncmp(home, "/Users", 6) && (!home[6] || home[6] == '/')) {
          snprintf(fixed_home, sizeof(fixed_home), "HOME=/home%s", home + 6);
          fix_home = 1;
        }
        int fix_display = x11 && x11[0] &&
                          snprintf(fixed_display, sizeof(fixed_display), "DISPLAY=%s", x11) <
                              (int)sizeof(fixed_display);
        if (fix_tmp || fix_home || fix_display) {
          static const char fixed_tmp[] = "TMPDIR=/tmp";
          static const char *patched_env[4096];
          int np = 0;
          for (int i = 0; i < ne && np < 4095; i++) {
            if (fix_tmp && !strncmp(environ[i], "TMPDIR=", 7))
              patched_env[np++] = fixed_tmp;
            else if (fix_home && !strncmp(environ[i], "HOME=", 5))
              patched_env[np++] = fixed_home;
            else if (fix_display && !strncmp(environ[i], "DISPLAY=", 8))
              patched_env[np++] = fixed_display;
            else
              patched_env[np++] = environ[i];
          }
          patched_env[np] = NULL;
          g_guest_envp = env_snapshot(patched_env, np);
          g_guest_envc = np;
        }
      }
    }
    eom_libc_set_invocation((char *)(g_guest_elf ? g_guest_elf : elf_path));
  }

  if (use_libc_stub) {
    void *storage = MAP_FAILED;
    if (arm_arena != MAP_FAILED &&
        mprotect(arm_arena, EOM_LIBC_CODE_SIZE, PROT_READ | PROT_WRITE) == 0)
      storage = arm_arena;
    if (storage == MAP_FAILED)
      storage = mmap(NULL, EOM_LIBC_CODE_SIZE, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
    if (storage == MAP_FAILED) {
      fprintf(stderr, "[-] libc stub: cannot allocate trampoline storage: %s\n",
              strerror(errno));
      fprintf(stderr, "[-] libc stub fallback failed\n");
      return 1;
    }
    if (eom_libc_prepare(storage, EOM_LIBC_CODE_SIZE)) {
      fprintf(stderr, "[-] libc stub: trampoline initialization failed\n");
      fprintf(stderr, "[-] libc stub fallback failed\n");
      return 1;
    }
    if (eom_libc_relocate(fd, &eh, base, lo, hi)) {
      fprintf(stderr, "[-] libc stub fallback failed\n");
      return 1;
    }
    if (elfonmac_verbose)
      fprintf(stderr, "[+] using built-in Linux ABI -> Darwin libc stub\n");
  }

  /* Native guest ld.so owns its dependencies; these shims are x86-64 only. */
  if (!use_libc_stub && !has_interp && eh.e_machine == EM_X86_64) {
    const char *libdir = getenv("ELFONMAC_LIB_PATH");
    for (int i = 0; libdir && i < eh.e_phnum; i++) {
      Elf64_Phdr ph;
      pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
      if (ph.p_type != PT_DYNAMIC) continue;
      Elf64_Dyn *dyn = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
      Elf64_Dyn *end = dyn + ph.p_memsz / sizeof(*dyn);
      for (; dyn < end && dyn->d_tag != DT_NULL; dyn++) {
        if (dyn->d_tag != DT_NEEDED) continue;
        if (getenv("ELFONMAC_DYNDBG"))
          fprintf(stderr, "[DYNDBG] NEEDED val=%llu\n",
                  (unsigned long long)dyn->d_un.d_val);
        const char *name = 0;
        /* string vem da tabela dinamica; procuramos em .dynstr via DT_STRTAB */
        Elf64_Dyn *d2 = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
        uint64_t strtab = 0, strsz = 0;
        for (; d2 < end && d2->d_tag != DT_NULL; d2++) {
          if (d2->d_tag == DT_STRTAB) strtab = d2->d_un.d_ptr;
          if (d2->d_tag == DT_STRSZ) strsz = d2->d_un.d_val;
        }
        strtab = elf_undyn(strtab, lo, bias);
        uint64_t noff = dyn->d_un.d_val;
        if (strtab < lo || !elf_range_ok(strtab-lo,strsz,hi-lo) || noff >= strsz)
          return 1;
        name = (const char *)((uint8_t *)base + strtab - lo + noff);
        if (!memchr(name,0,strsz-noff) || !*name || strchr(name,'/')) return 1;
        if (getenv("ELFONMAC_DYNDBG"))
          fprintf(stderr, "[DYNDBG] name=%s strtab=%llx\n", name,
                  (unsigned long long)strtab);
        char path[512];
        if (snprintf(path, sizeof(path), "%s/%s", libdir, name) >= (int)sizeof(path))
          return 1;
        if (elf_dyn_load(path) == 0 && elfonmac_verbose)
          fprintf(stderr, "[+] modulo %s carregado\n", name);
      }
    }
  }

  /* Relocacoes R_X86_64_RELATIVE de binarios PIE/ET_DYN.
   * Com interprete, quem relocaliza e o ld.so do convidado. */
  for (int i = 0; !use_libc_stub && !has_interp && i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_DYNAMIC)
      continue;
    Elf64_Dyn *dyn = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
    uint64_t rela = 0, relasz = 0, relaent = sizeof(Elf64_Rela);
    uint64_t symtab_off = 0, strtab_off = 0, strsz = 0;
    uint64_t jmprel = 0, pltrelsz = 0;
    Elf64_Dyn *end = dyn + ph.p_memsz / sizeof(*dyn);
    for (; dyn < end && dyn->d_tag != DT_NULL; dyn++) {
      if (dyn->d_tag == DT_RELA) rela = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_RELASZ) relasz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_RELAENT) relaent = dyn->d_un.d_val;
      if (dyn->d_tag == DT_JMPREL) jmprel = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_PLTRELSZ) pltrelsz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_SYMTAB) symtab_off = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_STRTAB) strtab_off = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_STRSZ) strsz = dyn->d_un.d_val;
    }
    rela = elf_undyn(rela, lo, bias);
    jmprel = elf_undyn(jmprel, lo, bias);
    symtab_off = elf_undyn(symtab_off, lo, bias);
    strtab_off = elf_undyn(strtab_off, lo, bias);
    size_t nreloc = 0;
    if (getenv("ELFONMAC_RELDBG"))
      fprintf(stderr, "[RELTAB] rela=%llx relasz=%llx jmprel=%llx pltrelsz=%llx\n",
              (unsigned long long)rela, (unsigned long long)relasz,
              (unsigned long long)jmprel, (unsigned long long)pltrelsz);
    for (int tab = 0; tab < 2; tab++) {
    uint64_t table = tab ? jmprel : rela;
    uint64_t tablesz = tab ? pltrelsz : relasz;
    if (!tablesz) continue;
    if (relaent != sizeof(Elf64_Rela) || tablesz % relaent || table < lo ||
        !elf_range_ok(table-lo,tablesz,hi-lo)) return 1;
    for (uint64_t off = 0; off < tablesz; off += relaent) {
      Elf64_Rela *r = (Elf64_Rela *)((uint8_t *)base + table - lo + off);
      uint32_t type = ELF64_R_TYPE(r->r_info);
      if (!type) continue;
      if (r->r_offset < lo || !elf_range_ok(r->r_offset-lo,8,hi-lo)) return 1;
      uint64_t *slot = (uint64_t *)((uint8_t *)base + (r->r_offset - lo));
      if (getenv("ELFONMAC_RELDBG"))
        fprintf(stderr, "[REL] tab=%d off=%llx roff=%llx type=%u slot=%p\n",
                tab, (unsigned long long)off, (unsigned long long)r->r_offset,
                type, (void*)slot);
      if ((eh.e_machine == EM_X86_64 && type == R_X86_64_RELATIVE) ||
          (eh.e_machine == EM_AARCH64 && type == R_AARCH64_RELATIVE))
        *slot = (uint64_t)base + (r->r_addend - lo);
      else if (eh.e_machine == EM_X86_64 && type == R_X86_64_IRELATIVE) {
        fprintf(stderr,"[-] legacy loader cannot safely execute an unpatched IFUNC\n");
        return 1;
      } else if (eh.e_machine == EM_X86_64 && (type == 6 || type == 7 || type == 1)) {
        uint64_t idx = ELF64_R_SYM(r->r_info);
        if (symtab_off < lo || idx > (UINT64_MAX-symtab_off)/sizeof(Elf64_Sym) ||
            !elf_range_ok(symtab_off-lo+idx*sizeof(Elf64_Sym),sizeof(Elf64_Sym),hi-lo) ||
            strtab_off < lo || !elf_range_ok(strtab_off-lo,strsz,hi-lo)) return 1;
        Elf64_Sym *sym = (Elf64_Sym *)((uint8_t *)base + symtab_off - lo) + idx;
        if (sym->st_name >= strsz) return 1;
        const char *nm = (const char *)((uint8_t *)base + strtab_off - lo + sym->st_name);
        if (!memchr(nm,0,strsz-sym->st_name)) return 1;
        /* A directly executed dynamic linker defines its own data symbols
         * (musl's __daylight, for example); no dependency owns them. */
        uint64_t v = sym->st_shndx == SHN_ABS ? sym->st_value
                     : sym->st_shndx != SHN_UNDEF ? (uint64_t)bias + sym->st_value
                                                 : elf_dyn_resolve(nm);
        if (!v && ELF64_ST_BIND(sym->st_info) != STB_WEAK) {
          fprintf(stderr, "[DYN] unresolved symbol: %s\n", nm); return 1;
        }
        *slot = v + (type == R_X86_64_64 ? r->r_addend : 0);
      } else
        continue;
      nreloc++;
    }
    }
    if (nreloc)
      if (elfonmac_verbose)
        fprintf(stderr, "[+] applied %zu RELATIVE relocation(s)\n", nreloc);
  }


  /* JIT por ultimo: os bytes dos patches nao podem ser alterados depois */
#if defined(__x86_64__)
  /* Scan the main image right before patching it: the interpreter pass
   * above replaces the ISA address lists, which are global per process. */
  arch_reset_isa_lists();
  {
    const char *list_path = getenv("ELFONMAC_IMM_ADDRS");
    /* objdump runs on the host: a guest path like /mnt/abs only opens after
     * translation. Without this the ISA address lists stayed empty. */
    const char *scan_path = elf_host_path[0] ? elf_host_path : elf_path;
    eom_auto_instruction_lists(scan_path, vmin, vmax,
                               !list_path && eh.e_type == ET_EXEC);
    if (list_path) {
      FILE *f = fopen(list_path, "r");
      if (!f)
        die("open ELFONMAC_IMM_ADDRS");
      char line[128];
      size_t added = 0;
      while (fgets(line, sizeof(line), f)) {
        uint64_t a = strtoull(line, NULL, 16);
        if (a) {
          arch_add_imm_addr(a);
          added++;
        }
      }
      fclose(f);
      if (elfonmac_verbose)
        fprintf(stderr, "[+] %zu enderecos de imediato carregados\n", added);
    }
  }
#endif
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X))
      continue;
    void *seg = (uint8_t *)base + (ph.p_vaddr - lo);
    arch_patch_segment(seg, ph.p_memsz);
  }
  /* Stack and RELRO policy come from the program headers. GNU_STACK's
   * p_memsz is normally 0 and only PF_X matters; RELRO is applied below
   * after every relocation has run. */
  g_gnu_stack_exec = 0;
  g_gnu_stack_size = 0;
  g_gnu_relro_lo = g_gnu_relro_hi = 0;
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type == PT_GNU_STACK) {
      g_gnu_stack_exec = (ph.p_flags & PF_X) != 0;
      g_gnu_stack_size = ph.p_memsz;
    } else if (ph.p_type == PT_GNU_RELRO && ph.p_memsz) {
      g_gnu_relro_lo = (uint64_t)(uintptr_t)((uint8_t *)base + (ph.p_vaddr - lo));
      g_gnu_relro_hi = g_gnu_relro_lo + ph.p_memsz;
    }
  }
  if (elfonmac_verbose && (g_gnu_stack_exec || g_gnu_stack_size || g_gnu_relro_hi))
    fprintf(stderr, "[+] GNU_STACK exec=%d size=%llu RELRO=%#llx-%#llx\n",
            g_gnu_stack_exec, (unsigned long long)g_gnu_stack_size,
            (unsigned long long)g_gnu_relro_lo,
            (unsigned long long)g_gnu_relro_hi);
  /* MAP_JIT: a protecao W^X e alternada por thread em jit_write_callback. */
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
      continue;
    void *seg = (uint8_t *)base + (ph.p_vaddr - lo);
    int prot = 0;
    if (ph.p_flags & PF_R) prot |= PROT_READ;
    if (ph.p_flags & PF_W) prot |= PROT_WRITE;
    if (ph.p_flags & PF_X) prot |= PROT_EXEC;
    uint64_t s = align_down((uint64_t)seg);
    uint64_t e = align_up((uint64_t)seg + ph.p_memsz);
    if (eom_vm_protect((void *)s, e - s, prot) < 0)
      die("mprotect segment");
  }
  /* PT_GNU_RELRO is applied by the guest runtime itself (the dynamic
   * interpreter, or a static program's libc startup) after its final
   * relocations. Doing it here breaks static glibc binaries and ld.so:
   * both still write to their GOT during self-relocation. The exception is
   * the built-in libc stub: it performed every relocation already and no
   * guest startup remains, so RELRO must be enforced by the loader (after
   * the PT_LOAD permissions above, which would otherwise restore it). */
  if (use_libc_stub && g_gnu_relro_hi > g_gnu_relro_lo) {
    long hp = sysconf(_SC_PAGESIZE);
    uintptr_t pg = (uintptr_t)(hp > 0 ? hp : 4096);
    uintptr_t ps = (uintptr_t)g_gnu_relro_lo & ~(pg - 1);
    uintptr_t pe = ((uintptr_t)g_gnu_relro_hi + pg - 1) & ~(pg - 1);
    if (eom_vm_protect((void *)ps, pe - ps, PROT_READ) < 0)
      die("libc stub RELRO mprotect");
  }
  int guest_argc = argc - 1;
  const char **guest_argv = argv + 1;
  if (is_script) {
    guest_argc = (int)script.argc;
    guest_argv = script.argv;
  }
  const char **exec_guest_argv = NULL;
  if (exec_mode) {
    const char *target_base = strrchr(g_guest_elf, '/');
    target_base = target_base ? target_base + 1 : g_guest_elf;
    const char *argv0_base = argc > 1 ? strrchr(argv[1], '/') : NULL;
    argv0_base = argv0_base ? argv0_base + 1 : (argc > 1 ? argv[1] : NULL);
    if (exec_argv0 || (argv0_base && !strcmp(argv0_base, target_base))) {
      /* execve reentry carries the caller's argv[0] after the target path. */
      guest_argv = argv + 1;
      guest_argc = argc - 1;
    } else {
      /* CLI --exec takes the guest arguments, not an explicit argv[0]. */
      exec_guest_argv = calloc((size_t)argc, sizeof(*exec_guest_argv));
      if (!exec_guest_argv)
        die("alloc exec argv");
      exec_guest_argv[0] = g_guest_elf;
      for (int i = 1; i < argc; i++)
        exec_guest_argv[i] = argv[i];
      guest_argv = exec_guest_argv;
      guest_argc = argc;
    }
  }
  if (getenv("EOM_DEBUG_EXEC")) {
    fprintf(stderr, "[EXECDBG] loader exec_mode guest_argc=%d\n", guest_argc);
    for (int k = 0; k < guest_argc; k++)
      fprintf(stderr, "[EXECDBG] argv[%d]=%s\n", k, guest_argv[k]);
  }
  static const char *default_argv[] = {"busybox", NULL};
  if (guest_argc < 1) {
    guest_argv = default_argv;
    guest_argc = 1;
  }
  if (elfonmac_verbose) {
    fprintf(stderr, "[+] entering Linux entry with argc=%d\n", guest_argc);
    for (int k = 0; k < guest_argc; k++)
      fprintf(stderr, "[+] argv[%d]=%s\n", k, guest_argv[k]);
  }

  /* traceroute precisa de socket raw (so root no host): usa o traceroute
   * nativo do macOS, como ja se fazia no dispatcher x86-64. */
  if (getenv("EOM_NATIVE_HELPERS") && !g_chroot_dir && !eom_bind_count() &&
      eh.e_machine == EM_AARCH64 && guest_argc >= 2 &&
      (!strcmp(guest_argv[1], "traceroute") ||
       !strcmp(guest_argv[1], "traceroute6"))) {
    const char *args[64];
    int k = 0;
    args[k++] = "/usr/sbin/traceroute";
    for (int i = 2; i < guest_argc && k < 62; i++)
      args[k++] = guest_argv[i];
    args[k] = NULL;
    elf_nethelper(1, args);
    return 0;
  }

  /* Guest shell input must not be interpreted by a host shell. */

  /* Heap e TLS emulados para o convidado arm64 e x86-64 */
  if (eh.e_machine == EM_AARCH64 || eh.e_machine == EM_X86_64) {
    guest_heap_base = mmap(NULL, GUEST_HEAP_SIZE, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANON, -1, 0);
    if (guest_heap_base == MAP_FAILED) die("guest heap");
    guest_heap_size = GUEST_HEAP_SIZE;
    if (eom_vm_register_image(guest_heap_base, guest_heap_size)) die("register guest heap");
    guest_brk_cur = guest_heap_base;
    guest_mmap_arena = mmap(NULL, GUEST_MMAP_ARENA_SIZE_LOCAL,
                            PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON,
                            -1, 0);
    if (guest_mmap_arena == MAP_FAILED) die("guest mmap arena");
    guest_mmap_used = 0;
    if (elfonmac_verbose)
      fprintf(stderr,
              "[+] ranges: image %p-%p heap %p-%p arena %p\n", base,
              (void *)((uintptr_t)base + (hi - lo)), guest_heap_base,
              (void *)((uintptr_t)guest_heap_base + guest_heap_size),
              guest_mmap_arena);
    if (elfonmac_verbose) fprintf(stderr, "[+] host_tp=%#llx\n", (unsigned long long)g_host_tp);
    /* tabela de applets do BusyBox (somente ET_EXEC conhecido) */
    const char *elf_basename = strrchr(elf_path, '/');
    elf_basename = elf_basename ? elf_basename + 1 : elf_path;
    if ((!strcmp(elf_basename, "busybox") || !strcmp(elf_basename, "busybox.elf")) &&
        !use_libc_stub && eh.e_type == ET_EXEC && hi - lo >= 0x123000 &&
        lo <= 0x5035bc && hi > 0x51f498 + sizeof(void *)) {
      g_applet_names = (const char *)((uint8_t *)base + (0x5035bc - lo));
      g_applet_names_end = g_applet_names + 4096;
      if (g_applet_names_end > (const char *)base + (hi-lo))
        g_applet_names_end = (const char *)base + (hi-lo);
      g_applet_main = (void **)((uint8_t *)base + (0x51f498 - lo));
    }
  }

  /* Lazy AArch64 PLT resolution can escape the guest link map on Darwin.
   * glibc's eager JUMP_SLOT resolution stays within guest mappings. */
  if (has_interp && !getenv("LD_BIND_NOW"))
    setenv("LD_BIND_NOW", "1", 1);

  /* auxv inicial (ABI Linux AArch64) */
  uint64_t *auxv = g_auxv;
  unsigned char *aux_random = g_aux_random;
  {
    int nax = 0;
#define AX(t, v)                                                              \
  do {                                                                        \
    auxv[nax++] = (uint64_t)(t);                                               \
    auxv[nax++] = (uint64_t)(v);                                               \
  } while (0)
    arc4random_buf(aux_random,sizeof(aux_random));
    AX(6, g_guest_page_size);        /* AT_PAGESZ: Linux ABI, not host VM */
    /* HWCAP aarch64: FP, ASIMD, AES, PMULL, SHA1, SHA2, CRC32, ATOMICS,
     * FPHP, ASIMDHP, CPUID, ASIMDRDM, JSCVT, FCMA, LRCPC, DCPOP, SHA3,
     * SM3, SM4, ASIMDDP, SHA512, ASIMDFHM, I8MM, BF16 (Apple Silicon) */
    {
      const char *hw = getenv("EOM_HWCAP");
      uint64_t hwv = hw ? strtoull(hw, NULL, 0)
                        : ((1u << 0) | (1u << 1) | (1u << 3) | (1u << 4) |
                           (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) |
                           (1u << 9) | (1u << 10) | (1u << 11) | (1u << 12) |
                           (1u << 13) | (1u << 14) | (1u << 15) | (1u << 16) |
                           (1u << 17) | (1u << 18) | (1u << 19) | (1u << 20) |
                           (1u << 21) | (1u << 23) | (1u << 25) | (1u << 26));
      AX(16, hwv);
    }
    AX(17, 100);                     /* AT_CLKTCK */
    AX(11, (uint64_t)hook_getuid());      /* AT_UID */
    AX(12, (uint64_t)hook_geteuid());     /* AT_EUID */
    AX(13, (uint64_t)hook_getgid());      /* AT_GID */
    AX(14, (uint64_t)hook_getegid());     /* AT_EGID */
    AX(23, 0);                       /* AT_SECURE */
    AX(25, aux_random);              /* AT_RANDOM */
#if defined(__aarch64__) || defined(__arm64__)
    AX(15, (uint64_t)(uintptr_t)"aarch64"); /* AT_PLATFORM */
#else
    AX(15, (uint64_t)(uintptr_t)"x86_64");  /* AT_PLATFORM */
#endif
    AX(31, g_guest_elf ? g_guest_elf : guest_argv[0]); /* AT_EXECFN */
    /* AT_PHDR = endereco do proprio phdr dentro da imagem; PT_PHDR
     * da o vaddr exato (para ET_EXEC, e lo + e_phoff). Linux publishes
     * these for static executables too; AT_BASE is 0 without an
     * interpreter. */
    uint64_t phdr_vaddr = lo + eh.e_phoff;
    for (int i = 0; i < eh.e_phnum; i++) {
      Elf64_Phdr ph;
      pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
      if (ph.p_type == PT_PHDR) {
        phdr_vaddr = ph.p_vaddr;
        break;
      }
    }
    AX(3, (uint64_t)base + (phdr_vaddr - lo));  /* AT_PHDR */
    AX(4, eh.e_phentsize);                      /* AT_PHENT */
    AX(5, eh.e_phnum);                          /* AT_PHNUM */
    AX(7, has_interp ? interp_bias : 0);        /* AT_BASE */
    AX(9, (uint64_t)base + (eh.e_entry - lo));  /* AT_ENTRY */
    AX(0, 0); /* AT_NULL */
#undef AX
    if (getenv("ELFONMAC_DEBUG")) {
      fprintf(stderr, "[AUXV] main base=%p lo=%#llx hi=%#llx",
              base, (unsigned long long)lo, (unsigned long long)hi);
      for (size_t k = 0; auxv[k]; k += 2)
        if (auxv[k] == 3 || auxv[k] == 7 || auxv[k] == 9)
          fprintf(stderr, " AT_%llu=%#llx", (unsigned long long)auxv[k],
                  (unsigned long long)auxv[k + 1]);
      fprintf(stderr, "\n");
    }
    g_guest_auxv = auxv;
  }
  lfs_set_context(g_guest_elf ? g_guest_elf : argv[1], guest_argv,
                  guest_argc, (uint64_t)base, (uint64_t)(hi - lo));
  if (lfs_guest_is_applet("udhcpc6")) {
    int wants_help = 0;
    for (int i = 1; i < guest_argc; i++)
      if (!strcmp(guest_argv[i], "--help") || !strcmp(guest_argv[i], "-h"))
        wants_help = 1;
    if (!wants_help) {
      fprintf(stderr, "udhcpc6: Operation not permitted (DHCPv6 sockets are unavailable)\n");
      close(fd);
      return 1;
    }
  }
  close(fd);

  /* Give the guest an independent stack; never reuse the host C stack. */
#if defined(__aarch64__) || defined(__arm64__)
  {
    const size_t guest_stack_size = eom_guest_stack_bytes(16ULL * 1024 * 1024);
    int stack_exec = eom_guest_stack_exec();
    void *guest_stack = mmap(NULL, guest_stack_size,
                             PROT_READ | PROT_WRITE | (stack_exec ? PROT_EXEC : 0),
                             MAP_PRIVATE | MAP_ANON, -1, 0);
    if (guest_stack == MAP_FAILED && stack_exec) {
      fprintf(stderr, "[-] executable guest stack unavailable: %s\n", strerror(errno));
      guest_stack = mmap(NULL, guest_stack_size, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANON, -1, 0);
    }
    if (guest_stack == MAP_FAILED)
      die("mmap guest stack");
    g_guest_stack_top = (uint8_t *)guest_stack + guest_stack_size;
  }
#endif

  /* TPIDR_EL0 stays on the host TP: the guest TP is virtualized through
   * the patched MRS/MSR tpidr_el0 trampolines (arch_enter registers the
   * initial value in the per-thread shadow). */

  /* The image (and any patched svc sites) was written with plain stores;
   * publish it to the instruction stream before the first fetch. */
  sys_icache_invalidate((void *)base, (size_t)(hi - lo));
#if defined(__aarch64__)
  /* AT_RANDOM/AT_PLATFORM/AT_EXECFN must be guest addresses. _run_linux_entry
   * reserves EOM_ENTRY_TOP_RESERVE (512) bytes at the top of the stack for
   * them, so copy the data there and repoint the auxv entries the trampoline
   * copies. */
  if (g_guest_stack_top) {
    enum { EOM_ENTRY_TOP_RESERVE = 512 };
    uint8_t *area = (uint8_t *)g_guest_stack_top - EOM_ENTRY_TOP_RESERVE;
    memcpy(area, aux_random, 16);
    memcpy(area + 16, "aarch64", 8);
    const char *execfn = g_guest_elf ? g_guest_elf : guest_argv[0];
    snprintf((char *)area + 24, EOM_ENTRY_TOP_RESERVE - 24, "%s", execfn ? execfn : "");
    for (size_t k = 0; auxv[k]; k += 2) {
      if (auxv[k] == 25) auxv[k + 1] = (uint64_t)(uintptr_t)area;
      if (auxv[k] == 15) auxv[k + 1] = (uint64_t)(uintptr_t)(area + 16);
      if (auxv[k] == 31) auxv[k + 1] = (uint64_t)(uintptr_t)(area + 24);
    }
  }
#endif
  if (getenv("EOM_DEMAND_STACK") && g_guest_stack_top)
    eom_demand_guard((uint8_t *)g_guest_stack_top - 16ULL * 1024 * 1024,
                     (size_t)(16ULL * 1024 * 1024 - 0x10000),
                     PROT_READ | PROT_WRITE);
  arch_set_auxv((uint64_t)base + eh.e_phoff, eh.e_phentsize, eh.e_phnum,
                (uint64_t)base + (eh.e_entry - lo));
  if (getenv("EOM_JIT_WRITE_OPEN") && pthread_jit_write_protect_supported_np())
    eom_jit_protect(0);
  void *entry = has_interp ? (void *)interp_entry
                           : (void *)((uint8_t *)base + (eh.e_entry - lo));
  /* Diagnostic: hardware watchpoint on an absolute guest address from the
   * very start of the guest lifetime. */
  if (getenv("EOM_HW_WATCH_ADDR")) {
    extern __thread int g_hw_watch_on;
    extern __thread uintptr_t g_hw_watch_at;
    uintptr_t wa = (uintptr_t)strtoull(getenv("EOM_HW_WATCH_ADDR"), NULL, 0);
    if (wa && eom_hw_watch(wa) == 0) {
      g_hw_watch_on = 1;
      g_hw_watch_at = wa;
      fprintf(stderr, "[HW-WATCH] armed %#llx from start\n",
              (unsigned long long)wa);
    }
  }
  /* Diagnostic: keep the sem_t pointer field page read-only for the whole
   * guest lifetime, so the first write (wherever it happens) faults. */
  if (getenv("EOM_GUARD_SEM_ADDR")) {
    uintptr_t a = (uintptr_t)strtoull(getenv("EOM_GUARD_SEM_ADDR"), NULL, 0);
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    if (a && mprotect((void *)(a & ~(uintptr_t)(pg - 1)), 2 * pg,
                      PROT_READ) == 0)
      fprintf(stderr, "[GUARD] armed at %#llx\n", (unsigned long long)a);
  }
  title_apply(guest_title);
  {
    const char *hwa = getenv("EOM_HW_WATCH_ABS");
    if (hwa) {
      uint64_t hoff = strtoull(hwa, NULL, 0);
      if (hoff >= lo && hoff < hi) {
        uintptr_t hva = (uintptr_t)base + (hoff - lo);
        int hr = eom_hw_watch(hva);
        /* Register the slot with the crash handler so it steps over the
         * watched store and re-arms instead of treating SIGTRAP as fatal. */
        if (hr == 0) {
          extern __thread int g_hw_watch_on;
          extern __thread uintptr_t g_hw_watch_at;
          g_hw_watch_on = 1;
          g_hw_watch_at = hva;
        }
        fprintf(stderr, "[HW-WATCH] armed %#llx rc=%d\n",
                (unsigned long long)hva, hr);
#if defined(__x86_64__)
        const char *hwe = getenv("EOM_HW_WATCH_EXTRA");
        if (hwe) {
          uint64_t off2 = strtoull(hwe, NULL, 0);
          if (off2 >= lo && off2 < hi) {
            uintptr_t va2 = (uintptr_t)base + (off2 - lo);
            int hr2 = eom_hw_watch_extra(va2);
            fprintf(stderr, "[HW-WATCH] armed2 %#llx rc=%d\n",
                    (unsigned long long)va2, hr2);
          }
        }
#endif
      }
    }
  }
  {
    extern void eom_sys_materialize(void);
    /* /sys is built on first access by map_guest_path_at, which skips the
     * ~200 ms tree build for the many guests that never read it.
     * EOM_SYS_EAGER=1 keeps the old eager behaviour; it runs here, with all
     * the loader state initialized, because an early build in init_proc_fs
     * can fail on state it depends on. */
    if (getenv("EOM_SYS_EAGER"))
      eom_sys_materialize();
  }
  {
    /* Diagnostico: torna somente-leitura a pagina de um endereco do convidado
     * para capturar o PC do primeiro escritor (usado no caso do cc1). */
    const char *ga = getenv("EOM_RO_GUARD_ADDR");
    if (ga && *ga) {
      size_t pg = (size_t)sysconf(_SC_PAGESIZE);
      uintptr_t ad = (uintptr_t)strtoull(ga, NULL, 0) & ~(uintptr_t)(pg - 1);
      if (mprotect((void *)ad, pg, PROT_READ) != 0)
        fprintf(stderr, "[!] guard RO %#lx: %s\n", (unsigned long)ad,
                strerror(errno));
      else if (elfonmac_verbose)
        fprintf(stderr, "[+] guard RO em %#lx\n", (unsigned long)ad);
    }
  }
  arch_enter(entry, guest_argc, guest_argv);
  return 0;
}
