/* Runtime diagnostic threads, extracted from loader.c. */
#include "eom/core/loader/runtime_diag.h"

#include "eom/elfonmac.h"

#include <errno.h>
#include <limits.h>
#include <libproc.h>
#include <mach/arm/thread_status.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#if defined(__aarch64__) || defined(__arm64__)
/* Bounded read of a possibly unmapped frame-chain address; never dereference
 * a faulting pointer directly from a diagnostic thread. */
static int diag_read(uint64_t address, void *out, size_t size) {
  mach_vm_size_t copied = 0;
  if (!address || size > UINT64_MAX - address)
    return 0;
  return mach_vm_read_overwrite(mach_task_self(), address, size,
                               (mach_vm_address_t)(uintptr_t)out,
                               &copied) == KERN_SUCCESS && copied == size;
}
#endif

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

void *eom_progress_thread(void *arg) {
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

void *eom_spin_dump_thread(void *arg) {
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
          if (!diag_read(fp, pair, sizeof(pair)))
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

void *eom_watchdog_thread(void *arg) {
  pthread_setname_np("eom-watchdog");
  long secs = (long)(intptr_t)arg;
  struct timespec remaining={.tv_sec=secs,.tv_nsec=0};
  while(nanosleep(&remaining,&remaining)<0&&errno==EINTR){}
  _exit(124);
  return NULL;
}

