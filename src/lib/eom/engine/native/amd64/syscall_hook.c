#include <limits.h>
/*
 * src/core/arch/amd64/syscall_hook.c
 *
 * Camada JIT x86-64.  Cada `syscall' (0F 05) do binario Linux e trocada por
 * um salto de 5 bytes para um trampoline gerado em codigo.  O trampoline:
 *
 *   1. salva TODOS os GPRs + RFLAGS + RSP do convidado;
 *   2. troca RSP para uma stack exclusiva do macOS (hook stack);
 *   3. chama hook_syscall_dispatch() em ABI C do macOS;
 *   4. restaura TODO o estado menos RAX (resultado da syscall);
 *   5. volta para a stack do convidado e retoma a execucao.
 *
 * Nenhum codigo assembly e escrito a mao: as instrucoes sao emitidas como
 * bytes por este arquivo C.
 */
#define _GNU_SOURCE
#define _XOPEN_SOURCE 700

#include "eom/elf.h"
#include "eom/elfonmac.h"
#include "eom/fs_ldt.h"
#include "eom/aot_cache.h"
#include "eom/guest_iov.h"
#include "eom/guest_limits.h"
#include "eom/native_thread_reaper.h"
#include "eom/guest_stack.h"
#include "eom/guest_x86_emit.h"
#include "eom/guest_x86_hook_stack.h"
#include "eom/guest_trap.h"
#include "eom/guest_vm.h"
#include "eom/bind/libc/libc_stub.h"
#include "eom/linuxfs.h"
#include "eom/threading.h"
#include "eom/opengl.h"
#include "eom/opencl_bridge.h"
#include "eom/openal_bridge.h"
#include "eom/vulkan_bridge.h"
#include "eom/video_bridge.h"
#include "eom/bind/graphics/vulkan_native_bridge.h"
#include "eom/nethelper.h"
extern int dumphelper(const char*,int,char**);
extern int64_t elf_x11_call(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
#include <capstone/capstone.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/thread_act.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <sys/uio.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <ucontext.h>

#ifndef MAP_ANON
#define MAP_ANON 0x1000
#endif

static void die(const char *msg);

/* ------------------------------------------------------------------ */
/*  Registros salvos pelo trampoline (offsets sao fixos)               */
/* ------------------------------------------------------------------ */
typedef struct {
  uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp, rsp;
  uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
  uint64_t rflags;
  uint64_t rip;
} amd64_regs_t;

/* ------------------------------------------------------------------ */
/*  Syscalls use direct jumps only.  INT3 remains solely for TLS       */
/*  fixups that have no safe direct window, never for a syscall.       */
/* ------------------------------------------------------------------ */
static long hook_syscall_dispatch(amd64_regs_t *r);
static uint8_t *build_trampoline(uint64_t hook_stack, uint64_t ret,
                                 const uint8_t *tail, size_t tail_len);

static uintptr_t g_hw_watch_addr; /* watchpoint de debug (EOM_HW_WATCH) */
static uintptr_t g_hw_watch_addr2; /* segundo slot (DR1) */

/* TLS-only site registry.  Syscall rewriting never publishes entries. */
#define MAX_TRAP_SITES 262144
static struct eom_trap_site trap_sites[MAX_TRAP_SITES];
static int n_trap_sites;

/* Step-guard diagnostic: a read-only page is made writable for one
 * instruction at a time so every writer and the written value are logged. */
uintptr_t eom_step_guard_slot;
uintptr_t eom_step_writer_pc;
int eom_step_guard_active;

/* Debug-trap diagnostic: an int3 at a guest instruction logs the saved
 * registers, then single-steps the original instruction and re-arms. */
#define EOM_DBG_MAX 4
static uintptr_t g_dbg_site[EOM_DBG_MAX];
static uint8_t g_dbg_orig[EOM_DBG_MAX][8];
static int g_dbg_active[EOM_DBG_MAX];
static int g_dbg_mode[EOM_DBG_MAX];
static int g_dbg_step = -1;
void eom_x86_debug_trap(uintptr_t site, int id, int mode) {
  if (!site || id < 0 || id >= EOM_DBG_MAX || g_dbg_active[id])
    return;
  size_t pg = (size_t)getpagesize();
  if (mprotect((void *)(site & ~(uintptr_t)(pg - 1)), pg,
               PROT_READ | PROT_WRITE | PROT_EXEC)) {
    fprintf(stderr, "[DBGTRAP] mprotect: %s\n", strerror(errno));
    return;
  }
  memcpy(g_dbg_orig[id], (void *)site, 8);
  g_dbg_site[id] = site;
  g_dbg_mode[id] = mode;
  g_dbg_active[id] = 1;
  ((uint8_t *)site)[0] = 0xCC;
  __builtin___clear_cache((char *)site, (char *)site + 1);
  fprintf(stderr, "[DBGTRAP] armed id=%d site=%#lx orig=%02x\n", id,
          (unsigned long)site, g_dbg_orig[id][0]);
}

/* Diagnostic: break at one musl relocation store and log/write it in C. */
static uintptr_t g_got_trace_site, g_got_trace_slot;
static int g_got_trace_on;
void eom_x86_trace_got(uintptr_t site, uintptr_t slot) {
  if (!site || !slot)
    return;
  size_t pg = (size_t)getpagesize();
  uintptr_t page = site & ~(uintptr_t)(pg - 1);
  if (mprotect((void *)page, pg, PROT_READ | PROT_WRITE | PROT_EXEC)) {
    fprintf(stderr, "[GOT-TRACE] mprotect %#lx: %s\n", (unsigned long)page,
            strerror(errno));
    return;
  }
  g_got_trace_site = site;
  g_got_trace_slot = slot;
  uint8_t *p = (uint8_t *)site;
  p[0] = 0xCC;
  p[1] = p[2] = p[3] = p[4] = 0x90;
  __builtin___clear_cache((char *)p, (char *)p + 5);
  g_got_trace_on = 1;
  fprintf(stderr, "[GOT-TRACE] armed site=%#lx slot=%#lx\n", (unsigned long)site,
          (unsigned long)slot);
}

static void trap_handler(int sig, siginfo_t *si, void *ctx) {
  ucontext_t *uc = (ucontext_t *)ctx;
  x86_thread_state64_t *sc = uc && uc->uc_mcontext ? &uc->uc_mcontext->__ss : NULL;
  const enum eom_trap_kind kind = EOM_TRAP_X86_INT3;
  int synchronous = sig == SIGTRAP && si && si->si_code == TRAP_BRKPT;
  if (sc && g_dbg_step >= 0 && (sc->__rflags & 0x100)) {
    int id = g_dbg_step;
    ((uint8_t *)g_dbg_site[id])[0] = 0xCC;
    __builtin___clear_cache((char *)g_dbg_site[id], (char *)g_dbg_site[id] + 1);
    sc->__rflags &= ~UINT64_C(0x100);
    g_dbg_step = -1;
    return;
  }
  for (int id = 0; sc && id < EOM_DBG_MAX; id++) {
    if (!g_dbg_active[id] || sc->__rip != g_dbg_site[id] + 1)
      continue;
    static int hits;
    if (g_dbg_mode[id] == 1) {
      /* getopt_long entry: rdi=argc, rsi=argv, rdx=optstring, rcx=longopts. */
      uintptr_t opts = (uintptr_t)sc->__rcx;
      fprintf(stderr, "[LONGOPTS] ptr=%#llx argc=%lld argv=%#llx optstring=%#llx\n",
              (unsigned long)opts, (long long)sc->__rdi,
              (unsigned long long)sc->__rsi, (unsigned long long)sc->__rdx);
      if (opts > 0x10000) {
        for (int k = 0; k < 12; k++) {
          uint64_t e[4] = {0};
          mach_vm_size_t got = 0;
          if (mach_vm_read_overwrite(mach_task_self(), opts + (uintptr_t)k * 32, 32,
                                     (mach_vm_address_t)(uintptr_t)e,
                                     &got) != KERN_SUCCESS || got != 32)
            break;
          fprintf(stderr,
                  "[LONGOPTS] [%d] name=%#llx has_arg=%lld flag=%#llx val=%lld\n",
                  k, (unsigned long long)e[0], (long long)(int)e[1],
                  (unsigned long long)e[2], (long long)(int)e[3]);
        }
      }
    } else if (hits++ < 300) {
      fprintf(stderr, "[DBGTRAP] id=%d r12=%#llx r15=%#llx rsp=%#llx\n", id,
              (unsigned long long)sc->__r12, (unsigned long long)sc->__r15,
              (unsigned long long)sc->__rsp);
    }
    ((uint8_t *)g_dbg_site[id])[0] = g_dbg_orig[id][0];
    __builtin___clear_cache((char *)g_dbg_site[id], (char *)g_dbg_site[id] + 1);
    /* Re-execute the whole original instruction, not its second byte. */
    sc->__rip = g_dbg_site[id];
    sc->__rflags |= UINT64_C(0x100);
    g_dbg_step = id;
    return;
  }
  if (sc && eom_step_guard_active && (sc->__rflags & 0x100)) {
    uint64_t val = 0;
    memcpy(&val, (void *)eom_step_guard_slot, sizeof(val));
    fprintf(stderr, "[STEP-GUARD] writer=%#llx addr=%#lx value=%#llx\n",
            (unsigned long long)eom_step_writer_pc,
            (unsigned long)eom_step_guard_slot, (unsigned long long)val);
    sc->__rflags &= ~UINT64_C(0x100);
    size_t pg = (size_t)getpagesize();
    mprotect((void *)(eom_step_guard_slot & ~(uintptr_t)(pg - 1)), pg, PROT_READ);
    eom_step_guard_active = 0;
    return;
  }
  if (sc && g_got_trace_on && sc->__rip == g_got_trace_site + 1) {
    /* Emulates the musl store `mov %rcx,0x8(%rax,%r13)'. */
    uintptr_t dest = (uintptr_t)sc->__rax + (uintptr_t)sc->__r13 + 8;
    static int hits;
    if (dest == g_got_trace_slot)
      fprintf(stderr,
              "[GOT-TRACE] slot write value=%#llx rax=%#llx r13=%#llx rcx=%#llx\n",
              (unsigned long long)sc->__rcx, (unsigned long long)sc->__rax,
              (unsigned long long)sc->__r13, (unsigned long long)sc->__rcx);
    else if (hits < 8)
      fprintf(stderr, "[GOT-TRACE] hit dest=%#lx value=%#llx\n",
              (unsigned long)dest, (unsigned long long)sc->__rcx);
    hits++;
    memcpy((void *)dest, &sc->__rcx, sizeof(sc->__rcx));
    sc->__rip = g_got_trace_site + 5;
    return;
  }
  if (sc && synchronous) {
    int n = __atomic_load_n(&n_trap_sites, __ATOMIC_ACQUIRE);
    uintptr_t target = eom_trap_lookup(trap_sites, (size_t)n, kind, sc->__rip);
    if (target) {
      sc->__rip = target;
      return;
    }
  }
  /* Unknown breakpoints are not TLS operations. Preserve debug handling. */
  if (sc && g_hw_watch_addr) {
    static int whits;
    uintptr_t hoff = 0;
    const char *hm = eom_module_name((uintptr_t)sc->__rip, &hoff);
    uint64_t val = 0, val2 = 0;
    memcpy(&val, (void *)g_hw_watch_addr, sizeof(val));
    if (g_hw_watch_addr2)
      memcpy(&val2, (void *)g_hw_watch_addr2, sizeof(val2));
    int rrc = -1, rrc2 = -1;
    if (whits < 40) {
      rrc = eom_hw_watch(g_hw_watch_addr);
      if (g_hw_watch_addr2)
        rrc2 = eom_hw_watch_extra(g_hw_watch_addr2);
    } else {
      eom_hw_watch_clear();
    }
    uintptr_t v2off = 0;
    const char *v2mod = g_hw_watch_addr2 ? eom_module_name((uintptr_t)val2, &v2off) : NULL;
    fprintf(stderr,
            "[HW-WATCH] #%d writer rip=%s+%#llx addr=%#llx value=%#llx "
            "v2=%#llx(%s+%#llx) rax=%#llx rcx=%#llx rearm=%d/%d\n",
            whits, hm ? hm : "?", (unsigned long long)hoff,
            (unsigned long long)g_hw_watch_addr, (unsigned long long)val,
            (unsigned long long)val2, v2mod ? v2mod : "?",
            (unsigned long long)v2off, (unsigned long long)sc->__rax,
            (unsigned long long)sc->__rcx, rrc, rrc2);
    whits++;
    return;
  }
  struct sigaction sa = {0};
  sa.sa_handler = SIG_DFL;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTRAP, &sa, NULL);
  raise(SIGTRAP);
}

/* Preserve the TLS breakpoint handler across in-process exec. */
int eom_x86_tls_trap_handler_active(void) {
  struct sigaction cur;
  if (sigaction(SIGTRAP, NULL, &cur))
    return 0;
  return (cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == trap_handler;
}

static void install_tls_trap_handler(void) {
  /* TLS fixups still require synchronous breakpoints. */
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGTRAP);
  if (sigprocmask(SIG_UNBLOCK, &set, NULL))
    die("unblock TLS breakpoint signal");
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = trap_handler;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  if (sigaction(SIGTRAP, &sa, NULL))
    die("install SIGTRAP handler");
}

/* Publish a TLS site that will be entered through INT3. */
static size_t g_tls_traps;
static void register_tls_trap(uint8_t *site, uint8_t *entry) {
  if (n_trap_sites >= MAX_TRAP_SITES)
    die("TLS trap capacity exhausted");
  trap_sites[n_trap_sites] = (struct eom_trap_site){
      (uintptr_t)site, (uintptr_t)entry, EOM_TRAP_X86_INT3};
  __atomic_add_fetch(&n_trap_sites, 1, __ATOMIC_RELEASE);
  g_tls_traps++;
  site[0] = 0xCC;
  site[1] = 0x90;
}

/* ------------------------------------------------------------------ */
/*  JIT                                                                */
/* ------------------------------------------------------------------ */
#define JIT_SIZE (256 * 1024 * 1024)
#define TRAMP_SIZE EOM_X86_TRAMP_CAP

static void die(const char *msg) {
  perror(msg);
  exit(1);
}

static uint64_t g_last_tail_addr; /* cauda copiada dentro da trampoline */

/* Instruction boundaries of the current segment, recorded by the linear
 * scan in collect_code_info().  A backward patch may only start on one of
 * these (or it would overwrite half of an instruction).  NULL when the scan
 * did not run (AOT cache hit). */
static uint64_t *insn_starts;
static size_t n_insn_starts, insn_starts_cap;

static int cmp_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return x < y ? -1 : x > y;
}
static void insn_starts_reset(void) {
  free(insn_starts);
  insn_starts = NULL;
  n_insn_starts = insn_starts_cap = 0;
}
static void insn_starts_add(uint64_t addr) {
  if (n_insn_starts == insn_starts_cap) {
    size_t cap = insn_starts_cap ? insn_starts_cap * 2 : 8192;
    uint64_t *q = realloc(insn_starts, cap * sizeof(*q));
    if (!q)
      return;
    insn_starts = q;
    insn_starts_cap = cap;
  }
  insn_starts[n_insn_starts++] = addr;
}

typedef struct {
  uint64_t site;
  uint64_t tail_addr;
} direct_patch_t;
static direct_patch_t direct_patches[16384];
static int n_direct_patches;

uint8_t *jit_base; /* visivel para o handler de crash (debug) */
static uint8_t *jit_cur;
/* TLS do convidado e por thread do host (clone cria uma thread nova).
 * %fs e %gs tem bases independentes; o Darwin usa %gs para o TSD do
 * pthread, por isso os acessos %gs do convidado sao reescritos para a
 * base virtual. */
static __thread uint64_t guest_fs_base;
static __thread uint64_t guest_gs_base;

uint64_t elfonmac_get_fsbase(void) { return guest_fs_base; }
uint64_t elfonmac_get_gsbase(void) { return guest_gs_base; }
static __thread uint64_t tls_hook_stack;
static int hook_stack_leaf_enabled;

/* The trampoline cannot call C for the hook stack (the Mach-O TLV accessor
 * alone needs 576 bytes of stack and would clobber the interrupted code), so
 * it switches stacks with two moves through pthread TSD slots located once at
 * startup: `mov %rsp,%gs:save' / `mov %gs:hook,%rsp'.  On Darwin x86-64 the
 * TSD values live inline in the struct addressed by %gs:0; the %gs base is
 * not pthread_self() itself, so the scan is gs-relative. */
static pthread_key_t g_hook_tsd_key[2];
static pthread_once_t g_hook_tsd_once = PTHREAD_ONCE_INIT;

static void eom_hook_slot_discover(void) {
  if (pthread_key_create(&g_hook_tsd_key[0], NULL) ||
      pthread_key_create(&g_hook_tsd_key[1], NULL))
    return;
  uintptr_t s0 = (uintptr_t)0x5EEDF00DCAFEBEEFULL;
  uintptr_t s1 = (uintptr_t)0x5EEDF00DCAFEBEEEULL;
  if (pthread_setspecific(g_hook_tsd_key[0], (void *)s0) ||
      pthread_setspecific(g_hook_tsd_key[1], (void *)s1))
    return;
  for (int32_t off = 0; off < 0x8000; off += 8) {
    uintptr_t v = 0;
    __asm__ volatile("mov %%gs:(%1), %0" : "=r"(v) : "r"((uintptr_t)off));
    if (v == s0)
      eom_x86_hook_gs_hook = off;
    else if (v == s1)
      eom_x86_hook_gs_save = off;
  }
  pthread_setspecific(g_hook_tsd_key[0], NULL);
  pthread_setspecific(g_hook_tsd_key[1], NULL);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[HOOK] tsd hook=%#x save=%#x\n", eom_x86_hook_gs_hook,
            eom_x86_hook_gs_save);
}

static void eom_hook_slot_set(uint64_t stack) {
  if (eom_x86_hook_gs_hook < 0)
    return;
  uintptr_t value = (uintptr_t)stack;
  __asm__ volatile("mov %1, %%gs:(%0)" ::"r"((uintptr_t)eom_x86_hook_gs_hook),
                   "r"(value)
                   : "memory");
}

static void publish_hook_stack(uint64_t top) {
  if (hook_stack_leaf_enabled)
    eom_x86_hook_stack_set(top);
  pthread_once(&g_hook_tsd_once, eom_hook_slot_discover);
  eom_hook_slot_set(top);
  tls_hook_stack = top;
}

uint64_t elfonmac_get_hook_stack(void) { return tls_hook_stack; }

static size_t emit_hook_trampoline(uint8_t *dst, size_t cap, uintptr_t getter,
                                   uintptr_t dispatch, uint64_t context,
                                   unsigned result_slot, uintptr_t ret,
                                   const uint8_t *tail, size_t tail_len,
                                   uintptr_t *tail_pc, int int_only) {
  if (hook_stack_leaf_enabled)
    return int_only
               ? eom_x86_emit_leaf_int(dst, cap, (uintptr_t)eom_x86_hook_stack_leaf,
                                       dispatch, context, result_slot, ret, tail,
                                       tail_len, tail_pc)
               : eom_x86_emit_leaf(dst, cap, (uintptr_t)eom_x86_hook_stack_leaf,
                                   dispatch, context, result_slot, ret, tail,
                                   tail_len, tail_pc);
  return int_only
             ? eom_x86_emit_int(dst, cap, getter, dispatch, context,
                                result_slot, ret, tail, tail_len, tail_pc)
             : eom_x86_emit(dst, cap, getter, dispatch, context, result_slot,
                            ret, tail, tail_len, tail_pc);
}

/* A bridged guest signal handler can run while hook_syscall_dispatch owns a
 * frame on the hook stack; its nested trampolines need another stack or they
 * overwrite that frame. A SA_NODEFER handler can nest, so each scope gets a
 * slice of the thread's 1 MiB alternate region. */
static __thread uint64_t *tls_hook_alt;
static __thread int tls_hook_scope_depth;
uint64_t elfonmac_enter_hook_scope(void) {
  uint64_t saved = tls_hook_stack;
  if (!tls_hook_alt) {
    void *p = mmap(NULL, 1024 * 1024, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED)
      _exit(127); /* Never reuse an interrupted hook stack. */
    eom_native_thread_track_mapping(p, 1024 * 1024);
    tls_hook_alt = (uint64_t *)((uint8_t *)p + 1024 * 1024 - 256);
  }
  /* Reusing the last slice would overwrite a still-active signal hook.
   * Terminate rather than continue with corrupted guest or host state. */
  if (tls_hook_scope_depth >= 8)
    _exit(127);
  int depth = tls_hook_scope_depth++;
  publish_hook_stack((uint64_t)tls_hook_alt - (uint64_t)depth * (128 * 1024));
  return saved;
}
void elfonmac_leave_hook_scope(uint64_t saved) {
  if (tls_hook_scope_depth > 0)
    tls_hook_scope_depth--;
  publish_hook_stack(saved);
}


/* intervalo virtual original do ELF e o bias aplicado ao carregar */
static uint64_t img_vmin, img_vmax;
static int64_t img_bias;
static int img_is_dyn;

void arch_set_load_info(uint64_t vmin, uint64_t vmax, int64_t bias, int is_dyn) {
  img_vmin = vmin;
  img_vmax = vmax;
  img_bias = bias;
  img_is_dyn = is_dyn;
}

/* Endereco vindo do convidado pode ser virtual do ELF (imediato ainda nao
 * convertido) ou ja um ponteiro do host (derivado de rsp/TLS). */
int64_t guest_bias(void) { return img_bias; }
/* The libc stub needs the guest's argument registers; dispatch_frame()
 * publishes the current SysV frame for the duration of the hook. */
static __thread eom_amd64_arg_frame_t *tls_arg_frame;
void *eom_cur_frame(void) { return tls_arg_frame; }
/* Debug helper used by hook_futex diagnostics. */
uintptr_t eom_shadow_tp(uint64_t *last_msr_lr) {
  if (last_msr_lr) *last_msr_lr = 0;
  return guest_fs_base;
}

/* Hardware write watchpoint on x86-64 via DR0/DR7 (parity with the arm64
 * Mach debug-state implementation). */
int eom_hw_watch(uintptr_t addr) {
  x86_debug_state64_t ds;
  mach_msg_type_number_t cnt = x86_DEBUG_STATE64_COUNT;
  thread_t th = mach_thread_self();
  if (thread_get_state(th, x86_DEBUG_STATE64, (thread_state_t)&ds, &cnt) !=
      KERN_SUCCESS) {
    mach_port_deallocate(mach_task_self(), th);
    return -1;
  }
  ds.__dr0 = addr & ~7ULL;
  ds.__dr6 = 0;
  ds.__dr7 &= ~0xF0001ULL;                    /* L0 | RW0 | LEN0 */
  ds.__dr7 |= 0x1ULL | (0x1ULL << 16) | (0x2ULL << 18); /* enable, write, 8B */
  cnt = x86_DEBUG_STATE64_COUNT;
  int rc = thread_set_state(th, x86_DEBUG_STATE64, (thread_state_t)&ds, cnt);
  mach_port_deallocate(mach_task_self(), th);
  if (rc == KERN_SUCCESS) g_hw_watch_addr = addr & ~7ULL;
  return rc == KERN_SUCCESS ? 0 : -1;
}
int eom_hw_watch_extra(uintptr_t addr) {
  x86_debug_state64_t ds;
  mach_msg_type_number_t cnt = x86_DEBUG_STATE64_COUNT;
  thread_t th = mach_thread_self();
  if (thread_get_state(th, x86_DEBUG_STATE64, (thread_state_t)&ds, &cnt) !=
      KERN_SUCCESS) {
    mach_port_deallocate(mach_task_self(), th);
    return -1;
  }
  ds.__dr1 = addr & ~7ULL;
  ds.__dr6 = 0;
  ds.__dr7 &= ~0xF00004ULL;                   /* L1 | RW1 | LEN1 */
  ds.__dr7 |= 0x4ULL | (0x1ULL << 20) | (0x2ULL << 22);
  cnt = x86_DEBUG_STATE64_COUNT;
  int rc = thread_set_state(th, x86_DEBUG_STATE64, (thread_state_t)&ds, cnt);
  mach_port_deallocate(mach_task_self(), th);
  if (rc == KERN_SUCCESS) g_hw_watch_addr2 = addr & ~7ULL;
  return rc == KERN_SUCCESS ? 0 : -1;
}
int eom_hw_watch_clear(void) {
  x86_debug_state64_t ds;
  mach_msg_type_number_t cnt = x86_DEBUG_STATE64_COUNT;
  thread_t th = mach_thread_self();
  if (thread_get_state(th, x86_DEBUG_STATE64, (thread_state_t)&ds, &cnt) !=
      KERN_SUCCESS) {
    mach_port_deallocate(mach_task_self(), th);
    return -1;
  }
  ds.__dr0 = 0;
  ds.__dr1 = 0;
  ds.__dr7 &= ~0xF0005ULL;
  g_hw_watch_addr = 0;
  g_hw_watch_addr2 = 0;
  cnt = x86_DEBUG_STATE64_COUNT;
  int rc = thread_set_state(th, x86_DEBUG_STATE64, (thread_state_t)&ds, cnt);
  mach_port_deallocate(mach_task_self(), th);
  return rc == KERN_SUCCESS ? 0 : -1;
}

uint64_t guest_to_host(uint64_t a) {
  if (!img_bias)
    return a;
  /* ET_DYN guests are fully relocated at runtime: every address the guest
   * passes is already a host address. Rebasing one that happens to fall in
   * [0, vmax) would corrupt pointers into low mappings (a DSO loaded below
   * the PIE image, for example). Only ET_EXEC images carry unrelocated
   * absolute references that need the bias. */
  if (img_is_dyn)
    return a;
  uint64_t lo = img_vmin + (uint64_t)img_bias;
  uint64_t hi = img_vmax + (uint64_t)img_bias + 0x10000;
  if (a >= lo && a < hi)
    return a; /* ja e ponteiro do host */
  uint64_t b = a + (uint64_t)img_bias;
  /* Uma alocacao anonima do convidado pode cair abaixo da imagem; nesse caso
   * `a` ja e um endereco do host e nao deve receber o bias. */
  if (b >= lo && b < hi &&
      !eom_vm_query((void *)(uintptr_t)a, NULL, NULL, NULL, NULL, NULL))
    return b; /* endereco virtual do ELF */
  return a;
}

#define MAX_EXEC_RANGES 64
typedef struct {
  uint64_t addr;
  size_t size;
} exec_range_t;
static exec_range_t exec_ranges[MAX_EXEC_RANGES];
static int n_exec_ranges;

static uint64_t aux_phdr, aux_phent, aux_phnum, aux_entry;
static const char **guest_argv_global;
static int guest_argc_global;

void arch_get_guest_args(const char ***argv, int *argc) {
  if (argv) *argv = guest_argv_global;
  if (argc) *argc = guest_argc_global;
}

void arch_set_auxv(uint64_t phdr, uint64_t phent, uint64_t phnum,
                   uint64_t entry) {
  aux_phdr = phdr;
  aux_phent = phent;
  aux_phnum = phnum;
  aux_entry = entry;
}

#define MAX_IMM_ADDRS 16384
static uint64_t imm_addrs[MAX_IMM_ADDRS];
static int n_imm_addrs;

void arch_add_imm_addr(uint64_t vaddr) {
  if (n_imm_addrs < MAX_IMM_ADDRS)
    imm_addrs[n_imm_addrs++] = vaddr;
}

#define MAX_FS_ADDRS 32768
static uint64_t fs_addrs[MAX_FS_ADDRS];
static int n_fs_addrs;
static uint64_t gs_addrs[MAX_FS_ADDRS];
static int n_gs_addrs;

void arch_add_fs_addr(uint64_t vaddr) {
  if (n_fs_addrs < MAX_FS_ADDRS)
    fs_addrs[n_fs_addrs++] = vaddr;
}
void arch_add_gs_addr(uint64_t vaddr) {
  if (n_gs_addrs < MAX_FS_ADDRS)
    gs_addrs[n_gs_addrs++] = vaddr;
}

void arch_reset_isa_lists(void) {
  n_fs_addrs = 0;
  n_gs_addrs = 0;
  n_imm_addrs = 0;
}

void arch_add_exec_range(uint64_t addr, size_t size) {
  if (n_exec_ranges < MAX_EXEC_RANGES && size) {
    exec_ranges[n_exec_ranges].addr = addr;
    exec_ranges[n_exec_ranges].size = size;
    n_exec_ranges++;
  }
}

void arch_reset_exec_ranges(void) { n_exec_ranges = 0; }

int arch_is_exec_addr(uint64_t vaddr) {
  for (int i = 0; i < n_exec_ranges; i++)
    if (vaddr >= exec_ranges[i].addr &&
        vaddr < exec_ranges[i].addr + exec_ranges[i].size)
      return 1;
  return 0;
}

static void init_jit(void) {
  if (jit_base)
    return;
  /*
   * Geramos o codigo em RW e, depois de todos os patches, viramos RX com
   * mprotect(). Isto evita depender de entitlement de JIT do hardened
   * runtime (MAP_JIT + pthread_jit_write_protect_np falha sem assinatura).
   */
  jit_base = mmap(NULL, JIT_SIZE, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANON, -1, 0);
  if (jit_base == MAP_FAILED) {
    perror("mmap jit");
    exit(1);
  }
  jit_cur = jit_base;
  if (getenv("EOM_DEBUG_SITES"))
    fprintf(stderr, "[TRAMP] region %p-%p\n", (void *)jit_base,
            (void *)(jit_base + JIT_SIZE));
}

/* ------------------------------------------------------------------ */
/*  Emissor de bytes                                                   */
/* ------------------------------------------------------------------ */
typedef struct {
  uint8_t *base, *p;
  uint8_t *ref[16]; /* campos disp32 a resolver */
  int ref_slot[16]; /* 0=rax, 1=rsp, 2=rsp salvo, 3=hook stack */
  int nref;
} emitter;

static void e8(emitter *e, uint8_t b) { *e->p++ = b; }
static void e32(emitter *e, uint32_t v) { memcpy(e->p, &v, 4); e->p += 4; }
static void e64(emitter *e, uint64_t v) { memcpy(e->p, &v, 8); e->p += 8; }

int arch_machine(void) { return EM_X86_64; }

/* ------------------------------------------------------------------ */
/*  clone(): thread do host entrando no convidado com stack propria.   */
/* ------------------------------------------------------------------ */
typedef struct {
  amd64_regs_t regs;
  uint64_t stack, tls, gs;
  int set_tls,tid;
  int *ctid;
  unsigned long flags;
  pthread_mutex_t gate;
} clone_ctx_t;
extern __thread int g_in_guest_thread,g_guest_tid;
extern __thread int *g_clear_child_tid;
extern void eom_register_guest_tid(int tid,pthread_t th);

static void *clone_child(void *arg) {
  clone_ctx_t *start=arg;
  pthread_mutex_lock(&start->gate);
  pthread_mutex_unlock(&start->gate);
  clone_ctx_t saved={.regs=start->regs,.stack=start->stack,.tls=start->tls,
                     .gs=start->gs,
                     .set_tls=start->set_tls,.tid=start->tid,.ctid=start->ctid,
                     .flags=start->flags};
  pthread_mutex_destroy(&start->gate);free(start);
  clone_ctx_t *c=&saved;
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr,
            "[THRDBG] child tid=%d rip=%#llx stack=%#llx tls=%#llx flags=%#lx\n",
            c->tid, (unsigned long long)c->regs.rip,
            (unsigned long long)c->stack, (unsigned long long)c->tls,
            c->flags);
  g_in_guest_thread=1;g_guest_tid=c->tid;
  if(c->flags&0x00200000UL)g_clear_child_tid=c->ctid;
  if((c->flags&0x01000000UL)&&c->ctid)
    __atomic_store_n(c->ctid,c->tid,__ATOMIC_RELEASE);
  guest_fs_base=c->tls;
  guest_gs_base=c->gs;
  /* cada thread convidada tem a sua propria hook stack */
  void *hs = mmap(NULL, 1024 * 1024, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANON, -1, 0);
  if(hs==MAP_FAILED)os_exit(127);
  eom_native_thread_track_mapping(hs, 1024 * 1024);
  publish_hook_stack((uint64_t)hs + 1024 * 1024 - 256);
  uint64_t stack = guest_to_host(c->stack);
  /* Linux deixa o filho com rsp = stack (o __clone da musl ja gravou o
   * argumento no topo). Nao realinhe: o `pop %rdi' seguinte espera esse
   * endereco exato. */
  uint64_t *sp = (uint64_t *)(uintptr_t)stack;
  *--sp = c->regs.rip; /* `ret` apos os pops */
  uint64_t regs[15] = {0, c->regs.rbx, c->regs.rcx, c->regs.rdx,
                       c->regs.rsi, c->regs.rdi, c->regs.rbp, c->regs.r8,
                       c->regs.r9,  c->regs.r10, c->regs.r11, c->regs.r12,
                       c->regs.r13, c->regs.r14, c->regs.r15};
  for (int i = 14; i >= 0; i--)
    *--sp = regs[i];
  if (getenv("EOM_DEBUG_EXEC")) {
    fprintf(stderr, "[THRDBG] sp=%p:", (void *)sp);
    for (int i = 0; i < 16; i++)
      fprintf(stderr, " %#llx", (unsigned long long)sp[i]);
    fprintf(stderr, "\n");
  }
  __asm__ volatile(
      "mov %0, %%rsp\n\t"
      "pop %%rax\n\tpop %%rbx\n\tpop %%rcx\n\tpop %%rdx\n\t"
      "pop %%rsi\n\tpop %%rdi\n\tpop %%rbp\n\t"
      "pop %%r8\n\tpop %%r9\n\tpop %%r10\n\tpop %%r11\n\t"
      "pop %%r12\n\tpop %%r13\n\tpop %%r14\n\tpop %%r15\n\tret"
      : : "r"(sp) : "memory");
  __builtin_unreachable();
}

static long do_clone(amd64_regs_t *r,long flags,long stack,long ptid,long ctid,long tls) {
  if (flags & EOM_CLONE_NAMESPACE_FLAGS)
    return -38; /* ENOSYS: guest namespaces are unavailable */
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] clone flags=%#lx stack=%#lx ptid=%#lx ctid=%#lx tls=%#lx\n",
            (unsigned long)flags, (unsigned long)stack, (unsigned long)ptid,
            (unsigned long)ctid, (unsigned long)tls);
  if (!(flags & 0x10000)) {
    /* CLONE_VFORK: o pai tem de esperar o filho executar/exec, como no
     * hook_clone do arm64 (pipe CLOEXEC: fecha no exec ou na saida). */
    int is_vfork = (flags & 0x4000UL) != 0;
    int vf_pipe[2] = {-1, -1};
    if (is_vfork && pipe(vf_pipe) != 0)
      vf_pipe[0] = vf_pipe[1] = -1;
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[VFORK] before r12=%#llx rsp=%#llx rip=%#llx vfork=%d\n",
              (unsigned long long)r->r12, (unsigned long long)r->rsp,
              (unsigned long long)r->rip, is_vfork);
    long fp = hook_fork_safe();
    if (fp == 0) {
      /* The kernel would leave the child on the stack musl's __clone set
       * up (it pops the child argument from there). Our trampoline restores
       * rsp from the saved slot, so point that slot at the child stack. */
      if (is_vfork && stack)
        r->rsp = (uint64_t)stack;
      if (vf_pipe[0] >= 0) {
        close(vf_pipe[0]);
        int high = fcntl(vf_pipe[1], F_DUPFD_CLOEXEC, 900);
        close(vf_pipe[1]);
        (void)high;
      }
      if (getenv("EOM_DEBUG_EXEC"))
        fprintf(stderr, "[VFORK] child r12=%#llx rsp=%#llx rip=%#llx\n",
                (unsigned long long)r->r12, (unsigned long long)r->rsp,
                (unsigned long long)r->rip);
      return 0;
    }
    if (fp > 0 && vf_pipe[0] >= 0) {
      close(vf_pipe[1]);
      char ch;
      while (read(vf_pipe[0], &ch, 1) < 0 && errno == EINTR) {}
      close(vf_pipe[0]);
    }
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[VFORK] parent child=%ld r12=%#llx rsp=%#llx\n", fp,
              (unsigned long long)r->r12, (unsigned long long)r->rsp);
    return fp;
  }
  /* Threads are enabled by default; EOM_NO_THREADS is a diagnostic opt-out
   * (mirrors the arm64 hook_clone). */
  if (getenv("EOM_NO_THREADS")) return -11; /* EAGAIN */
  if (!stack) return -22;
  if((flags&0x00100000UL)&&!ptid)return -14;
  if((flags&0x01200000UL)&&!ctid)return -14;
  if (eom_thread_reserve()) return -11;
  clone_ctx_t *c = calloc(1, sizeof(*c));
  if (!c) { eom_thread_refund(); return -12; }
  c->regs = *r;
  c->stack = (uint64_t)stack;
  c->set_tls = (flags & 0x80000) != 0; /* CLONE_SETTLS */
  c->gs = guest_gs_base; /* the GS base is per thread and inherited */
  c->tls=c->set_tls?guest_to_host((uint64_t)tls):guest_fs_base;
  c->flags=(unsigned long)flags;
  c->ctid=(int *)(uintptr_t)guest_to_host((uint64_t)ctid);
  int guest_tid=eom_allocate_guest_tid();c->tid=guest_tid;
  if(pthread_mutex_init(&c->gate,NULL)){
    free(c);eom_thread_refund();return -11;
  }
  pthread_mutex_lock(&c->gate);
  pthread_t tid;
  if(pthread_create(&tid,NULL,clone_child,c)){
    pthread_mutex_unlock(&c->gate);pthread_mutex_destroy(&c->gate);
    free(c);eom_thread_refund();return -11;
  }
  eom_register_guest_tid(guest_tid,tid);
  if(flags&0x00100000UL)
    __atomic_store_n((int *)(uintptr_t)guest_to_host((uint64_t)ptid),guest_tid,__ATOMIC_RELEASE);
  /* The exit reaper joins this host worker before freeing its stacks. */
  pthread_mutex_unlock(&c->gate);
  return guest_tid;
}
/* clone3: struct clone_args -> do_clone (mesma trampoline do clone). */
static long do_clone3(amd64_regs_t *r, uint64_t uargs, uint64_t size) {
  if (!uargs) return -14; /* EFAULT */
  if (size < 64) return -22; /* EINVAL */
  if (size > 4096) return -7; /* E2BIG */
  const void *src = (const void *)(uintptr_t)guest_to_host(uargs);
  if (!eom_proc_vm_addr_ok((uintptr_t)src, (size_t)size, 0)) return -14;
  struct {
    uint64_t flags, pidfd, child_tid, parent_tid, exit_signal;
    uint64_t stack, stack_size, tls, set_tid, set_tid_size, cgroup;
  } ca;
  memset(&ca, 0, sizeof(ca));
  memcpy(&ca, src, size < sizeof(ca) ? (size_t)size : sizeof(ca));
  for (size_t i = sizeof(ca); i < size; i++)
    if (((const unsigned char *)src)[i]) return -7; /* E2BIG */
  if (ca.flags & EOM_CLONE_NEWTIME)
    return -38;
  if (ca.set_tid_size > 1 || (!!ca.set_tid != !!ca.set_tid_size))
    return -22;
  if (ca.set_tid_size) {
    uintptr_t ptr = (uintptr_t)guest_to_host(ca.set_tid);
    if (!eom_proc_vm_addr_ok(ptr, sizeof(int32_t), 0)) return -14;
    int32_t wanted;
    memcpy(&wanted, (const void *)ptr, sizeof(wanted));
    if (wanted <= 0 || wanted >= 4194304) return -22;
    return -1; /* EPERM: choosing the child pid is not supported */
  }
  long flags = (long)(ca.flags | (ca.exit_signal & 0xff));
  long stack = ca.stack ? (long)(ca.stack + ca.stack_size) : 0;
  long ret = do_clone(r, flags, stack, (long)ca.parent_tid,
                      (long)ca.child_tid, (long)ca.tls);
  if (ret > 0 && (ca.flags & 0x1000) && ca.pidfd) { /* CLONE_PIDFD */
    int pfd = eom_pidfd_make((int)ret);
    if (pfd >= 0) *(int *)(uintptr_t)guest_to_host(ca.pidfd) = pfd;
  }
  return ret;
}

/* keyctl e variadica: so os argumentos que sao ponteiros por operacao
 * precisam de guest_to_host. */
static long do_keyctl(long op, long a2, long a3, long a4, long a5) {
  switch (op) {
  case 2: /* UPDATE: key, payload, len */
  case 6: /* DESCRIBE: key, buf, len */
  case 11: /* READ: key, buf, len */
    return hook_keyctl((int)op, (unsigned long)a2,
                       (unsigned long)guest_to_host((uint64_t)a3),
                       (unsigned long)a4, (unsigned long)a5);
  case 10: /* SEARCH: keyring, type, descr */
    return hook_keyctl(10, (unsigned long)a2,
                       (unsigned long)guest_to_host((uint64_t)a3),
                       (unsigned long)guest_to_host((uint64_t)a4),
                       (unsigned long)a5);
  default:
    return hook_keyctl((int)op, (unsigned long)a2, (unsigned long)a3,
                       (unsigned long)a4, (unsigned long)a5);
  }
}
/* ptrace: traduz ponteiros por requisicao e implementa GETREGS/SETREGS a
 * partir do frame de registradores x86-64. */
static long do_ptrace(amd64_regs_t *r, long req, long pid, long addr,
                      long data) {
  switch (req) {
  case 0: /* TRACEME */
    return hook_ptrace(0, (int)pid, NULL, NULL, 0, 0, 0, NULL);
  case 1: case 2: case 3: /* PEEK* */
    return hook_ptrace((int)req, (int)pid,
                       (void *)guest_to_host((uint64_t)addr), NULL, 0, 0, 0,
                       NULL);
  case 4: case 5: case 6: /* POKE* */
    return hook_ptrace((int)req, (int)pid,
                       (void *)guest_to_host((uint64_t)addr), (void *)data, 0,
                       0, 0, NULL);
  case 12: { /* GETREGS: struct user_regs_struct x86_64 */
    if (!data) return -14;
    uint64_t *u = (uint64_t *)(uintptr_t)guest_to_host((uint64_t)data);
    u[0] = r->r15; u[1] = r->r14; u[2] = r->r13; u[3] = r->r12;
    u[4] = r->rbp; u[5] = r->rbx; u[6] = r->r11; u[7] = r->r10;
    u[8] = r->r9; u[9] = r->r8; u[10] = r->rax; u[11] = r->rcx;
    u[12] = r->rdx; u[13] = r->rsi; u[14] = r->rdi; u[15] = 0;
    u[16] = r->rip; u[17] = 0; u[18] = r->rflags; u[19] = r->rsp;
    u[20] = 0; u[21] = 0; u[22] = 0; u[23] = 0; u[24] = 0; u[25] = 0; u[26] = 0;
    return 0;
  }
  case 13: { /* SETREGS */
    if (!data) return -14;
    uint64_t *u = (uint64_t *)(uintptr_t)guest_to_host((uint64_t)data);
    r->r15 = u[0]; r->r14 = u[1]; r->r13 = u[2]; r->r12 = u[3];
    r->rbp = u[4]; r->rbx = u[5]; r->r11 = u[6]; r->r10 = u[7];
    r->r9 = u[8]; r->r8 = u[9]; r->rax = u[10]; r->rcx = u[11];
    r->rdx = u[12]; r->rsi = u[13]; r->rdi = u[14]; r->rip = u[16];
    r->rflags = u[18]; r->rsp = u[19];
    return 0;
  }
  case 0x4204: case 0x4205: { /* GETREGSET/SETREGSET */
    struct iovec *iov =
        (struct iovec *)(uintptr_t)guest_to_host((uint64_t)data);
    if (!iov || !iov->iov_base || iov->iov_len < 27 * 8) return -22;
    return do_ptrace(r, req == 0x4204 ? 12 : 13, pid, 0,
                     (long)(uintptr_t)iov->iov_base);
  }
  default:
    return -1; /* EPERM */
  }
}

/* ------------------------------------------------------------------ */
/*  Sockets: Linux e macOS usam os mesmos numeros AF_/SOCK_, mas o
 *  sockaddr_un tem o caminho em offset 2 (Linux) ou 1 (macOS).         */
static long do_connect(long fd, const void *sa, long salen) {
  struct sockaddr_storage ss;
  memset(&ss, 0, sizeof(ss));
  socklen_t len;
  uint8_t fam = *(const uint8_t *)sa;
  if (fam == 1) { /* AF_UNIX */
    struct sockaddr_un *u = (struct sockaddr_un *)&ss;
    u->sun_family = AF_UNIX;
    size_t plen = salen > 2 ? (size_t)salen - 2 : 0;
    size_t max = sizeof(u->sun_path) - 1;
    if (plen > max) plen = max;
    memcpy(u->sun_path, (const char *)sa + 2, plen);
    u->sun_path[plen] = 0;
    len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + plen + 1);
  } else if (fam == 2 && salen >= 8) { /* AF_INET: Linux 2-byte family */
    struct sockaddr_in *in = (struct sockaddr_in *)&ss;
    memset(&ss, 0, sizeof(ss));
    in->sin_family = AF_INET;
    memcpy(&in->sin_port, (const char *)sa + 2, 2);
    memcpy(&in->sin_addr, (const char *)sa + 4, 4);
    len = sizeof(*in);
  } else {
    size_t n = (size_t)salen;
    if (n > sizeof(ss)) n = sizeof(ss);
    memcpy(&ss, sa, n);
    len = (socklen_t)n;
  }
  return connect((int)fd, (const struct sockaddr *)&ss, len);
}

/* ------------------------------------------------------------------ */
/*  Dispatch: numeros de syscall do Linux x86_64                       */
/* ------------------------------------------------------------------ */
static long hook_syscall_dispatch(amd64_regs_t *r) {
  long a0 = (long)r->rdi, a1 = (long)r->rsi, a2 = (long)r->rdx;
  long a3 = (long)r->r10, a4 = (long)r->r8, a5 = (long)r->r9;
  long nr = (long)r->rax;
  if (getenv("EOM_TRACE_SYSCALL"))
    fprintf(stderr, "[SYSCALL] nr=%ld a0=%#lx a1=%#lx a2=%#lx rip=%#llx\n",
            nr, (unsigned long)a0, (unsigned long)a1, (unsigned long)a2,
            (unsigned long long)r->rip);
  if (nr == EOM_VK_SYSCALL) return eom_vk_dispatch(a0,a1,a2,a3,a4,a5);
  eom_libc_fn libc = eom_libc_hook(nr);
  if (libc) return libc(a0,a1,a2,a3,a4,a5);
  if (getenv("ELFONMAC_ALLDBG"))
    fprintf(stderr, "[NR] %ld a0=%ld a1=%ld a2=%ld a3=%ld a4=%ld a5=%ld rip=%llx\n",
            nr, a0, a1, a2, a3, a4, a5, (unsigned long long)r->rip);
  extern int64_t elf_gl_regcall(uint32_t,uint64_t,uint64_t,uint64_t,
                                uint64_t,uint64_t,uint64_t);
  if (nr >= 0x1001 && nr <= 0x1200)
    return elf_gl_regcall((uint32_t)(nr - 0x1000), (uint64_t)a0,
                          (uint64_t)a1, (uint64_t)a2, (uint64_t)a3,
                          (uint64_t)a4, (uint64_t)a5);
  if (nr == 0x2001) {
    struct timespec ts = {0, (long)a0 * 1000000L};
    return nanosleep(&ts, NULL);
  }
  if (nr == 0x2000)
    return elf_x11_call((uint64_t)a0, (uint64_t)a1, (uint64_t)a2,
                        (uint64_t)a3, (uint64_t)a4);
  if (nr == EOM_OPENAL_SYSCALL)
    return eom_openal_syscall((uint64_t)a0, (uint64_t)a1, (uint64_t)a2,
                              (uint64_t)a3, (uint64_t)a4, (uint64_t)a5);
  if (nr == EOM_OPENCL_SYSCALL) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[OPENCL-SYSCALL] request=%#lx\n",
              (unsigned long)a0);
    return eom_opencl_dispatch((uint64_t)a0);
  }
  if (nr == EOM_VULKAN_SYSCALL)
    return eom_vulkan_dispatch((uint64_t)a0);
  if (nr == EOM_VIDEO_SYSCALL)
    return eom_video_dispatch((uint64_t)a0);
  switch (nr) {
  case 41: return hook_socket((int)a0, (int)a1, (int)a2);
  case 42: return hook_connect((int)a0, (const void *)a1, a2); /* connect */
  case 43: return hook_accept((int)a0, (void *)a1, (void *)a2);
  case 44: return hook_sendto((int)a0, (const void *)a1, (size_t)a2, (int)a3,
                              (const void *)a4, a5);
  case 45: return hook_recvfrom((int)a0, (void *)a1, (size_t)a2, (int)a3,
                                (void *)a4, (void *)a5);
  case 46: return hook_sendmsg((int)a0, (const void *)a1, (int)a2);
  case 47: return hook_recvmsg((int)a0, (void *)a1, (int)a2);
  case 48: return hook_shutdown((int)a0, (int)a1);
  case 49: return hook_bind((int)a0, (const void *)a1, a2);
  case 50: return hook_listen((int)a0, (int)a1);
  case 51: return hook_getsockname((int)a0, (void *)a1, (void *)a2);
  case 52: return hook_getpeername((int)a0, (void *)a1, (void *)a2);
  case 53: return hook_socketpair((int)a0, (int)a1, (int)a2, (int *)a3);
  case 54: return hook_setsockopt((int)a0, (int)a1, (int)a2,
                                  (const void *)a3, a4);
  case 55: return hook_getsockopt((int)a0, (int)a1, (int)a2, (void *)a3,
                                  (void *)a4);
  case 0:  return hook_read_g((int)a0, (void *)a1, (size_t)a2); /* read */
  case 1: return hook_write_g((int)a0, (const void *)a1, (size_t)a2);
  case 2:  return hook_openat(-100, (const char *)(uintptr_t)a0, (int)a1, (int)a2);           /* open */
case 3:  return hook_close_fd((int)a0);                /* close */
  case 4:  return hook_newfstatat(-100, (const char *)(uintptr_t)a0, (struct linux_stat *)(uintptr_t)a1, 0);                     /* stat */
case 5:  return hook_fstat((int)a0, (struct linux_stat *)(uintptr_t)a1); /* fstat */
  case 6:  return hook_newfstatat(-100, (const char *)(uintptr_t)a0, (struct linux_stat *)(uintptr_t)a1, 0x100);     /* lstat */
case 8:  return hook_lseek((int)a0, a1, (int)a2);       /* lseek */
  case 9:  return (long)os_mmap(a0, a1, a2, a3, a4, a5); /* mmap */
  case 10: return hook_mprotect_g((void *)a0, (size_t)a1, (int)a2); /* mprotect */
  case 11: return hook_munmap_g((void *)a0, (size_t)a1); /* munmap */
  case 12: return (long)hook_brk_g((void *)a0);        /* brk */
  case 17: return hook_pread64((int)a0, (void *)a1, (size_t)a2, a3);
  case 18: return hook_pwrite64((int)a0, (const void *)a1, (size_t)a2, a3);
  case 21: return hook_faccessat(-100, (const char *)a0, (int)a1, 0);
  case 24: return hook_sched_yield();                  /* sched_yield */
  case 25: return hook_mremap((void *)a0, (size_t)a1, (size_t)a2,
                              (int)a3, (void *)a4);
  case 26: return hook_msync((void *)a0, (size_t)a1, (int)a2);
  case 27: return hook_mincore((void *)a0, (size_t)a1,
                                (unsigned char *)a2);
  case 28: return hook_madvise((void *)a0, (size_t)a1, (int)a2);
  case 34: return pause();
  case 36: return hook_getitimer((int)a0, (struct itimerval *)a1);
  case 37: return alarm((unsigned int)a0);
  case 38: return hook_setitimer((int)a0, (const struct itimerval *)a1,
                                  (struct itimerval *)a2);
  case 40: return hook_sendfile((int)a0, (int)a1, (long *)a2, (size_t)a3);
  case 32: return hook_dup((int)a0);                       /* dup */
  case 33: return hook_dup2((int)a0, (int)a1);             /* dup2 */
  case 292: return hook_dup3((int)a0, (int)a1, (int)a2);
  case 16: return hook_ioctl((int)a0, (unsigned long)a1, (unsigned long)a2);
  case 7: return hook_poll((void *)(uintptr_t)a0, (unsigned)a1, (int)a2); /* poll */
  case 57:
    if (getenv("EOM_DEBUG_EXEC")) fprintf(stderr, "[EXECDBG] fork\n");
    return hook_fork_safe();                              /* fork */
  case 61: {
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[EXECDBG] wait4 pid=%ld options=%d\n", a0, (int)a2);
    return hook_wait4((int)a0, (int *)a1, (int)a2, (void *)a3);
  }
  case 22: return hook_pipe2((int *)(uintptr_t)a0, 0); /* pipe */
  case 19: case 20: { /* readv/writev: translate the array and all bases. */
    if (a2 < 0 || a2 > 1024) return -22;
    if (a2 && !a1) return -14;
    const struct iovec *v = (const struct iovec *)(uintptr_t)guest_to_host((uint64_t)a1);
    struct iovec local[1024];
    if (getenv("EOM_IOV_DEBUG")) {
      fprintf(stderr, "[IOV] guest rip=%#llx rcx=%#llx rbp=%#llx rsp=%#llx\n",
              (unsigned long long)r->rip, (unsigned long long)r->rcx,
              (unsigned long long)r->rbp, (unsigned long long)r->rsp);
      uint64_t fp = r->rbp;
      for (int d = 0; d < 12 && fp >= 0x1000 && fp < 0x9000000; d++) {
        uint64_t prev = *(uint64_t *)(uintptr_t)fp;
        uint64_t ret = *(uint64_t *)(uintptr_t)(fp + 8);
        fprintf(stderr, "[IOV] frame[%d] rbp=%#llx ret=%#llx\n", d,
                (unsigned long long)prev, (unsigned long long)ret);
        if (prev <= fp || prev >= 0x9000000) break;
        fp = prev;
      }
      for (int d = 0; d < 48; d++) {
        uint64_t w = *(uint64_t *)(uintptr_t)(r->rsp + d * 8);
        if (w >= 0x1000 && w < 0x9000000)
          fprintf(stderr, "[IOV] stk[%d]=%#llx\n", d, (unsigned long long)w);
      }
    }
    if (getenv("EOM_IOV_DEBUG"))
      for (int k = 0; k < (int)a2; k++)
        fprintf(stderr, "[IOV] fd=%d arr=%#llx %d base=%#llx len=%#llx\n",
                (int)a0, (unsigned long long)(uintptr_t)a1, k,
                (unsigned long long)(uintptr_t)v[k].iov_base,
                (unsigned long long)v[k].iov_len);
    for (int k = 0; k < (int)a2; k++) {
      local[k] = v[k];
      if (local[k].iov_len && !local[k].iov_base) return -14;
      if (local[k].iov_len)
        local[k].iov_base = (void *)(uintptr_t)guest_to_host(
            (uint64_t)(uintptr_t)local[k].iov_base);
    }
    /* Preserve the existing linear-read workaround for Darwin pipes. */
    return nr == 19 ? eom_iov_read_linear((int)a0, local, (int)a2, hook_read_g)
                    : hook_writev((int)a0, local, (int)a2);
  }
  case 13: return hook_rt_sigaction((int)a0,(const struct linux_sigaction *)a1,(struct linux_sigaction *)a2,(size_t)a3);
  case 14: return hook_rt_sigprocmask((int)a0,(const uint64_t *)a1,(uint64_t *)a2,(size_t)a3);
  case 35: return hook_nanosleep((const struct timespec *)(uintptr_t)a0, (struct timespec *)(uintptr_t)a1); /* nanosleep */
case 39: return hook_getpid();                         /* getpid */
  case 109: return hook_setpgid((int)a0,(int)a1);
  case 58:
    if (getenv("EOM_DEBUG_EXEC")) fprintf(stderr, "[EXECDBG] vfork\n");
    return hook_fork_safe();                              /* vfork (aprox.) */
  case 59:
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[EXECDBG] execve path=%s\n", a0 ? (const char *)a0 : "(null)");
    return hook_execve((const char *)a0, (const char **)a1, (const char **)a2);
  case 62: return hook_kill((int)a0, (int)a1);
case 63: return hook_uname((void *)a0);                /* uname */
  case 74: return hook_fsync((int)a0);
  case 75: return hook_fdatasync((int)a0);
  case 73: return hook_flock((int)a0, (int)a1);
  case 76: return hook_truncate((const char *)a0, a1);
  case 77: return hook_ftruncate((int)a0,(int64_t)a1);
  case 81: return hook_fchdir((int)a0);
  case 96: return hook_gettimeofday((struct timeval *)a0, (void *)a1);
  case 97: return hook_getrlimit((int)a0, (struct linux_rlimit *)a1);
  case 98: return hook_getrusage((int)a0,(struct linux_rusage *)a1);
  case 99: return hook_sysinfo((void *)a0);
  case 100: return hook_times((void *)a0);
  case 79: return hook_getcwd((char *)a0, (size_t)a1); /* getcwd */
  case 80: return hook_chdir((const char *)a0);        /* chdir */
  case 137: return hook_statfs((const char *)a0,
                                (struct linux_statfs *)a1);
  case 138: return hook_fstatfs((int)a0, (struct linux_statfs *)a1);
  case 82: return hook_renameat(-100, (const char *)a0, -100,
                                (const char *)a1);     /* rename */
  case 83: return hook_mkdirat(-100, (const char *)a0, (int)a1);
  case 84: return hook_unlinkat(-100, (const char *)a0, 0x200); /* rmdir */
  case 85: return hook_creat((const char *)a0, (int)a1);
  case 86: return hook_linkat(-100, (const char *)a0, -100,
                              (const char *)a1, 0);
  case 87: return hook_unlinkat(-100, (const char *)a0, 0);
  case 88: return hook_symlinkat((const char *)a0, -100, (const char *)a1);
  case 89: return hook_readlinkat(-100, (const char *)a0, (char *)a1,
                                   (size_t)a2);
  case 90: return hook_fchmodat(-100, (const char *)a0, (int)a1, 0);
  case 91: return hook_fchmod((int)a0, (int)a1);
  case 92: return hook_fchownat(-100, (const char *)a0, (int)a1,
                                (int)a2, 0);            /* chown */
  case 93: return hook_fchown((int)a0, (int)a1, (int)a2);
  case 94: return hook_fchownat(-100, (const char *)a0, (int)a1,
                                (int)a2, 0x100);        /* lchown */
  case 95: return hook_umask((int)a0);
  case 263: return hook_unlinkat((int)a0, (const char *)a1, (int)a2);
case 217: return hook_getdents64((int)a0, (void *)(uintptr_t)a1, (size_t)a2); /* getdents64 */
case 257: return hook_openat((int)a0, (const char *)(uintptr_t)a1, (int)a2, (int)a3); /* openat */
case 262: return hook_newfstatat((int)a0, (const char *)(uintptr_t)a1, (struct linux_stat *)(uintptr_t)a2, (int)a3); /* newfstatat */
case 228: return hook_clock_gettime((int)a0, (struct timespec *)(uintptr_t)a1); /* clock_gettime */
  case 105: return hook_setuid((unsigned)a0);
  case 106: return hook_setgid((unsigned)a0);
  case 102: return hook_getuid();
  case 104: return hook_getgid();
  case 107: return hook_geteuid();
  case 108: return hook_getegid();
case 110: return hook_getppid();                       /* getppid */
  case 111: return hook_getpgid(0);                    /* getpgrp */
  case 112: return hook_setsid();                      /* setsid */
  case 113: return hook_setreuid((unsigned)a0,(unsigned)a1);
  case 114: return hook_setregid((unsigned)a0,(unsigned)a1);
  case 116: return hook_setgroups((size_t)a0,(const unsigned *)a1);
  case 117: return hook_setresuid((unsigned)a0,(unsigned)a1,(unsigned)a2);
  case 118: return hook_getresuid((unsigned *)a0,(unsigned *)a1,(unsigned *)a2);
  case 119: return hook_setresgid((unsigned)a0,(unsigned)a1,(unsigned)a2);
  case 120: return hook_getresgid((unsigned *)a0,(unsigned *)a1,(unsigned *)a2);
  case 122: return hook_setfsuid((unsigned)a0);
  case 123: return hook_setfsgid((unsigned)a0);
  case 115: return hook_getgroups((int)a0, (int *)a1);
  case 121: return hook_getpgid((int)a0);
  case 124: return hook_getsid((int)a0);
  case 125: return hook_capget((void *)a0, (void *)a1);
  case 126: return hook_capset((void *)a0, (void *)a1);
  case 127: return hook_rt_sigpending((uint64_t *)a0, (size_t)a1);
  case 130: return hook_rt_sigsuspend((uint64_t *)a0, (size_t)a1);
  case 131: return hook_sigaltstack((void *)a0, (void *)a1);
  case 133: return hook_mknodat(-100, (const char *)a0, (int)a1,
                                (unsigned)a2);
  case 140: return hook_getpriority((int)a0, (int)a1);
  case 141: return hook_setpriority((int)a0, (int)a1, (int)a2);
case 149: return hook_mlock((const void *)a0, (size_t)a1);
case 150: return hook_munlock((const void *)a0, (size_t)a1);
case 151: return hook_mlockall((int)a0);
case 152: return hook_munlockall();
  case 157: return hook_prctl((int)a0, a1, a2, a3, a4);
  case 160: return hook_setrlimit((int)a0, (struct linux_rlimit *)a1);
  case 161: return hook_chroot((const char *)a0);
  case 162: return hook_sync();
case 204: return hook_sched_getaffinity((int)a0, (size_t)a1, (void *)(uintptr_t)a2);
    if (a2 && a1 >= 1) {
      memset((void *)a2, 0, (size_t)a1);
      *(uint8_t *)a2 = 1; /* CPU 0 */
    }
    return 1; /* numero de CPUs */
  case 56: return do_clone(r,a0,a1,a2,a3,a4);            /* clone */
  case 202:
    /* No JIT save frame on x86-64: hand the futex watchdog this frame's
     * guest PC and SP directly. */
    if (getenv("EOM_FUTEX_WATCHDOG") || getenv("EOM_FUTEX_DEBUG"))
      elf_futex_set_caller(r->rip, r->rsp, g_guest_tid);
    return hook_futex((void *)a0,(int)a1,(int)a2,(void *)a3,(void *)a4,(int)a5);
  case 218: return hook_set_tid_address((void *)(uintptr_t)guest_to_host((uint64_t)a0));
  case 273: return hook_set_robust_list((void *)a0, (size_t)a1);
  case 274: return hook_get_robust_list((int)a0, (void **)a1,
                                         (size_t *)a2);
  case 158: /* arch_prctl */
    if (a0 == 0x1002) { /* ARCH_SET_FS */
      guest_fs_base = guest_to_host((uint64_t)a1);
      return 0;
    }
    if (a0 == 0x1001) { /* ARCH_SET_GS: virtual, the host %gs is the TSD */
      guest_gs_base = guest_to_host((uint64_t)a1);
      return 0;
    }
    if(a0==0x1003){ /* ARCH_GET_FS */
      if(!a1)return -14;
      *(uint64_t *)(uintptr_t)guest_to_host((uint64_t)a1)=guest_fs_base;
      return 0;
    }
    if(a0==0x1004){ /* ARCH_GET_GS */
      if(!a1)return -14;
      *(uint64_t *)(uintptr_t)guest_to_host((uint64_t)a1)=guest_gs_base;
      return 0;
    }
    return -22;
  case 60: os_exit((int)a0);                           /* exit */
  case 231: return hook_exit_group((int)a0);            /* exit_group */
  case 72: return hook_fcntl_cmd((int)a0,(int)a1,a2);                /* fcntl */

  /* Linux ABI calls without a safe Darwin equivalent: deliberate ENOSYS. */
case 15: return hook_rt_sigreturn(); /* rt_sigreturn */
  case 23: return hook_select((int)a0, (void *)a1, (void *)a2, (void *)a3, (struct timeval *)a4);
  case 29: return hook_shmget((uint32_t)a0, (size_t)a1, (int)a2);
  case 30: return hook_shmat((int)a0, (void *)a1, (int)a2);
  case 31: return hook_shmctl((int)a0, (int)a1, (void *)a2);
  case 64: return hook_semget((uint32_t)a0, (int)a1, (int)a2);
  case 65: return hook_semop((int)a0, (void *)a1, (size_t)a2);
  case 66: return hook_semctl((int)a0, (int)a1, (int)a2, a3);
  case 67: return hook_shmdt((void *)a0);
  case 68: return hook_msgget((uint32_t)a0, (int)a1);
  case 69: return hook_msgsnd((int)a0, (void *)a1, (size_t)a2, (int)a3);
  case 70: return hook_msgrcv((int)a0, (void *)a1, (size_t)a2, (long)a3, (int)a4);
  case 71: return hook_msgctl((int)a0, (int)a1, (void *)a2);
  case 78: /* getdents */ return hook_syscall_enosys();
  case 101: return do_ptrace(r, a0, a1, a2, a3);
  case 103: /* syslog */ return hook_syscall_enosys();
  case 128: return hook_rt_sigtimedwait((const uint64_t *)a0, (void *)a1, (const struct timespec *)a2, (size_t)a3);
  case 129: return hook_rt_sigqueueinfo((int)a0, (int)a1, (void *)guest_to_host(a2));
  case 132: return hook_utime((const char *)a0, (const void *)a1);
  case 134: /* uselib */ return hook_syscall_enosys();
  case 135: /* personality */
    return hook_personality((unsigned long)a0);
  case 136: /* ustat */ return hook_syscall_enosys();
  case 139: /* sysfs */ return hook_syscall_enosys();
  case 142: return hook_sched_setparam((int)a0, (const void *)a1);
  case 143: return hook_sched_getparam((int)a0, (void *)a1);
  case 144: return hook_sched_setscheduler((int)a0, (int)a1, (void *)a2);
  case 145: return hook_sched_getscheduler((int)a0);
  case 146: return hook_sched_get_priority_max((int)a0);
  case 147: return hook_sched_get_priority_min((int)a0);
  case 148: return hook_sched_rr_get_interval((int)a0, (struct timespec *)a1);
  case 153: return hook_vhangup();
  case 154: /* modify_ldt */ return hook_syscall_enosys();
  case 155: /* pivot_root */ return hook_syscall_enosys();
  case 156: /* _sysctl */ return hook_syscall_enosys();
  case 159: return hook_adjtimex((void *)(uintptr_t)a0); /* adjtimex */
  case 163: return hook_eperm();
  case 164: return hook_settimeofday((const struct timeval *)(uintptr_t)a0, (void *)(uintptr_t)a1); /* settimeofday */
  case 165: return hook_mount((const char *)a0, (const char *)a1,
                              (const char *)a2, (unsigned long)a3,
                              (const void *)a4);
  case 166: return hook_umount2((const char *)a0, (int)a1);
  case 167: return hook_eperm();
  case 168: return hook_eperm();
case 169: return hook_reboot((int)a0, (int)a1, (int)a2, (void *)a3); /* reboot */
case 170: return hook_sethostname((const char *)(uintptr_t)a0, (size_t)a1); /* sethostname */
  case 171: return hook_noop();
  case 172: /* iopl */ return hook_syscall_enosys();
  case 173: /* ioperm */ return hook_syscall_enosys();
  case 174: /* create_module */ return hook_syscall_enosys();
  case 175: return hook_eperm();
  case 176: return hook_eperm();
  case 177: /* get_kernel_syms */ return hook_syscall_enosys();
  case 178: /* query_module */ return hook_syscall_enosys();
  case 179: /* quotactl */ return hook_syscall_enosys();
  case 180: /* nfsservctl */ return hook_syscall_enosys();
  case 181: /* getpmsg */ return hook_syscall_enosys();
  case 182: /* putpmsg */ return hook_syscall_enosys();
  case 183: /* afs_syscall */ return hook_syscall_enosys();
  case 184: /* tuxcall */ return hook_syscall_enosys();
  case 185: /* security */ return hook_syscall_enosys();
  case 186: return hook_gettid();
  case 187: /* readahead */
    return hook_readahead((int)a0, (int64_t)a1, (size_t)a2);
  case 188: return hook_setxattr((const char *)a0, (const char *)a1, (const void *)a2, (size_t)a3, (int)a4);
  case 189: return hook_lsetxattr((const char *)a0, (const char *)a1, (const void *)a2, (size_t)a3, (int)a4);
  case 190: return hook_fsetxattr((int)a0, (const char *)a1, (const void *)a2, (size_t)a3, (int)a4);
  case 191: return hook_getxattr((const char *)a0, (const char *)a1, (void *)a2, (size_t)a3);
  case 192: return hook_lgetxattr((const char *)a0, (const char *)a1, (void *)a2, (size_t)a3);
  case 193: return hook_fgetxattr((int)a0, (const char *)a1, (void *)a2, (size_t)a3);
  case 194: return hook_listxattr((const char *)a0, (char *)a1, (size_t)a2);
  case 195: return hook_llistxattr((const char *)a0, (char *)a1, (size_t)a2);
  case 196: return hook_flistxattr((int)a0, (char *)a1, (size_t)a2);
  case 197: return hook_removexattr((const char *)a0, (const char *)a1);
  case 198: return hook_lremovexattr((const char *)a0, (const char *)a1);
  case 199: return hook_fremovexattr((int)a0, (const char *)a1);
  case 200: return hook_tkill((int)a0,(int)a1);
  case 201: return hook_time((long *)a0);
  case 203: return hook_noop();
  case 205: /* set_thread_area */ return hook_syscall_enosys();
case 206: return hook_io_setup((unsigned)a0, (void *)a1); /* io_setup */
case 207: return hook_io_destroy((unsigned long)a0); /* io_destroy */
  case 208: return hook_io_getevents((unsigned long)a0, (long)a1, (long)a2, (void *)a3, (struct timespec *)a4);
  case 209: return hook_io_submit((unsigned long)a0, (long)a1, (void *)a2);
  case 210: return hook_io_cancel((unsigned long)a0, (void *)a1, (void *)a2);
  case 211: /* get_thread_area */ return hook_syscall_enosys();
  case 212: /* lookup_dcookie */ return hook_syscall_enosys();
  case 213: /* epoll_create: legacy size hint must be positive */
    return (int)a0 <= 0 ? -22 : hook_epoll_create1(0);
  case 214: /* epoll_ctl_old */ return hook_syscall_enosys();
  case 215: /* epoll_wait_old */ return hook_syscall_enosys();
  case 216: return hook_remap_file_pages((void *)a0, (size_t)a1, (int)a2, (size_t)a3, (int)a4);
  case 219: return hook_restart_syscall();
  case 220: return hook_semtimedop((int)a0, (void *)a1, (size_t)a2, (const struct timespec *)a3);
  case 221: return hook_fadvise64((int)a0, (long)a1, (long)a2, (int)a3);
  case 222: /* timer_create */ return hook_syscall_enosys();
  case 223: /* timer_settime */ return hook_syscall_enosys();
  case 224: /* timer_gettime */ return hook_syscall_enosys();
  case 225: /* timer_getoverrun */ return hook_syscall_enosys();
  case 226: /* timer_delete */ return hook_syscall_enosys();
  case 227: return hook_clock_settime((int)a0, (const struct timespec *)(uintptr_t)a1); /* clock_settime */
case 229: return hook_clock_getres((int)a0, (struct timespec *)(uintptr_t)a1); /* clock_getres */
case 230: return hook_clock_nanosleep((int)a0, (int)a1, (const struct timespec *)(uintptr_t)a2, (struct timespec *)(uintptr_t)a3); /* clock_nanosleep */
  case 232: /* epoll_wait */
    return hook_epoll_pwait((int)a0, (void *)a1, (int)a2, (int)a3, NULL, 0);
case 233: return hook_epoll_ctl((int)a0, (int)a1, (int)a2, (void *)(uintptr_t)a3); /* epoll_ctl */
  case 234: return hook_tgkill((int)a0,(int)a1,(int)a2);
  case 235: /* utimes */ return hook_syscall_enosys();
  case 236: /* vserver */ return hook_syscall_enosys();
  case 237: return hook_mbind((void *)a0, (unsigned long)a1, (int)a2, (unsigned long *)a3, (unsigned long)a4, (unsigned)a5);
  case 238: return hook_set_mempolicy((int)a0, (unsigned long *)a1, (unsigned long)a2);
  case 239: return hook_get_mempolicy((int *)a0, (unsigned long *)a1, (unsigned long)a2, (void *)a3, (unsigned long)a4);
  case 240: return hook_mq_open((const char *)a0, (int)a1, (int)a2, (void *)a3);
  case 241: return hook_mq_unlink((const char *)a0);
  case 242: return hook_mq_timedsend((int)a0, (const char *)a1, (size_t)a2, (unsigned)a3, (const struct timespec *)a4);
  case 243: return hook_mq_timedreceive((int)a0, (char *)a1, (size_t)a2, (unsigned *)a3, (const struct timespec *)a4);
  case 244: return hook_mq_notify((int)a0, (const void *)a1);
  case 245: return hook_mq_getsetattr((int)a0, (const void *)a1, (void *)a2);
  case 246: return hook_eperm();
  case 247: return hook_waitid((int)a0, (int)a1, (void *)a2, (int)a3);
  case 248: return hook_add_key((const char *)guest_to_host(a0), (const char *)guest_to_host(a1), (const void *)guest_to_host(a2), (size_t)a3, (int32_t)a4);
  case 249: return hook_request_key((const char *)guest_to_host(a0), (const char *)guest_to_host(a1), (const char *)guest_to_host(a2), (int32_t)a3);
  case 250: return do_keyctl(a0, a1, a2, a3, a4);
  case 251: /* ioprio_set */
    return hook_ioprio_set((int)a0, (int)a1, (int)a2);
  case 252: /* ioprio_get */
    return hook_ioprio_get((int)a0, (int)a1);
  case 253: return hook_inotify_init();
  case 254: return hook_inotify_add_watch((int)a0, (const char *)a1, (uint32_t)a2);
  case 255: return hook_inotify_rm_watch((int)a0, (int)a1);
  case 256: return hook_noop();
  case 258: return hook_mkdirat((int)a0, (const char *)(uintptr_t)a1, (int)a2); /* mkdirat */
  case 259: return hook_mknodat((int)a0, (const char *)(uintptr_t)a1, (int)a2, (unsigned)a3); /* mknodat */
  case 260: return hook_fchownat((int)a0, (const char *)(uintptr_t)a1, (int)a2, (int)a3, (int)a4); /* fchownat */
  case 261: /* futimesat */ return hook_syscall_enosys();
  case 264: return hook_renameat((int)a0, (const char *)(uintptr_t)a1, (int)a2, (const char *)(uintptr_t)a3); /* renameat */
  case 265: return hook_linkat((int)a0, (const char *)(uintptr_t)a1, (int)a2, (const char *)(uintptr_t)a3, (int)a4); /* linkat */
  case 266: return hook_symlinkat((const char *)(uintptr_t)a0, (int)a1, (const char *)(uintptr_t)a2); /* symlinkat */
  case 267: return hook_readlinkat((int)a0, (const char *)a1, (char *)a2, (size_t)a3);
  case 268: return hook_fchmodat((int)a0, (const char *)(uintptr_t)a1, (int)a2, 0); /* fchmodat */
  case 269: return hook_faccessat((int)a0, (const char *)a1, (int)a2, 0);
case 270: return hook_pselect6((int)a0, (void *)(uintptr_t)a1, (void *)(uintptr_t)a2, (void *)(uintptr_t)a3, (void *)(uintptr_t)a4, (void *)(uintptr_t)a5); /* pselect6 */
case 271: return hook_ppoll((void *)(uintptr_t)a0, (unsigned)a1, (const struct timespec *)(uintptr_t)a2, (void *)(uintptr_t)a3, (size_t)a4); /* ppoll */
case 272: return hook_unshare((int)a0); /* unshare */
  case 275: return hook_splice((int)a0, (long long *)a1, (int)a2, (long long *)a3, (size_t)a4, (unsigned)a5);
  case 276: return hook_tee((int)a0, (int)a1, (size_t)a2, (unsigned)a3);
  case 277: return hook_sync_file_range((int)a0, (long long)a1, (long long)a2, (unsigned)a3);
  case 278: return hook_vmsplice((int)a0, (const void *)a1, (unsigned long)a2, (unsigned)a3);
  case 279: /* move_pages */ return hook_syscall_enosys();
case 280: return hook_utimensat((int)a0, (const char *)(uintptr_t)a1, (const struct timespec *)(uintptr_t)a2, (int)a3); /* utimensat */
case 281: return hook_epoll_pwait((int)a0, (void *)(uintptr_t)a1, (int)a2, (int)a3, (void *)(uintptr_t)a4, (size_t)a5); /* epoll_pwait */
  case 282: return hook_signalfd((int)a0, (const uint64_t *)a1, (size_t)a2);
  case 283: return hook_timerfd_create((int)a0, (int)a1);
  case 284: /* eventfd */ return hook_eventfd2((unsigned)a0, 0);
case 285: return hook_fallocate((int)a0, (int)a1, (long)a2, (long)a3); /* fallocate */
  case 286: return hook_timerfd_settime((int)a0, (int)a1, (const void *)a2, (void *)a3);
  case 287: return hook_timerfd_gettime((int)a0, (void *)a1);
  case 288: return hook_accept4((int)a0, (void *)a1, (void *)a2, (int)a3);
  case 289: return hook_signalfd4((int)a0, (const uint64_t *)a1, (size_t)a2, (int)a3);
case 290: return hook_eventfd2((unsigned)a0, (int)a1); /* eventfd2 */
case 291: return hook_epoll_create1((int)a0); /* epoll_create1 */
case 293: return hook_pipe2((int *)(uintptr_t)a0, (int)a1); /* pipe2 */
  case 294: return hook_inotify_init1((int)a0);
  case 295: return hook_preadv((int)a0, (const struct iovec *)a1, (int)a2, (long)a3);
  case 296: return hook_pwritev((int)a0, (const struct iovec *)a1, (int)a2, (long)a3);
  case 297: return hook_rt_tgsigqueueinfo((int)a0, (int)a1, (int)a2, (void *)guest_to_host(a3));
  case 298: return hook_perf_event_open((void *)guest_to_host(a0), (int)a1, (int)a2, (int)a3, (unsigned long)a4);
  case 299: return hook_recvmmsg((int)a0, (void *)a1, (unsigned)a2, (unsigned)a3, (struct timespec *)a4);
  case 300: /* fanotify_init */ return hook_syscall_enosys();
  case 301: /* fanotify_mark */ return hook_syscall_enosys();
case 302: return hook_prlimit64((int)a0, (int)a1, (const struct linux_rlimit *)(uintptr_t)a2, (struct linux_rlimit *)(uintptr_t)a3); /* prlimit64 */
  case 303: return hook_name_to_handle_at((int)a0, (const char *)a1, (void *)a2, (int *)a3, (int)a4);
  case 304: return hook_open_by_handle_at((int)a0, (void *)a1, (int)a2);
  case 305: return hook_clock_adjtime((int)a0, (void *)(uintptr_t)a1); /* clock_adjtime */
  case 306: return hook_syncfs((int)a0);
case 307: return hook_sendmmsg((int)a0, (void *)(uintptr_t)a1, (unsigned)a2, (int)a3); /* sendmmsg */
  case 308: /* setns */ return hook_syscall_enosys();
case 309: return hook_getcpu((unsigned *)(uintptr_t)a0, (unsigned *)(uintptr_t)a1, (void *)(uintptr_t)a2); /* getcpu */
  case 310: return hook_process_vm_readv((int)a0, (const struct iovec *)a1, (unsigned long)a2, (const struct iovec *)a3, (unsigned long)a4, (unsigned long)a5);
  case 311: return hook_process_vm_writev((int)a0, (const struct iovec *)a1, (unsigned long)a2, (const struct iovec *)a3, (unsigned long)a4, (unsigned long)a5);
  case 312: return hook_kcmp((int)a0, (int)a1, (int)a2, (unsigned long)a3, (unsigned long)a4);
  case 313: return hook_eperm();
  case 314: return hook_sched_setattr((int)a0, (void *)a1, (unsigned)a2);
  case 315: return hook_sched_getattr((int)a0, (void *)a1, (unsigned)a2, (unsigned)a3);
  case 316: return hook_renameat2((int)a0, (const char *)a1, (int)a2, (const char *)a3, (unsigned)a4);
  case 317: return hook_seccomp((unsigned)a0, (unsigned)a1, (const void *)a2);
case 318: return hook_getrandom((void *)(uintptr_t)a0, (size_t)a1, (unsigned)a2); /* getrandom */
case 319: return hook_memfd_create((const char *)(uintptr_t)a0, (unsigned)a1); /* memfd_create */
  case 320: /* kexec_file_load */ return hook_syscall_enosys();
  case 321: return hook_bpf((int)a0, (void *)guest_to_host(a1), (unsigned)a2);
  case 322: return hook_execveat((int)a0, (const char *)a1, (const char **)a2, (const char **)a3, (int)a4);
  case 323: /* userfaultfd */ return hook_syscall_enosys();
  case 324: return hook_membarrier((int)a0, (unsigned)a1, (int)a2);
  case 325: return hook_mlock2((const void *)a0, (size_t)a1, (int)a2);
  case 326: return hook_copy_file_range((int)a0, (long long *)a1, (int)a2, (long long *)a3, (size_t)a4, (unsigned)a5);
  case 327: return hook_preadv2((int)a0, (const struct iovec *)a1, (int)a2, (long)a3, (long)a4, (int)a5);
  case 328: return hook_pwritev2((int)a0, (const struct iovec *)a1, (int)a2, (long)a3, (long)a4, (int)a5);
  case 329: return hook_pkey_mprotect((void *)a0, (size_t)a1, (int)a2, (int)a3);
  case 330: return hook_pkey_alloc((unsigned)a0, (unsigned long)a1);
  case 331: return hook_pkey_free((int)a0);
  case 332: return hook_statx((int)a0, (const char *)a1, (int)a2, (unsigned)a3, (void *)a4);
  case 333: return hook_io_pgetevents((unsigned long)a0, (long)a1, (long)a2, (void *)a3, (struct timespec *)a4, (void *)a5);
  case 334: return hook_rseq(a0 ? (void *)guest_to_host(a0) : NULL, (uint32_t)a1, (int)a2, (uint32_t)a3);
  case 335: /* uretprobe */ return hook_syscall_enosys();
  case 336: /* uprobe */ return hook_syscall_enosys();
  case 424: return hook_pidfd_send_signal((int)a0, (int)a1, (void *)a2, (unsigned)a3);
  case 425: return hook_io_uring_setup((unsigned)a0, (void *)guest_to_host(a1));
  case 426: return hook_io_uring_enter((unsigned)a0, (unsigned)a1, (unsigned)a2, (unsigned)a3, (const void *)a4, (size_t)a5);
  case 427: return hook_io_uring_register((unsigned)a0, (unsigned)a1, (void *)guest_to_host(a2), (unsigned)a3);
  case 428: /* open_tree */ return hook_syscall_enosys();
  case 429: /* move_mount */ return hook_syscall_enosys();
  case 430: /* fsopen */ return hook_syscall_enosys();
  case 431: /* fsconfig */ return hook_syscall_enosys();
  case 432: /* fsmount */ return hook_syscall_enosys();
  case 433: /* fspick */ return hook_syscall_enosys();
  case 434: return hook_pidfd_open((int)a0, (unsigned)a1);
  case 435: return do_clone3(r, (uint64_t)a0, (uint64_t)a1);
  case 436: return hook_close_range((unsigned)a0, (unsigned)a1, (unsigned)a2);
  case 437: return hook_openat2((int)a0, (const char *)a1, (const void *)a2, (size_t)a3);
  case 438: return hook_pidfd_getfd((int)a0, (int)a1, (unsigned)a2);
  case 439: return hook_faccessat2((int)a0, (const char *)a1, (int)a2, (int)a3);
  case 440: return hook_process_madvise((int)a0, (const struct iovec *)a1, (size_t)a2, (int)a3, (unsigned)a4);
case 441: return hook_epoll_pwait2((int)a0, (void *)(uintptr_t)a1, (int)a2, (const struct timespec *)(uintptr_t)a3, (void *)(uintptr_t)a4, (size_t)a5); /* epoll_pwait2 */
  case 442: /* mount_setattr */ return hook_syscall_enosys();
  case 443: /* quotactl_fd */ return hook_syscall_enosys();
  case 444: /* landlock_create_ruleset */ return hook_syscall_enosys();
  case 445: /* landlock_add_rule */ return hook_syscall_enosys();
  case 446: /* landlock_restrict_self */ return hook_syscall_enosys();
  case 447: /* memfd_secret */ return hook_syscall_enosys();
  case 448: /* process_mrelease */ return hook_syscall_enosys();
  case 449: return hook_futex_waitv((void *)guest_to_host(a0), (unsigned)a1, (unsigned)a2, (const struct timespec *)guest_to_host(a3), (int)a4);
  case 450: return hook_noop();
  case 451: return hook_cachestat((int)a0, (unsigned long)a1, (unsigned long)a2, (void *)a3, (unsigned)a4);
  case 452: return hook_fchmodat2((int)a0, (const char *)a1, (int)a2, (int)a3);
  case 453: /* map_shadow_stack */ return hook_syscall_enosys();
  case 454: return hook_futex_wake((void *)guest_to_host(a0), (unsigned long)a1, (int)a2, (unsigned)a3);
  case 455: return hook_futex_wait((void *)guest_to_host(a0), (unsigned long)a1, (unsigned long)a2, (unsigned)a3, (const struct timespec *)guest_to_host(a4), (int)a5);
  case 456: return hook_futex_requeue((void *)guest_to_host(a0), (unsigned)a1, (int)a2, (int)a3);
  case 457: /* statmount */ return hook_syscall_enosys();
  case 458: /* listmount */ return hook_syscall_enosys();
  case 459: /* lsm_get_self_attr */ return hook_syscall_enosys();
  case 460: /* lsm_set_self_attr */ return hook_syscall_enosys();
  case 461: /* lsm_list_modules */ return hook_syscall_enosys();
  case 462: return hook_mseal((void *)a0, (size_t)a1, (unsigned long)a2);
  case 463: /* setxattrat */ return hook_syscall_enosys();
  case 464: /* getxattrat */ return hook_syscall_enosys();
  case 465: /* listxattrat */ return hook_syscall_enosys();
  case 466: /* removexattrat */ return hook_syscall_enosys();
  case 467: /* open_tree_attr */ return hook_syscall_enosys();
  case 468: /* file_getattr */ return hook_syscall_enosys();
  case 469: /* file_setattr */ return hook_syscall_enosys();
  case 470: /* listns */ return hook_syscall_enosys();
  case 471: return hook_noop();
  case 472: /* fchroot */ return hook_syscall_enosys();
  default:
    if (elfonmac_verbose)
      fprintf(stderr, "[!] syscall Linux %ld nao mapeada (ENOSYS)\n", nr);
    return hook_syscall_enosys();
  }
}

/* ------------------------------------------------------------------ */
/*  Geracao do trampoline                                              */
/* ------------------------------------------------------------------ */
static long dispatch_frame(amd64_regs_t *r,uint64_t unused){
  eom_amd64_arg_frame_t f;
  f.gp[0] = r->rdi; f.gp[1] = r->rsi; f.gp[2] = r->rdx;
  f.gp[3] = r->rcx; f.gp[4] = r->r8;  f.gp[5] = r->r9;
  f.sp = r->rsp;
  /* The trampoline only saves GP registers and does not touch XMM, and this
   * is the first C code it calls, so the guest's xmm0-7 (variadic floating
   * arguments) are still live here. */
  __asm__ volatile("movdqu %%xmm0, %0\n\tmovdqu %%xmm1, %1\n\t"
                   "movdqu %%xmm2, %2\n\tmovdqu %%xmm3, %3\n\t"
                   "movdqu %%xmm4, %4\n\tmovdqu %%xmm5, %5\n\t"
                   "movdqu %%xmm6, %6\n\tmovdqu %%xmm7, %7"
                   : "=m"(f.xmm[0]), "=m"(f.xmm[1]), "=m"(f.xmm[2]),
                     "=m"(f.xmm[3]), "=m"(f.xmm[4]), "=m"(f.xmm[5]),
                     "=m"(f.xmm[6]), "=m"(f.xmm[7]));
  eom_amd64_arg_frame_t *saved = tls_arg_frame;
  tls_arg_frame = &f;
  (void)unused;
  long rc = hook_syscall_dispatch(r);
  tls_arg_frame = saved;
  return rc;
}
static uint8_t *build_trampoline(uint64_t hook_stack,uint64_t ret,
                                 const uint8_t *tail,size_t tail_len){
  (void)hook_stack;
  _Static_assert(sizeof(amd64_regs_t)==144,"x86 register frame");
  _Static_assert(offsetof(amd64_regs_t,rip)==136,"x86 resume PC");
  uint8_t *start=jit_cur;
  uintptr_t tail_pc;
  size_t n=emit_hook_trampoline(start,(size_t)(jit_base+JIT_SIZE-start),
                        (uintptr_t)elfonmac_get_hook_stack,(uintptr_t)dispatch_frame,
                        0,0,ret,tail,tail_len,&tail_pc,0);
  if(!n)die("x86 trampoline capacity");
  jit_cur+=n;g_last_tail_addr=tail_pc;return start;
}

/*
 * Helper para imediatos absolutos de 32 bits (mov $addr,%r32): o endereco
 * real apos o bias nao cabe em 32 bits, entao trocamos a instrucao por um
 * salto para este helper, que carrega os 64 bits no registrador certo e
 * retoma sem usar a stack do convidado.
 */
/* True when an instruction can be copied verbatim into the JIT and still
 * mean the same thing there (no relative target, no RIP-relative operand,
 * no control transfer). */
static int insn_is_relocatable(csh h, const cs_insn *in) {
  if (!in->detail)
    return 0;
  switch (in->id) {
  case X86_INS_SYSCALL: case X86_INS_SYSENTER: case X86_INS_SYSEXIT:
  case X86_INS_SYSRET: case X86_INS_INT: case X86_INS_INT1:
  case X86_INS_INT3: case X86_INS_INTO: case X86_INS_IRET:
  case X86_INS_IRETD: case X86_INS_IRETQ: case X86_INS_HLT:
  case X86_INS_UD2:
    return 0;
  default:
    break;
  }
  if (cs_insn_group(h, in, CS_GRP_JUMP) || cs_insn_group(h, in, CS_GRP_CALL) ||
      cs_insn_group(h, in, CS_GRP_RET) || cs_insn_group(h, in, CS_GRP_INT) ||
      cs_insn_group(h, in, CS_GRP_IRET) ||
      cs_insn_group(h, in, CS_GRP_BRANCH_RELATIVE))
    return 0;
  const cs_x86 *x = &in->detail->x86;
  for (unsigned i = 0; i < x->op_count; ++i)
    if (x->operands[i].type == X86_OP_MEM &&
        (x->operands[i].mem.base == X86_REG_RIP ||
         x->operands[i].mem.index == X86_REG_RIP ||
         x->operands[i].mem.segment == X86_REG_FS ||
         x->operands[i].mem.segment == X86_REG_GS))
      return 0;
  return 1;
}

/* Bytes starting at `start' that can be moved into the trampoline to make
 * room for a five-byte jump.  `ret' terminates the replayed tail, and an
 * unconditional direct jump is not replayed at all: the trampoline
 * resumes at its target.  Bytes stolen after either are unreachable, and
 * the caller's branch-target check keeps them from being an entry point. */
static int steal_tail(uint8_t *seg, size_t size, uint64_t start, size_t need,
                      size_t *steal_len, size_t *copy_len, uint64_t *ret_addr) {
  size_t pos = (size_t)(start - (uint64_t)seg);
  if (pos >= size || !need || need > 5)
    return 0;
  csh h;
  if (cs_open(CS_ARCH_X86, CS_MODE_64, &h) != CS_ERR_OK)
    return 0;
  cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
  size_t steal = 0, copy = 0;
  int ended = 0, from_jmp = 0;
  uint64_t target = 0;
  while (steal < need && pos + steal < size) {
    uint8_t *q = seg + pos + steal;
    cs_insn *ins = NULL;
    size_t n = cs_disasm(h, q, size - pos - steal, (uint64_t)(uintptr_t)q, 1, &ins);
    if (!n)
      break;
    size_t len = ins[0].size;
    if (ended) {
      /* After a terminating instruction only NOP padding may be taken:
       * anything else can be an entry point reached indirectly. */
      int padding = ins[0].id == X86_INS_NOP;
      cs_free(ins, n);
      if (!padding)
        break;
      steal += len;
      continue;
    }
    if (ins[0].id == X86_INS_RET) {
      ended = 1;
      copy += len;
    } else if (ins[0].id == X86_INS_JMP && ins[0].detail &&
               ins[0].detail->x86.op_count == 1 &&
               ins[0].detail->x86.operands[0].type == X86_OP_IMM) {
      ended = 1;
      from_jmp = 1;
      target = (uint64_t)ins[0].detail->x86.operands[0].imm;
    } else if (!insn_is_relocatable(h, &ins[0])) {
      cs_free(ins, n);
      break;
    } else {
      copy += len;
    }
    cs_free(ins, n);
    steal += len;
  }
  cs_close(&h);
  if (steal < need)
    return 0;
  if (!from_jmp)
    target = start + steal;
  else if (target >= start && target < start + steal)
    return 0; /* resume inside the stolen bytes */
  *steal_len = steal;
  *copy_len = copy;
  *ret_addr = target;
  return 1;
}

/* Large enough for the whole executable: a full list is a correctness
 * hazard for window selection, so grow it instead of silently dropping. */
#define MAX_BRANCH_TARGETS 8000000
static uint64_t *branch_targets;
static int n_branch_targets, branch_targets_cap;
static int branch_targets_full;
static uint64_t syscall_prefixes[16384];
static size_t n_syscall_prefixes;

/* Targets of branches that the linear decoder actually saw, as opposed to
 * the raw byte scan above (which also matches immediates and data). */
static uint64_t *real_branch_targets;
static int n_real_branch_targets, real_branch_targets_cap;
static int real_branch_targets_full;
static int real_targets_ready;

static void push_branch_target(uint64_t **v, int *n, int *cap, int *full,
                               uint64_t target) {
  if (*full)
    return;
  if (*n == *cap) {
    int next = *cap ? *cap * 2 : 65536;
    if (next > MAX_BRANCH_TARGETS)
      next = MAX_BRANCH_TARGETS;
    if (*n >= MAX_BRANCH_TARGETS) {
      *full = 1;
      return;
    }
    uint64_t *q = realloc(*v, (size_t)next * sizeof(*q));
    if (!q) {
      *full = 1;
      return;
    }
    *v = q;
    *cap = next;
  }
  (*v)[(*n)++] = target;
}

static void record_real_branch_target(uint64_t target) {
  push_branch_target(&real_branch_targets, &n_real_branch_targets,
                     &real_branch_targets_cap, &real_branch_targets_full,
                     target);
}

static void record_branch_target(uint64_t target) {
  push_branch_target(&branch_targets, &n_branch_targets, &branch_targets_cap,
                     &branch_targets_full, target);
}

/* The lists are queried once per candidate window start: sort them so the
 * lookups stay logarithmic instead of walking hundreds of thousands. */
static void sort_branch_targets(void) {
  if (n_branch_targets > 1)
    qsort(branch_targets, (size_t)n_branch_targets, sizeof(*branch_targets),
          cmp_u64);
  if (n_real_branch_targets > 1)
    qsort(real_branch_targets, (size_t)n_real_branch_targets,
          sizeof(*real_branch_targets), cmp_u64);
}

static int has_incoming_branch(uint64_t begin, uint64_t end) {
  if (branch_targets_full)
    return 1;
  if (!branch_targets)
    return 0;
  int lo = 0, hi = n_branch_targets;
  while (lo < hi) {
    int mid = lo + (hi - lo) / 2;
    if (branch_targets[mid] < begin)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < n_branch_targets && branch_targets[lo] < end;
}

typedef struct {
  size_t off, len;
  int reg;
  int op; /* 0=mov, 1=add, 2=sub, 3=and, 4=or, 5=xor, 6=cmp, 7=test */
  uint64_t addr;
  int64_t disp;  /* deslocamento %fs/%gs:disp */
  int seg;       /* TLS: 0 = %fs, 1 = %gs */
} imm_patch_t;

static int reg_index(csh h, x86_reg r) {
  static const char *names[16] = {
      "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
      "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
  static const char *names32[16] = {
      "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
      "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
  static const char *names16[16] = {
      "ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
      "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"};
  static const char *names8[16] = {
      "al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
      "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};
  const char *n = cs_reg_name(h, r);
  if (!n)
    return -1;
  for (int i = 0; i < 16; i++)
    if (!strcmp(n, names[i]) || !strcmp(n, names32[i]) ||
        !strcmp(n, names16[i]) || !strcmp(n, names8[i]))
      return i;
  return -1;
}

typedef struct {
  unsigned op, width, dst_width;
  int reg, base, index, scale, store, immediate;
  int64_t disp;
  uint64_t imm;
  int seg; /* 0 = %fs, 1 = %gs */
} fs_access_t;

/* The TLS segment of a memory operand: -1, 0 (%fs) or 1 (%gs). */
static int seg_of(unsigned reg) {
  return reg == X86_REG_FS ? 0 : reg == X86_REG_GS ? 1 : -1;
}
static const unsigned fs_reg_slot[16] = {0,2,3,1,7,6,4,5,8,9,10,11,12,13,14,15};

static uintptr_t fs_address(const amd64_regs_t *r, const fs_access_t *a) {
  const uint64_t *regs = (const uint64_t *)r;
  uintptr_t address = (a->seg ? guest_gs_base : guest_fs_base) + a->disp;
  if (a->base >= 0) address += regs[fs_reg_slot[a->base]];
  if (a->index >= 0) address += regs[fs_reg_slot[a->index]] * a->scale;
  return address;
}

/* Integer-only: its trampoline uses the no-FP emitter variant, so this
 * function must never touch x87/SSE state. */
static uint64_t fs_access(amd64_regs_t *r, uint64_t context) {
  const fs_access_t *a = (const fs_access_t *)(uintptr_t)context;
  uint64_t *regs = (uint64_t *)r;
  uintptr_t address = fs_address(r, a);
  uint64_t mask = a->width == 8 ? UINT64_MAX : (UINT64_C(1) << (a->width * 8)) - 1;
  uint64_t mem = 0;
  memcpy(&mem, (void *)address, a->width);
  uint64_t value = a->immediate ? a->imm : regs[fs_reg_slot[a->reg]];
  uint64_t lhs = (a->store ? mem : value) & mask;
  uint64_t rhs = (a->store ? value : mem) & mask, result;
  int write = 1;
  if (a->op == X86_INS_XCHG) {
    /* lock xchg: the memory side is always operand 0. */
    uint64_t old = 0;
    if (a->width == 4)
      old = __atomic_exchange_n((uint32_t *)address, (uint32_t)value, __ATOMIC_SEQ_CST);
    else if (a->width == 8)
      old = __atomic_exchange_n((uint64_t *)address, value, __ATOMIC_SEQ_CST);
    else {
      memcpy(&old, (void *)address, a->width);
      memcpy((void *)address, &value, a->width);
    }
    uint64_t *dst = &regs[fs_reg_slot[a->reg]];
    if (a->dst_width >= 4) *dst = a->dst_width == 4 ? (uint32_t)old : old;
    else *dst = (*dst & ~mask) | (old & mask);
    return r->rax;
  }
  switch (a->op) {
  case X86_INS_MOV: case X86_INS_MOVZX: result = rhs; break;
  case X86_INS_MOVSX: case X86_INS_MOVSXD:
    result = (uint64_t)((int64_t)(rhs << (64 - a->width * 8)) >> (64 - a->width * 8));
    break;
  case X86_INS_ADD: result = (lhs + rhs) & mask; break;
  case X86_INS_SUB: case X86_INS_CMP: result = (lhs - rhs) & mask; break;
  case X86_INS_AND: case X86_INS_TEST: result = lhs & rhs; break;
  case X86_INS_OR: result = lhs | rhs; break;
  case X86_INS_XOR: result = lhs ^ rhs; break;
  default: abort();
  }
  if (a->op != X86_INS_MOV && a->op != X86_INS_MOVZX &&
      a->op != X86_INS_MOVSX && a->op != X86_INS_MOVSXD) {
    uint64_t sign = UINT64_C(1) << (a->width * 8 - 1);
    uint64_t flags = (!result ? 0x40 : 0) | (result & sign ? 0x80 : 0) |
                     (!__builtin_parity((unsigned)(result & 255)) ? 4 : 0);
    if (a->op == X86_INS_ADD) {
      flags |= result < lhs;
      if ((~(lhs ^ rhs) & (lhs ^ result)) & sign) flags |= 0x800;
      if ((lhs ^ rhs ^ result) & 16) flags |= 16;
    } else if (a->op == X86_INS_SUB || a->op == X86_INS_CMP) {
      flags |= lhs < rhs;
      if (((lhs ^ rhs) & (lhs ^ result)) & sign) flags |= 0x800;
      if ((lhs ^ rhs ^ result) & 16) flags |= 16;
    }
    r->rflags = (r->rflags & ~UINT64_C(0x8d5)) | flags;
    write = a->op != X86_INS_CMP && a->op != X86_INS_TEST;
  }
  if (write) {
    if (a->store) memcpy((void *)address, &result, a->width);
    else {
      uint64_t *dst = &regs[fs_reg_slot[a->reg]];
      if (a->dst_width >= 4) *dst = a->dst_width == 4 ? (uint32_t)result : result;
      else *dst = (*dst & ~mask) | (result & mask);
    }
  }
  return r->rax;
}

static fs_access_t *describe_fs(csh h, const cs_insn *ins) {
  const cs_x86 *x = &ins->detail->x86;
  if (x->op_count == 1) {
    /* Unary read-modify-write on a TLS slot (inc/dec), used by Rust and C++
     * runtime guards: model it as add/sub with an immediate one. */
    const cs_x86_op *m = &x->operands[0];
    int seg = m->type == X86_OP_MEM ? seg_of(m->mem.segment) : -1;
    if (m->type != X86_OP_MEM || seg < 0 || !m->size || m->size > 8 ||
        (ins->id != X86_INS_INC && ins->id != X86_INS_DEC))
      return NULL;
    int base = reg_index(h, m->mem.base), index = reg_index(h, m->mem.index);
    if ((m->mem.base != X86_REG_INVALID && base < 0) ||
        (m->mem.index != X86_REG_INVALID && index < 0))
      return NULL;
    fs_access_t *a = calloc(1, sizeof(*a));
    if (!a) die("FS descriptor");
    *a = (fs_access_t){ins->id == X86_INS_INC ? X86_INS_ADD : X86_INS_SUB,
                       m->size, 0, -1, base, index, m->mem.scale, 1, 1,
                       m->mem.disp, 1, seg};
    return a;
  }
  if (x->op_count != 2) return NULL;
  switch (ins->id) {
  case X86_INS_MOV: case X86_INS_MOVZX: case X86_INS_MOVSX: case X86_INS_MOVSXD:
  case X86_INS_ADD: case X86_INS_SUB: case X86_INS_AND: case X86_INS_OR:
  case X86_INS_XOR: case X86_INS_CMP: case X86_INS_TEST: case X86_INS_XCHG: break;
  default: return NULL;
  }
  int store = x->operands[0].type == X86_OP_MEM;
  const cs_x86_op *m = &x->operands[store ? 0 : 1];
  const cs_x86_op *v = &x->operands[store ? 1 : 0];
  int seg = m->type == X86_OP_MEM ? seg_of(m->mem.segment) : -1;
  if (m->type != X86_OP_MEM || seg < 0 ||
      !m->size || m->size > 8 || ins->size < 2 ||
      (v->type != X86_OP_REG && v->type != X86_OP_IMM) ||
      (ins->id == X86_INS_XCHG && (v->type != X86_OP_REG || !store)))
    return NULL;
  int reg = v->type == X86_OP_REG ? reg_index(h, v->reg) : -1;
  int base = reg_index(h, m->mem.base), index = reg_index(h, m->mem.index);
  if ((v->type == X86_OP_REG && (reg < 0 || reg == 4)) ||
      (m->mem.base != X86_REG_INVALID && base < 0) ||
      (m->mem.index != X86_REG_INVALID && index < 0)) return NULL;
  fs_access_t *a = calloc(1, sizeof(*a));
  if (!a) die("FS descriptor");
  *a = (fs_access_t){ins->id, m->size, v->size, reg, base, index,
                     m->mem.scale, store, v->type == X86_OP_IMM, m->mem.disp,
                     (uint64_t)v->imm, seg};
  return a;
}

enum { FS_SSE_STACK_SPACE = 128 + 16 };

/* SSE `%fs:` access (movups/movaps/movsd/movss/movdqa/movdqu). The XMM register
 * is spilled below the guest red zone, outside the trampoline register frame.
 * op 10 = load, op 11 = store; addr points to the access descriptor. */
static int collect_fs_sse(csh h, const cs_insn *in, size_t foff,
                          imm_patch_t *fsout, size_t fsmax, size_t *nfs) {
  if (!in->detail || !nfs || !fsout || *nfs >= fsmax || in->size < 2)
    return 0;
  switch (in->id) {
  case X86_INS_MOVUPS: case X86_INS_MOVAPS: case X86_INS_MOVDQU:
  case X86_INS_MOVDQA: case X86_INS_MOVSD: case X86_INS_MOVSS:
  case X86_INS_MOVQ: case X86_INS_MOVD: break;
  default: return 0;
  }
  const cs_x86 *x = &in->detail->x86;
  if (x->op_count != 2) return 0;
  int store = x->operands[0].type == X86_OP_MEM;
  const cs_x86_op *m = &x->operands[store ? 0 : 1];
  const cs_x86_op *v = &x->operands[store ? 1 : 0];
  int seg = m->type == X86_OP_MEM ? seg_of(m->mem.segment) : -1;
  if (m->type != X86_OP_MEM || seg < 0 || v->type != X86_OP_REG)
    return 0;
  int xr = (int)v->reg - (int)X86_REG_XMM0;
  unsigned width = m->size;
  int base = reg_index(h, m->mem.base), index = reg_index(h, m->mem.index);
  if (xr < 0 || xr > 15 || (width != 16 && width != 8 && width != 4) ||
      (m->mem.base != X86_REG_INVALID && base < 0) ||
      (m->mem.index != X86_REG_INVALID && index < 0))
    return 0;
  for (size_t d = 0; d < *nfs; d++)
    if (fsout[d].off == foff) return 1;
  fs_access_t *access = calloc(1, sizeof(*access));
  if (!access)
    die("FS SSE descriptor");
  *access = (fs_access_t){.width = width, .reg = xr, .base = base, .index = index,
                          .scale = m->mem.scale, .store = store,
                          .disp = m->mem.disp + (base == 4 ? FS_SSE_STACK_SPACE : 0),
                          .seg = seg};
  fsout[*nfs] = (imm_patch_t){.off = foff, .len = in->size, .op = store ? 11 : 10,
                             .addr = (uintptr_t)access};
  (*nfs)++;
  return 1;
}

/* Varredura rapida: bytes brutos + validacao Capstone apenas nos candidatos. */
static size_t collect_code_info(uint8_t *seg, size_t size, uint64_t *out,
                                size_t max, imm_patch_t *fsout, size_t fsmax,
                                size_t *nfs) {
  csh h;
  if (cs_open(CS_ARCH_X86, CS_MODE_64, &h) != CS_ERR_OK)
    die("cs_open");
  cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
  size_t n = 0;
  int ranges = n_exec_ranges ? n_exec_ranges : 1;
  for (int ri = 0; ri < ranges; ri++) {
    uint64_t vaddr = n_exec_ranges ? exec_ranges[ri].addr : img_vmin;
    size_t rsize = n_exec_ranges ? exec_ranges[ri].size : size;
    if (vaddr < img_vmin || vaddr + rsize > img_vmax)
      continue;
    uint8_t *base = (uint8_t *)(uintptr_t)(img_vmin + (uint64_t)img_bias);
    uint64_t seg_vaddr = img_vmin + (uint64_t)(seg - base);
    uint8_t *start = seg + (vaddr - seg_vaddr);
    if (rsize > size || start < seg || start >= seg + size ||
        rsize > size - (size_t)(start - seg))
      continue;

    /* 1) alvos de desvios reais: decodifica o fluxo em vez de varrer bytes
     * crus (dados no meio do .text geravam alvos falsos e o inverso). */
    {
      cs_insn *ins = cs_malloc(h);
      if (ins) {
        uint8_t *p = start;
        size_t rem = rsize;
        uint64_t a = vaddr;
        while (rem) {
          const uint8_t *ca = p;
          size_t crem = rem;
          uint64_t caddr = a;
          if (!cs_disasm_iter(h, &ca, &crem, &caddr, ins)) {
            p++; rem--; a++;
            continue;
          }
          p = (uint8_t *)ca; rem = crem; a = caddr;
          if (!(cs_insn_group(h, ins, CS_GRP_JUMP) ||
                cs_insn_group(h, ins, CS_GRP_CALL)))
            continue;
          cs_x86 *bx = &ins->detail->x86;
          for (int oi = 0; oi < bx->op_count; oi++)
            if (bx->operands[oi].type == X86_OP_IMM) {
              uint64_t t = (uint64_t)bx->operands[oi].imm + (uint64_t)img_bias;
              record_branch_target(t);
              record_real_branch_target(t);
              break;
            }
        }
        cs_free(ins, 1);
      }
    }
    /* 1b) varredura crua: sobre-aproxima de proposito. Um alvo falso so
     * custa uma janela recusada; um alvo perdido corromperia o codigo
     * seguinte ao E9. */
    for (size_t k = 0; k + 2 <= rsize; k++) {
      int32_t brel = 0;
      size_t blen = 0;
      if ((start[k] == 0xE8 || start[k] == 0xE9) && k + 5 <= rsize) {
        memcpy(&brel, start + k + 1, 4);
        blen = 5;
      } else if (start[k] == 0x0F && (start[k + 1] & 0xF0) == 0x80 &&
                 k + 6 <= rsize) {
        memcpy(&brel, start + k + 2, 4);
        blen = 6;
      }
      else if (start[k] == 0xEB || (start[k] >= 0x70 && start[k] <= 0x7F) ||
               (start[k] >= 0xE0 && start[k] <= 0xE3)) {
        brel = (int8_t)start[k + 1];
        blen = 2;
      }
      if (blen) {
        uint64_t target = (uint64_t)(uintptr_t)(start + k + blen) + (int64_t)brel;
        if (target >= (uint64_t)(uintptr_t)seg &&
            target - (uint64_t)(uintptr_t)seg < size)
          record_branch_target(target);
      }
    }

    /* 2) syscalls reais (0F 05 validado com Capstone) */
    size_t site_base = n;
    for (size_t k = 0; k + 2 <= rsize && n < max; k++) {
      if (start[k] != 0x0F || start[k + 1] != 0x05)
        continue;
      cs_insn *ins = NULL;
      uint64_t va = (uint64_t)(start + k);
      if (cs_disasm(h, start + k, rsize - k, va, 1, &ins) && ins &&
          ins[0].id == X86_INS_SYSCALL && ins[0].size == 2)
        out[n++] = va;
      if (ins)
        cs_free(ins, 1);
    }

    /* 3a) TLS (%fs:...): varredura linear da faixa executavel. */
    {
      cs_insn *sins = cs_malloc(h);
      if (sins) {
        uint8_t *p = start;
        size_t rem = rsize;
        uint64_t a = vaddr;
        size_t sj = site_base;
        while (rem) {
          uint8_t *ip = p;
          const uint8_t *ca = p;
          size_t crem = rem;
          uint64_t caddr = a;
          if (!cs_disasm_iter(h, &ca, &crem, &caddr, sins)) {
            p++; rem--; a++;
            continue;
          }
          p = (uint8_t *)ca;
          rem = crem;
          a = caddr;
          insn_starts_add((uint64_t)(uintptr_t)ip);
          /* Um 0F 05 dentro do imediato de outra instrucao decodifica como
           * syscall quando lido isolado; descarta candidatos que caem no
           * meio de uma instrucao real da varredura linear. Os candidatos
           * sao enderecos do host, como ip. */
          uint64_t iphost = (uint64_t)(uintptr_t)ip;
          while (sj < n && out[sj] < iphost)
            sj++;
          if (sj < n && out[sj] > iphost && out[sj] < iphost + sins->size) {
            if (getenv("EOM_DEBUG_SITES"))
              fprintf(stderr, "[SITE] drop %#llx inside %#llx+%u\n",
                      (unsigned long long)out[sj], (unsigned long long)iphost,
                      sins->size);
            out[sj] = 0;
          }
          /* A complete mov eax,imm32 immediately before syscall can be
           * replaced without displacing any post-syscall instructions.
           * Alternate entries at the syscall itself retain the trap. */
          if (sins->id == X86_INS_MOV && sins->size == 5 && ip[0] == 0xB8 &&
              rem >= 2 && p[0] == 0x0F && p[1] == 0x05 &&
              n_syscall_prefixes < sizeof(syscall_prefixes) / sizeof(syscall_prefixes[0]))
            syscall_prefixes[n_syscall_prefixes++] = (uint64_t)(uintptr_t)p;
          fs_access_t *access = describe_fs(h, sins);
          if (access && nfs && fsout && *nfs < fsmax) {
            fsout[*nfs] = (imm_patch_t){.off = (size_t)(ip-seg), .len = sins->size,
                                      .op = 9, .addr = (uintptr_t)access};
            (*nfs)++;
            continue;
          }
          free(access);
          if (collect_fs_sse(h, sins, (size_t)(ip - seg), fsout, fsmax, nfs))
            continue;
          int fsop = -1;
          switch (sins->id) {
          case X86_INS_MOV: fsop = 0; break;
          case X86_INS_ADD: fsop = 1; break;
          case X86_INS_SUB: fsop = 2; break;
          case X86_INS_AND: fsop = 3; break;
          case X86_INS_OR:  fsop = 4; break;
          case X86_INS_XOR: fsop = 5; break;
          case X86_INS_CMP: fsop = 6; break;
          case X86_INS_TEST: fsop = 7; break;
          default: break;
          }
          if (fsop < 0 || !sins->detail || !nfs || !fsout || *nfs >= fsmax)
            continue;
          cs_x86 *fx = &sins->detail->x86;
          if (fx->op_count != 2 || fx->operands[0].type != X86_OP_REG ||
              fx->operands[1].type != X86_OP_MEM)
            continue;
          int fr = reg_index(h, fx->operands[0].reg);
          size_t foff = (size_t)(ip - seg);
          if (fr < 0 || fr == 4 || sins->size < 5 ||
              fx->operands[0].size != 8 || fx->operands[1].size != 8 ||
              seg_of(fx->operands[1].mem.segment) < 0 ||
              fx->operands[1].mem.base != X86_REG_INVALID ||
              fx->operands[1].mem.index != X86_REG_INVALID)
            continue;
          int dup = 0;
          for (size_t d = 0; d < *nfs; d++)
            if (fsout[d].off == foff) { dup = 1; break; }
          if (dup)
            continue;
          fsout[*nfs].off = foff;
          fsout[*nfs].len = sins->size;
          fsout[*nfs].reg = fr;
          fsout[*nfs].op = fsop;
          fsout[*nfs].disp = fx->operands[1].mem.disp;
          fsout[*nfs].seg = seg_of(fx->operands[1].mem.segment);
          (*nfs)++;
        }
        cs_free(sins, 1);
      }
    }
    /* Compacta candidatos descartados pela varredura linear. */
    size_t kept = n;
    if (n > site_base) {
      size_t w = site_base;
      for (size_t r = site_base; r < n; r++)
        if (out[r]) out[w++] = out[r];
      n = w;
    }
    if (getenv("EOM_DEBUG_SITES"))
      fprintf(stderr, "[SITE] range %#llx+%#zx candidates %zu kept %zu\n",
              (unsigned long long)vaddr, rsize, kept - site_base,
              n - site_base);
    /* 3b) TLS (%fs:...): enderecos exatos do objdump (ver main.c). */
    for (int i = 0; i < n_fs_addrs && nfs && fsout && *nfs < fsmax; i++) {
      uint64_t va = fs_addrs[i] + (uint64_t)img_bias;
      if (va < (uint64_t)seg || va + 16 > (uint64_t)seg + size)
        continue;
      cs_insn *ins = NULL;
      size_t c = cs_disasm(h, (uint8_t *)(uintptr_t)va, 16, va, 1, &ins);
      if (c && ins &&
          collect_fs_sse(h, &ins[0], (size_t)(va - (uint64_t)seg), fsout, fsmax, nfs)) {
        cs_free(ins, c);
        continue;
      }
      int fsop = -1;
      if (c && ins)
        switch (ins[0].id) {
        case X86_INS_MOV: fsop = 0; break;
        case X86_INS_ADD: fsop = 1; break;
        case X86_INS_SUB: fsop = 2; break;
        case X86_INS_AND: fsop = 3; break;
        case X86_INS_OR:  fsop = 4; break;
        case X86_INS_XOR: fsop = 5; break;
        case X86_INS_CMP: fsop = 6; break;
        case X86_INS_TEST: fsop = 7; break;
        default: break;
        }
      if (!c || !ins || fsop < 0 || !ins[0].detail) {
        if (c) cs_free(ins, c);
        continue;
      }
      cs_x86 *x = &ins[0].detail->x86;
      if (x->op_count == 2 && x->operands[0].type == X86_OP_REG &&
          x->operands[1].type == X86_OP_MEM) {
        int r = reg_index(h, x->operands[0].reg);
        if (r >= 0 && r!=4 && ins[0].size>=5 &&
            x->operands[0].size==8 && x->operands[1].size==8 &&
            x->operands[1].mem.segment==X86_REG_FS &&
            x->operands[1].mem.base==X86_REG_INVALID &&
            x->operands[1].mem.index==X86_REG_INVALID) {
          size_t foff = (size_t)(va - (uint64_t)seg);
          int dup = 0;
          for (size_t d = 0; d < *nfs; d++)
            if (fsout[d].off == foff) { dup = 1; break; }
          if (dup) { cs_free(ins, c); continue; }
          fsout[*nfs].off = foff;
          fsout[*nfs].len = ins[0].size;
          fsout[*nfs].reg = r;
          fsout[*nfs].op = fsop;
          fsout[*nfs].disp = x->operands[1].mem.disp;
          (*nfs)++;
        }
      }
      cs_free(ins, c);
    }
    /* 3c) TLS (%gs:...): same objdump-derived instruction list. */
    for (int i = 0; i < n_gs_addrs && nfs && fsout && *nfs < fsmax; i++) {
      uint64_t va = gs_addrs[i] + (uint64_t)img_bias;
      if (va < (uint64_t)seg || va + 16 > (uint64_t)seg + size)
        continue;
      cs_insn *ins = NULL;
      size_t c = cs_disasm(h, (uint8_t *)(uintptr_t)va, 16, va, 1, &ins);
      if (c && ins &&
          collect_fs_sse(h, &ins[0], (size_t)(va - (uint64_t)seg), fsout, fsmax, nfs)) {
        cs_free(ins, c);
        continue;
      }
      int gsop = -1;
      if (c && ins)
        switch (ins[0].id) {
        case X86_INS_MOV: gsop = 0; break;
        case X86_INS_ADD: gsop = 1; break;
        case X86_INS_SUB: gsop = 2; break;
        case X86_INS_AND: gsop = 3; break;
        case X86_INS_OR:  gsop = 4; break;
        case X86_INS_XOR: gsop = 5; break;
        case X86_INS_CMP: gsop = 6; break;
        case X86_INS_TEST: gsop = 7; break;
        default: break;
        }
      if (!c || !ins || gsop < 0 || !ins[0].detail) {
        if (c) cs_free(ins, c);
        continue;
      }
      cs_x86 *x = &ins[0].detail->x86;
      if (x->op_count == 2 && x->operands[0].type == X86_OP_REG &&
          x->operands[1].type == X86_OP_MEM) {
        int r = reg_index(h, x->operands[0].reg);
        if (r >= 0 && r != 4 && ins[0].size >= 5 && x->operands[0].size == 8 &&
            x->operands[1].size == 8 && seg_of(x->operands[1].mem.segment) == 1 &&
            x->operands[1].mem.base == X86_REG_INVALID &&
            x->operands[1].mem.index == X86_REG_INVALID) {
          size_t foff = (size_t)(va - (uint64_t)seg);
          int dup = 0;
          for (size_t d = 0; d < *nfs; d++)
            if (fsout[d].off == foff) { dup = 1; break; }
          if (!dup) {
            fsout[*nfs].off = foff;
            fsout[*nfs].len = ins[0].size;
            fsout[*nfs].reg = r;
            fsout[*nfs].op = gsop;
            fsout[*nfs].disp = x->operands[1].mem.disp;
            fsout[*nfs].seg = 1;
            (*nfs)++;
          }
        }
      }
      cs_free(ins, c);
    }
    /* A %gs site that became no patch would run natively against the host
     * TSD. Replace it with ud2: the guest gets SIGILL instead. */
    for (int i = 0; i < n_gs_addrs; i++) {
      uint64_t va = gs_addrs[i] + (uint64_t)img_bias;
      if (va < (uint64_t)seg || va + 2 > (uint64_t)seg + size)
        continue;
      int patched = 0;
      for (size_t d = 0; nfs && fsout && d < *nfs; d++)
        if (fsout[d].off == (size_t)(va - (uint64_t)seg)) { patched = 1; break; }
      if (patched)
        continue;
      uint8_t *p = (uint8_t *)(uintptr_t)va;
      p[0] = 0x0f;
      p[1] = 0x0b; /* ud2 */
      if (getenv("ELFONMAC_VERBOSE"))
        fprintf(stderr, "[GS] unrecognized %%gs access at %#llx: replaced by ud2\n",
                (unsigned long long)va);
    }
  }
  cs_close(&h);
  return n;
}

static void *emit_imm_helper(uint64_t addr, int reg, uint64_t ret) {
  if ((jit_cur - jit_base) + 32 > JIT_SIZE)
    die("JIT region exhausted (imm helper)");
  uint8_t *p = jit_cur;
  *p++ = (uint8_t)(0x48 | (reg >= 8 ? 1 : 0)); /* REX.W(+B) */
  *p++ = (uint8_t)(0xB8 + (reg & 7));          /* movabs $imm64,%reg */
  memcpy(p, &addr, 8); p += 8;
  *p++ = 0xFF; *p++ = 0x25;                    /* jmp *slot(%rip) */
  uint32_t zero = 0;
  memcpy(p, &zero, 4); p += 4;                 /* slot logo em seguida */
  memcpy(p, &ret, 8); p += 8;
  jit_cur = p;
  return jit_cur - 24;
}

/* Helper para operacoes `op $imm32,%reg' com endereco absoluto. */
static void *emit_arith_helper(uint64_t addr, int reg, int op, uint64_t ret) {
  if ((jit_cur - jit_base) + 40 > JIT_SIZE)
    die("JIT region exhausted (arith helper)");
  static const uint8_t ops[8] = {
      0x00, /* mov (nao usado aqui) */
      0x01, /* add */ 0x29, /* sub */ 0x21, /* and */ 0x09, /* or  */
      0x31, /* xor */ 0x39, /* cmp */ 0x85, /* test */
  };
  uint8_t *p = jit_cur;
  *p++ = 0x41; *p++ = 0x53;          /* push %r11 */
  *p++ = 0x49; *p++ = 0xBB;          /* movabs $imm64,%r11 */
  memcpy(p, &addr, 8); p += 8;
  *p++ = (uint8_t)(0x4C | (reg >= 8 ? 1 : 0)); /* REX.W|R(+B) */
  *p++ = ops[op];                    /* op %r11,%reg */
  *p++ = (uint8_t)(0xC0 | (3 << 3) | (reg & 7)); /* reg=r11, rm=dest */
  *p++ = 0x41; *p++ = 0x5B;          /* pop %r11 */
  *p++ = 0xFF; *p++ = 0x25;          /* jmp *slot(%rip) */
  uint32_t zero = 0;
  memcpy(p, &zero, 4); p += 4;
  memcpy(p, &ret, 8); p += 8;
  jit_cur = p;
  return jit_cur - 31;
}

/* Helper para `movq $imm32,disp(%reg)': grava o endereco de 64 bits em
 * memoria como dois stores de 32 bits (metade baixa primeiro). Nao usa
 * registrador de apoio, stack nem flags, entao e seguro entre threads e
 * nao mexe na red zone; a unica diferenca semantica e nao ser atomico. */
static void *emit_imm_mem_helper(uint64_t addr, int base, int64_t disp,
                                 uint64_t ret) {
  if ((jit_cur - jit_base) + 64 > JIT_SIZE)
    die("JIT region exhausted (imm mem helper)");
  uint8_t *start = jit_cur, *p = jit_cur;
  for (int half = 0; half < 2; half++) {
    int64_t d = disp + 4 * half;
    uint32_t part = (uint32_t)(addr >> (32 * half));
    int mod = d == 0 ? 0 : ((d >= INT8_MIN && d <= INT8_MAX) ? 1 : 2);
    if (mod == 0 && (base & 7) == 5)
      mod = 2;                          /* rbp/r13: disp32 obrigatorio */
    if (base >= 8)
      *p++ = 0x41;                      /* REX.B */
    *p++ = 0xC7;                        /* movl $imm32,r/m32 */
    *p++ = (uint8_t)((mod << 6) | (0 << 3) | (base & 7));
    if ((base & 7) == 4)
      *p++ = 0x24;                      /* SIB base=rsp/r12 */
    if (mod == 1) {
      *p++ = (uint8_t)(int8_t)d;
    } else if (mod == 2) {
      int32_t d32 = (int32_t)d;
      memcpy(p, &d32, 4); p += 4;
    }
    memcpy(p, &part, 4); p += 4;
  }
  *p++ = 0xFF; *p++ = 0x25;              /* jmp *slot(%rip) */
  uint8_t *slot_disp = p; p += 4;
  while (((uintptr_t)p & 7) != 0)
    *p++ = 0x90;
  uint8_t *slot = p;
  memcpy(p, &ret, 8); p += 8;
  int32_t d = (int32_t)(slot - (slot_disp + 4));
  memcpy(slot_disp, &d, 4);
  jit_cur = p;
  return start;
}

/* Helper para `mov %fs:0x0,%reg' / `%gs:0x0': le o TLS guardado pelo
 * arch_prctl. */
static uint64_t read_guest_seg(amd64_regs_t *r, uint64_t packed) {
  (void)r;
  int seg = (int)(packed >> 63);
  uint64_t displacement = packed & ~(UINT64_C(1) << 63);
  uint64_t base = seg ? guest_gs_base : guest_fs_base;
  if (getenv("ELFONMAC_DEBUG") && !base)
    fprintf(stderr, "[FS-READ] seg=%d base=0 disp=%#llx\n", seg,
            (unsigned long long)displacement);
  uint64_t value;
  memcpy(&value,(void *)(uintptr_t)(base+displacement),sizeof(value));
  return value;
}
static void *emit_fs_helper(int reg,int64_t disp,uint64_t ret,int seg,
                            const uint8_t *tail, size_t tail_len){
  static const unsigned slot[16]={0,2,3,1,7,6,4,5,8,9,10,11,12,13,14,15};
  if(reg<0||reg>=16||reg==4)die("unsupported FS destination");
  uint8_t *start=jit_cur;
  size_t n=emit_hook_trampoline(start,(size_t)(jit_base+JIT_SIZE-start),
                        (uintptr_t)elfonmac_get_hook_stack,(uintptr_t)read_guest_seg,
                        ((uint64_t)disp & ~(UINT64_C(1) << 63)) |
                            ((uint64_t)(seg ? 1 : 0) << 63),
                        slot[reg],ret,tail,tail_len,NULL,1);
  if(!n)die("FS trampoline capacity");
  jit_cur+=n;return start;
}

/* `op %fs:disp,%reg' (canary checks usam sub/cmp): le o TLS do convidado,
 * aplica a operacao no registrador de destino e devolve as flags. */
/* Integer-only: see fs_access(). */
static uint64_t apply_guest_fs_arith(amd64_regs_t *r, uint64_t ctx) {
  unsigned s = (unsigned)((ctx >> 32) & 0xf);
  int op = (int)((ctx >> 40) & 7);
  uint64_t disp = (uint32_t)ctx;
  int seg = (int)((ctx >> 44) & 1);
  uint64_t v;
  memcpy(&v, (void *)(uintptr_t)((seg ? guest_gs_base : guest_fs_base) + disp), sizeof(v));
  uint64_t *d = (uint64_t *)r + s;
  uint64_t a = *d, res = a, fl = r->rflags;
  switch (op) {
  case 1: __asm__ volatile("subq $0x80, %%rsp\n\taddq %1, %0\n\tpushfq\n\tpopq %1\n\taddq $0x80, %%rsp" : "+r"(res), "+r"(v) : : "cc"); fl = v; break;
  case 2: __asm__ volatile("subq $0x80, %%rsp\n\tsubq %1, %0\n\tpushfq\n\tpopq %1\n\taddq $0x80, %%rsp" : "+r"(res), "+r"(v) : : "cc"); fl = v; break;
  case 3: __asm__ volatile("subq $0x80, %%rsp\n\tandq %1, %0\n\tpushfq\n\tpopq %1\n\taddq $0x80, %%rsp" : "+r"(res), "+r"(v) : : "cc"); fl = v; break;
  case 4: __asm__ volatile("subq $0x80, %%rsp\n\torq %1, %0\n\tpushfq\n\tpopq %1\n\taddq $0x80, %%rsp" : "+r"(res), "+r"(v) : : "cc"); fl = v; break;
  case 5: __asm__ volatile("subq $0x80, %%rsp\n\txorq %1, %0\n\tpushfq\n\tpopq %1\n\taddq $0x80, %%rsp" : "+r"(res), "+r"(v) : : "cc"); fl = v; break;
  case 6: __asm__ volatile("subq $0x80, %%rsp\n\tcmpq %1, %0\n\tpushfq\n\tpopq %1\n\taddq $0x80, %%rsp" : "+r"(a), "+r"(v) : : "cc"); fl = v; res = *d; break;
  case 7: __asm__ volatile("subq $0x80, %%rsp\n\ttestq %1, %0\n\tpushfq\n\tpopq %1\n\taddq $0x80, %%rsp" : "+r"(a), "+r"(v) : : "cc"); fl = v; res = *d; break;
  }
  r->rflags = fl;
  return res;
}

/* SSE helper: copy between the reserved stack slot and the
 * guest TLS address. Returns rax unchanged (the destination is an XMM). */
static uint64_t apply_guest_fs_sse(amd64_regs_t *r, uint64_t ctx) {
  const fs_access_t *access = (const fs_access_t *)(uintptr_t)ctx;
  unsigned char *addr = (void *)fs_address(r, access);
  unsigned char *slot = (unsigned char *)(uintptr_t)r->rsp;
  if (access->store)
    memcpy(addr, slot, access->width);
  else
    memcpy(slot, addr, access->width);
  return r->rax;
}

static void emit_fs_sse_stack_adjust(uint8_t **pp, int32_t adjustment) {
  static const uint8_t lea[] = {0x48, 0x8d, 0xa4, 0x24}; /* lea disp32(%rsp), %rsp */
  memcpy(*pp, lea, sizeof(lea));
  *pp += sizeof(lea);
  memcpy(*pp, &adjustment, sizeof(adjustment));
  *pp += sizeof(adjustment);
}

/* movups/movsd/movss between xmm[xr] and the reserved slot at (%rsp). */
static void emit_fs_sse_spill(uint8_t **pp, unsigned xr, int load, unsigned width) {
  uint8_t *p = *pp;
  if (width == 8) *p++ = 0xf2;
  else if (width == 4) *p++ = 0xf3;
  if (xr >= 8) *p++ = 0x44; /* REX.R */
  *p++ = 0x0f;
  *p++ = load ? 0x10 : 0x11;
  *p++ = (uint8_t)(((xr & 7) << 3) | 0x04); /* mod=00 rm=100 (SIB) */
  *p++ = 0x24;                            /* base=rsp */
  *pp = p;
}

static void *emit_fs_arith_helper(int reg,int64_t disp,int op,uint64_t ret,int seg,
                                  const uint8_t *tail, size_t tail_len){
  static const unsigned slot[16]={0,2,3,1,7,6,4,5,8,9,10,11,12,13,14,15};
  if(reg<0||reg>=16||reg==4)die("unsupported FS destination");
  uint64_t ctx=(uint64_t)(uint32_t)disp|((uint64_t)slot[reg]<<32)|
               ((uint64_t)(op&7)<<40)|((uint64_t)(seg?1:0)<<44);
  uint8_t *start=jit_cur;
  size_t n=emit_hook_trampoline(start,(size_t)(jit_base+JIT_SIZE-start),
                        (uintptr_t)elfonmac_get_hook_stack,
                        (uintptr_t)apply_guest_fs_arith,ctx,slot[reg],ret,
                        tail,tail_len,NULL,1);
  if(!n)die("FS arith trampoline capacity");
  jit_cur+=n;return start;
}

/* ------------------------------------------------------------------ */
/*  Patch de um segmento executavel                                    */
/* ------------------------------------------------------------------ */
static uint64_t hook_stack_top;
static void consider_insn(csh h, cs_insn *in, uint8_t *seg,
                          imm_patch_t *out, size_t max, size_t *n,
                          imm_patch_t *fsout, size_t fsmax, size_t *nfs) {
  int op;
  switch (in->id) {
  case X86_INS_MOV:
  case X86_INS_MOVABS: op = 0; break;
  case X86_INS_ADD: op = 1; break;
  case X86_INS_SUB: op = 2; break;
  case X86_INS_AND: op = 3; break;
  case X86_INS_OR:  op = 4; break;
  case X86_INS_XOR: op = 5; break;
  case X86_INS_CMP: op = 6; break;
  case X86_INS_TEST: op = 7; break;
  default: return;
  }
  cs_x86 *x = &in->detail->x86;

  /* `mov %fs:0x0,%reg' / `%gs:0x0': TLS do convidado (arch_prctl) */
  int has_seg = 0;
  for (int k = 0; k < in->size && k < 8; k++)
    if (in->bytes[k] == 0x64 || in->bytes[k] == 0x65) { has_seg = 1; break; }
  if (op == 0 && has_seg && in->size >= 9 && x->op_count == 2 &&
      x->operands[0].type == X86_OP_REG &&
      x->operands[1].type == X86_OP_MEM && nfs && fsout &&
      *nfs < fsmax) {
    int r = reg_index(h, x->operands[0].reg);
    if (r >= 0 && r!=4 && x->operands[0].size==8 &&
        x->operands[1].size==8 && seg_of(x->operands[1].mem.segment)>=0 &&
        x->operands[1].mem.base==X86_REG_INVALID &&
        x->operands[1].mem.index==X86_REG_INVALID) {
      fsout[*nfs].off = (size_t)(in->address - (uint64_t)seg);
      fsout[*nfs].len = in->size;
      fsout[*nfs].reg = r;
      fsout[*nfs].disp = x->operands[1].mem.disp;
      fsout[*nfs].seg = seg_of(x->operands[1].mem.segment);
      (*nfs)++;
    }
    return;
  }

  if (img_is_dyn)
    return;

  /* `movq $imm32,disp(%reg)': guarda um endereco absoluto da imagem em
   * memoria (musl faz isso em __stdout_write: f->write = __stdio_write).
   * O bias nao cabe em 32 bits, entao a instrucao vira um helper. */
  if (op == 0 && x->op_count == 2 && x->operands[0].type == X86_OP_MEM &&
      x->operands[1].type == X86_OP_IMM && x->operands[0].size == 8 &&
      x->operands[0].mem.segment == X86_REG_INVALID &&
      x->operands[0].mem.index == X86_REG_INVALID && *n < max) {
    uint64_t mv = (uint64_t)x->operands[1].imm;
    int mb = reg_index(h, x->operands[0].mem.base);
    if (mv >= img_vmin && mv < img_vmax && mb >= 0) {
      out[*n].off = (size_t)(in->address - (uint64_t)seg);
      out[*n].len = in->size;
      out[*n].reg = mb;
      out[*n].op = 8;
      out[*n].disp = x->operands[0].mem.disp;
      out[*n].addr = mv + (uint64_t)img_bias;
      (*n)++;
    }
    return;
  }

  if (x->op_count != 2 || x->operands[0].type != X86_OP_REG ||
      x->operands[1].type != X86_OP_IMM || *n >= max)
    return;
  uint64_t v = (uint64_t)x->operands[1].imm;
  if (v < img_vmin || v >= img_vmax)
    return;
  int r = reg_index(h, x->operands[0].reg);
  if (r < 0)
    return;
  int ok;
  if (op == 0) {
    const uint8_t *b = in->bytes;
    if (getenv("ELFONMAC_IMMDBG"))
      fprintf(stderr, "[IMMDBG] addr=%llx size=%d opc=%02x %02x v=%llx inrange=%d\n",
              (unsigned long long)in->address, in->size, b[0], b[1],
              (unsigned long long)v, (int)(v >= img_vmin && v < img_vmax));
    ok = (in->size == 5 && b[0] == (uint8_t)(0xB8 + (r & 7)));
    if (!ok && in->size == 6 && b[0] >= 0x41 && b[0] <= 0x4F &&
        !(b[0] & 0x08) && b[1] == (uint8_t)(0xB8 + (r & 7)))
      ok = 1; /* REX.B sem W: mov $imm32,%r8d..r15d */
    /* REX + C7 /0 imm32 (mov $imm32,%r64) tem 7 bytes */
    if (!ok && in->size == 7 && b[0] >= 0x48 && b[0] <= 0x4F && b[1] == 0xC7)
      ok = 1;
    /* REX.W + B8+r + imm64 (movabs $imm64,%r64) tem 10 bytes */
    if (!ok && in->size == 10 && (b[0] == 0x48 || b[0] == 0x49) &&
        b[1] == (uint8_t)(0xB8 + (r & 7)))
      ok = 1;
  } else {
    ok = in->size >= 6 && in->size <= 12; /* 81 /i imm32 */
  }
  if (!ok)
    return;
  out[*n].off = (size_t)(in->address - (uint64_t)seg);
  out[*n].len = in->size;
  out[*n].reg = r;
  out[*n].op = op;
  out[*n].addr = v + (uint64_t)img_bias;
  (*n)++;
}

/* Localiza instrucoes `mov $imm,%reg' com endereco da imagem. */
static size_t collect_imm_patches(uint8_t *seg, size_t size,
                                  imm_patch_t *out, size_t max,
                                  imm_patch_t *fsout, size_t fsmax,
                                  size_t *nfs) {
  csh h;
  if (cs_open(CS_ARCH_X86, CS_MODE_64, &h) != CS_ERR_OK)
    die("cs_open");
  cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
  size_t n = 0;

  if (n_imm_addrs) {
    /* lista exata (objdump): decodifica somente instrucoes conhecidas */
    for (int i = 0; i < n_imm_addrs; i++) {
      uint64_t va = imm_addrs[i] + (uint64_t)img_bias;
      cs_insn *ins = NULL;
      size_t c = cs_disasm(h, (uint8_t *)va, 16, va, 1, &ins);
      if (c) {
        size_t before = n;
        (void)before;
        consider_insn(h, &ins[0], seg, out, max, &n, fsout, fsmax, nfs);
      }
      if (c)
        cs_free(ins, c);
    }
    /* FS e sempre varrido separadamente (poucas instrucoes) */
  } else if (img_bias) {
    int ranges = n_exec_ranges ? n_exec_ranges : 1;
    uint8_t *base =
        (uint8_t *)(uintptr_t)(img_vmin + (uint64_t)img_bias);
    uint64_t seg_vaddr = img_vmin + (uint64_t)(seg - base);
    cs_insn *ins = cs_malloc(h);
    if (ins) {
      for (int ri = 0; ri < ranges; ri++) {
        uint64_t vaddr = n_exec_ranges ? exec_ranges[ri].addr : img_vmin;
        size_t rsize = n_exec_ranges ? exec_ranges[ri].size : size;
        if (vaddr < img_vmin || vaddr + rsize > img_vmax)
          continue;
        uint8_t *start = seg + (vaddr - seg_vaddr);
        if (rsize > size || start < seg || start >= seg + size ||
            rsize > size - (size_t)(start - seg))
          continue;
        uint8_t *p = start;
        size_t rem = rsize;
        uint64_t addr = (uint64_t)(uintptr_t)start;
        while (rem) {
          const uint8_t *cursor = p;
          size_t remaining = rem;
          uint64_t current = addr;
          if (!cs_disasm_iter(h, &cursor, &remaining, &current, ins)) {
            p++;
            rem--;
            addr++;
            continue;
          }
          p = (uint8_t *)cursor;
          rem = remaining;
          addr = current;
          if ((ins->id == X86_INS_MOV || ins->id == X86_INS_MOVABS) &&
              ins->detail->x86.op_count == 2 &&
              ins->detail->x86.operands[0].type == X86_OP_REG &&
              ins->detail->x86.operands[1].type == X86_OP_IMM)
            consider_insn(h, ins, seg, out, max, &n, fsout, fsmax, nfs);
        }
      }
      cs_free(ins, 1);
    }
  }

  /* A %gs site that became no patch would run natively against the host
   * TSD. Replace it with ud2: the guest gets SIGILL instead. */
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[GS-PASS] sites=%d bias=%lld seg=%p size=%zu patches=%zu\n",
            n_gs_addrs, (long long)img_bias, seg, size, nfs ? *nfs : 0);
  for (int i = 0; i < n_gs_addrs; i++) {
    uint64_t va = gs_addrs[i] + (uint64_t)img_bias;
    if (va < (uint64_t)seg || va + 2 > (uint64_t)seg + size)
      continue;
    int patched = 0;
    for (size_t d = 0; nfs && fsout && d < *nfs; d++)
      if (fsout[d].off == (size_t)(va - (uint64_t)seg)) {
        patched = 1;
        break;
      }
    if (patched)
      continue;
    uint8_t *p = (uint8_t *)(uintptr_t)va;
    p[0] = 0x0f;
    p[1] = 0x0b; /* ud2 */
    if (getenv("ELFONMAC_VERBOSE"))
      fprintf(stderr, "[GS] unrecognized %%gs access at %#llx: replaced by ud2\n",
              (unsigned long long)va);
  }

  sort_branch_targets();
  cs_close(&h);
  return n;
}

static int patch_overlaps(size_t begin, size_t end,
                          const imm_patch_t *patches, size_t count) {
  for (size_t i = 0; i < count; ++i)
    if (patches[i].off < end && begin < patches[i].off + patches[i].len)
      return 1;
  return 0;
}

static int has_syscall_prefix(uint64_t site) {
  for (size_t i = 0; i < n_syscall_prefixes; ++i)
    if (syscall_prefixes[i] == site)
      return 1;
  return 0;
}

static int in_exec_range(uint64_t start, uint64_t end) {
  if (!n_exec_ranges)
    return 1;
  for (int i = 0; i < n_exec_ranges; ++i) {
    uint64_t lo = exec_ranges[i].addr + (uint64_t)img_bias;
    if (start >= lo && end >= start && end - lo <= exec_ranges[i].size)
      return 1;
  }
  return 0;
}

/* Largest recorded instruction start below addr. */
static int insn_start_before(uint64_t addr, uint64_t *out) {
  if (!insn_starts || !n_insn_starts)
    return 0;
  size_t lo = 0, hi = n_insn_starts;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (insn_starts[mid] < addr)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (!lo)
    return 0;
  *out = insn_starts[lo - 1];
  return 1;
}

/* Like has_incoming_branch, but a target that is not a decoded
 * instruction boundary is a false positive from the raw byte scan (an
 * immediate or data byte that looks like a branch).  The linear scan is
 * already the authority for syscall and %fs detection.  Without it we
 * stay conservative. */
static int has_incoming_real_branch(uint64_t begin, uint64_t end) {
  if (!real_targets_ready)
    return has_incoming_branch(begin, end);
  if (real_branch_targets_full)
    return 1;
  for (int i = 0; i < n_real_branch_targets; i++) {
    uint64_t t = real_branch_targets[i];
    if (t >= begin && t < end)
      return 1;
  }
  return 0;
}

/* Highest real branch target in [begin, end). */
static int last_real_branch(uint64_t begin, uint64_t end, uint64_t *out) {
  if (!insn_starts || real_branch_targets_full || !real_branch_targets)
    return 0;
  int lo = 0, hi = n_real_branch_targets;
  while (lo < hi) { /* lower_bound(end) */
    int mid = lo + (hi - lo) / 2;
    if (real_branch_targets[mid] < end)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo > 0 && real_branch_targets[lo - 1] >= begin) {
    *out = real_branch_targets[lo - 1];
    return 1;
  }
  return 0;
}

/* A conditional jump is replayable if its target is outside the stolen
 * bytes (the syscall included) and the retargeted displacement still
 * fits from dst.  An unconditional jump is not: its fallthrough would
 * never reach the trampoline. */
static int window_jcc_ok(csh h, const cs_insn *in, uint8_t *dst,
                         uint8_t *b, uint8_t *site) {
  if (in->id == X86_INS_JMP || !cs_insn_group(h, in, CS_GRP_JUMP))
    return 0;
  if (!in->detail || in->detail->x86.op_count != 1 ||
      in->detail->x86.operands[0].type != X86_OP_IMM)
    return 0;
  uint64_t target = (uint64_t)in->detail->x86.operands[0].imm;
  if (target >= (uint64_t)(uintptr_t)b && target < (uint64_t)(uintptr_t)site + 2)
    return 0;
  int dlen = in->bytes[0] == 0x0f ? 4 : 1;
  int64_t nd = (int64_t)target - (int64_t)(uintptr_t)(dst + in->size);
  return dlen == 1 ? (nd >= -128 && nd <= 127)
                   : (nd >= INT32_MIN && nd <= INT32_MAX);
}

/* A window instruction may be replayed if it has no control transfer
 * (conditional jumps are retargeted), no system instruction, and its
 * RIP-relative operands can be shifted by relocate_window(). */
static int window_insn_ok(csh h, const cs_insn *in, uint8_t *dst,
                          uint8_t *b, uint8_t *site) {
  if (window_jcc_ok(h, in, dst, b, site))
    return 1;
  if (!in->detail)
    return 0;
  /* A %fs/%gs access replayed in the JIT would use the host segment base,
   * not the guest TLS: never relocate it. */
  for (unsigned k = 0; k < in->detail->x86.op_count; ++k)
    if (in->detail->x86.operands[k].type == X86_OP_MEM &&
        seg_of(in->detail->x86.operands[k].mem.segment) >= 0)
      return 0;
  switch (in->id) {
  case X86_INS_SYSCALL: case X86_INS_SYSENTER: case X86_INS_SYSEXIT:
  case X86_INS_SYSRET: case X86_INS_INT: case X86_INS_INT1:
  case X86_INS_INT3: case X86_INS_INTO: case X86_INS_IRET:
  case X86_INS_IRETD: case X86_INS_IRETQ: case X86_INS_HLT:
  case X86_INS_UD2:
    return 0;
  default:
    break;
  }
  if (cs_insn_group(h, in, CS_GRP_CALL) && in->detail &&
      in->detail->x86.op_count == 1 &&
      in->detail->x86.operands[0].type == X86_OP_IMM) {
    /* A direct call is retargeted like a jump.  The callee sees the JIT
     * return address, but execution resumes in the replayed window. */
    uint64_t target = (uint64_t)in->detail->x86.operands[0].imm;
    return target < (uint64_t)(uintptr_t)b || target > (uint64_t)(uintptr_t)site;
  }
  if (cs_insn_group(h, in, CS_GRP_CALL))
    return 1; /* indirect call: target comes from registers, unchanged */
  if (cs_insn_group(h, in, CS_GRP_JUMP) || cs_insn_group(h, in, CS_GRP_RET) ||
      cs_insn_group(h, in, CS_GRP_INT) || cs_insn_group(h, in, CS_GRP_IRET) ||
      cs_insn_group(h, in, CS_GRP_BRANCH_RELATIVE))
    return 0;
  return 1;
}

/* Copy a validated window, shifting every relative displacement (branch
 * targets and RIP-relative operands) by the constant src-dst. */
static void relocate_window(uint8_t *dst, uint8_t *src, size_t len) {
  int64_t shift = (int64_t)(uintptr_t)src - (int64_t)(uintptr_t)dst;
  csh h;
  if (cs_open(CS_ARCH_X86, CS_MODE_64, &h) != CS_ERR_OK)
    die("cs_open relocate");
  cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
  size_t off = 0;
  while (off < len) {
    cs_insn *ins = NULL;
    size_t n = cs_disasm(h, src + off, len - off,
                         (uint64_t)(uintptr_t)(src + off), 1, &ins);
    if (!n)
      die("relocate window decode");
    memcpy(dst + off, src + off, ins[0].size);
    if (ins[0].detail) {
      const cs_x86 *x = &ins[0].detail->x86;
      int fix = 0;
      if (cs_insn_group(h, &ins[0], CS_GRP_JUMP) ||
          (cs_insn_group(h, &ins[0], CS_GRP_CALL) && x->op_count == 1 &&
           x->operands[0].type == X86_OP_IMM))
        fix = 1;
      for (unsigned k = 0; k < x->op_count; ++k)
        if (x->operands[k].type == X86_OP_MEM &&
            (x->operands[k].mem.base == X86_REG_RIP ||
             x->operands[k].mem.index == X86_REG_RIP))
          fix = 1;
      size_t doff = x->encoding.disp_offset, dsz = x->encoding.disp_size;
      if (fix && doff && dsz == 4) {
        int32_t d;
        memcpy(&d, dst + off + doff, 4);
        d += (int32_t)shift;
        memcpy(dst + off + doff, &d, 4);
      } else if (fix && doff && dsz == 1) {
        int8_t d;
        memcpy(&d, dst + off + doff, 1);
        d = (int8_t)(d + shift);
        memcpy(dst + off + doff, &d, 1);
      }
    }
    off += ins[0].size;
    cs_free(ins, n);
  }
  cs_close(&h);
}

/* Start of the nearest window [b, site) made of whole instructions,
 * at least five bytes long, that can be replayed from dst in the JIT.
 * The caller still validates its own patch lists; this checks
 * boundaries, relocation safety and branch entries (a target inside the
 * window rules out this start and every earlier one). */
static uint8_t *find_backward_window(uint8_t *seg, uint8_t *site, uint8_t *dst,
                                    size_t site_len) {
  uint64_t cand;
  const char *why = "no boundary before site";
  if (!insn_start_before((uint64_t)(uintptr_t)site, &cand)) {
    fprintf(stderr, "[STEAL] %p no window: %s (n=%zu)\n", (void *)site, why,
            n_insn_starts);
    return NULL;
  }
  csh h;
  if (cs_open(CS_ARCH_X86, CS_MODE_64, &h) != CS_ERR_OK)
    return NULL;
  cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
  uint8_t *best = NULL;
  uint64_t forced = 0;
  uint64_t nearest = cand;
  for (;;) {
    uint8_t *b = (uint8_t *)(uintptr_t)cand;
    nearest = cand;
    if (b < seg || site - b > 128) {
      why = "window longer than 128 bytes";
      break;
    }
    if (in_exec_range((uint64_t)(uintptr_t)b,
                      (uint64_t)(uintptr_t)site + site_len)) {
      uint64_t t, prev;
      if (last_real_branch((uint64_t)(uintptr_t)b + 1,
                           (uint64_t)(uintptr_t)site + site_len, &t)) {
        /* Any earlier start would contain t too.  Start at the target
         * instead: entries there execute our jump. */
        if (!forced && t < (uint64_t)(uintptr_t)site &&
            t + 5 <= (uint64_t)(uintptr_t)site + site_len &&
            insn_start_before(t + 1, &prev) && prev == t) {
          forced = t;
          cand = t;
          continue;
        }
        why = "real branch target inside window";
        break;
      }
      uint8_t *q = b;
      int ok = 1;
      while (q < site) {
        cs_insn *ins = NULL;
        size_t got = cs_disasm(h, q, (size_t)(site - q),
                               (uint64_t)(uintptr_t)q, 1, &ins);
        if (!got) { why = "decode failed"; ok = 0; break; }
        int reloc = window_insn_ok(h, &ins[0], dst + (q - b), b, site);
        size_t len = ins[0].size;
        if (!reloc || q + len > site) {
          if (getenv("ELFONMAC_VERBOSE"))
            fprintf(stderr, "[STEAL] %p unrelocatable at %p id=%u %s %s\n",
                    (void *)site, (void *)q, (unsigned)ins[0].id,
                    ins[0].mnemonic, ins[0].op_str);
          why = reloc ? "instruction extends past site"
                      : "unrelocatable instruction";
          cs_free(ins, got);
          ok = 0;
          break;
        }
        cs_free(ins, got);
        q += len;
      }
      if (ok && q == site && b + 5 <= site + site_len) { best = b; break; }
    }
    if (forced)
      break;
    uint64_t prev;
    if (!insn_start_before(cand, &prev))
      break;
    cand = prev;
  }
  cs_close(&h);
  if (!best && getenv("ELFONMAC_VERBOSE"))
    fprintf(stderr, "[STEAL] %p no window: %s (nearest=%#llx dist=%lld n=%zu)\n",
            (void *)site, why, (unsigned long long)nearest,
            (long long)((int64_t)(uintptr_t)site - (int64_t)nearest),
            n_insn_starts);
  return best;
}

/* ---- persistent AOT metadata -------------------------------------
 * The discovery passes below are the expensive part of loading a large
 * module. Their complete output (syscall sites, %fs/%gs descriptors,
 * prefix candidates, branch targets and immediate patches) is serialized
 * into the cache keyed by the SHA-256 of the segment bytes, and every
 * entry is validated against those bytes before use. */
#define AOT_META_SCHEMA 4u

struct aot_w {
  uint8_t *p;
  size_t len, cap;
  int bad;
};
static void aot_w_put(struct aot_w *w, const void *p, size_t n) {
  if (!w->bad && w->len + n > w->cap) {
    size_t cap = w->cap ? w->cap : 4096;
    while (cap < w->len + n)
      cap *= 2;
    uint8_t *q = realloc(w->p, cap);
    if (!q)
      w->bad = 1;
    else {
      w->p = q;
      w->cap = cap;
    }
  }
  if (w->bad)
    return;
  memcpy(w->p + w->len, p, n);
  w->len += n;
}
static void aot_w_u32(struct aot_w *w, uint32_t v) { aot_w_put(w, &v, 4); }
static void aot_w_u64(struct aot_w *w, uint64_t v) { aot_w_put(w, &v, 8); }

struct aot_r {
  const uint8_t *p;
  size_t len, off;
  int bad;
};
static void aot_r_get(struct aot_r *r, void *out, size_t n) {
  if (r->bad || n > r->len - r->off) {
    r->bad = 1;
    return;
  }
  memcpy(out, r->p + r->off, n);
  r->off += n;
}
static uint32_t aot_r_u32(struct aot_r *r) { uint32_t v = 0; aot_r_get(r, &v, 4); return v; }
static uint64_t aot_r_u64(struct aot_r *r) { uint64_t v = 0; aot_r_get(r, &v, 8); return v; }
static int64_t aot_r_i64(struct aot_r *r) { int64_t v = 0; aot_r_get(r, &v, 8); return v; }

/* Discovery depends on these switches, not only on the bytes. */
static uint32_t aot_config_word(void) {
  uint32_t hash = 2166136261u;
  hash = (hash ^ (getenv("ELFONMAC_NO_IMM") != NULL)) * 16777619u;
  hash = (hash ^ (uint32_t)n_exec_ranges) * 16777619u;
  for (int i = 0; i < n_exec_ranges; i++) {
    uint64_t values[] = {exec_ranges[i].addr, (uint64_t)exec_ranges[i].size};
    for (size_t j = 0; j < sizeof(values) / sizeof(values[0]); j++)
      for (unsigned byte = 0; byte < sizeof(values[j]); byte++)
        hash = (hash ^ (uint8_t)(values[j] >> (byte * 8))) * 16777619u;
  }
  return hash;
}

static void aot_meta_save(uint8_t *seg, size_t size, const uint64_t *sites, size_t nsites,
                         const imm_patch_t *imms, size_t nimms,
                         const imm_patch_t *fsimms, size_t nfs) {
  if (!eom_aot_enabled())
    return;
  uint8_t digest[EOM_AOT_DIGEST_LEN];
  eom_sha256(seg, size, digest);
  struct aot_w w = {0};
  aot_w_u32(&w, AOT_META_SCHEMA);
  aot_w_u32(&w, aot_config_word());
  aot_w_u32(&w, (uint32_t)nsites);
  aot_w_u32(&w, (uint32_t)nimms);
  aot_w_u32(&w, (uint32_t)nfs);
  aot_w_u32(&w, (uint32_t)n_branch_targets);
  aot_w_u32(&w, (uint32_t)n_syscall_prefixes);
  aot_w_u32(&w, (uint32_t)(branch_targets_full ? 1 : 0));
  for (size_t i = 0; i < nsites; i++) {
    uint64_t off = sites[i] - (uint64_t)(uintptr_t)seg;
    aot_w_u64(&w, off);
  }
  for (size_t i = 0; i < n_syscall_prefixes; i++) {
    uint64_t off = syscall_prefixes[i] - (uint64_t)(uintptr_t)seg;
    aot_w_u64(&w, off);
  }
  for (int i = 0; i < n_branch_targets; i++) {
    uint64_t off = branch_targets[i] - (uint64_t)(uintptr_t)seg;
    aot_w_u64(&w, off);
  }
  for (size_t i = 0; i < nfs; i++) {
    const imm_patch_t *m = &fsimms[i];
    aot_w_u32(&w, (uint32_t)m->off);
    aot_w_u32(&w, (uint32_t)m->len);
    aot_w_u32(&w, (uint32_t)m->reg);
    aot_w_u32(&w, (uint32_t)m->op);
    aot_w_u64(&w, (uint64_t)m->disp);
    aot_w_u32(&w, (uint32_t)m->seg);
    aot_w_u32(&w, (m->op == 9 || m->op == 10 || m->op == 11) ? 1 : 0);
    if (m->op == 9 || m->op == 10 || m->op == 11)
      aot_w_put(&w, (const void *)(uintptr_t)m->addr, sizeof(fs_access_t));
  }
  for (size_t i = 0; i < nimms; i++) {
    const imm_patch_t *m = &imms[i];
    aot_w_u32(&w, (uint32_t)m->off);
    aot_w_u32(&w, (uint32_t)m->len);
    aot_w_u32(&w, (uint32_t)m->reg);
    aot_w_u32(&w, (uint32_t)m->op);
    aot_w_u64(&w, (uint64_t)m->disp);
    aot_w_u32(&w, (uint32_t)m->seg);
    aot_w_u64(&w, m->op == 8 ? m->addr - (uint64_t)img_bias : 0);
  }
  if (!w.bad)
    eom_aot_store(digest, (uint32_t)arch_machine(), w.p, w.len);
  free(w.p);
}

/* 1 when the full discovery output was restored from the cache. */
static int aot_meta_restore(uint8_t *seg, size_t size, uint64_t *sites,
                           size_t *nsites, imm_patch_t *imms, size_t *nimms,
                           imm_patch_t *fsimms, size_t *nfs) {
  if (!eom_aot_enabled())
    return 0;
  uint8_t digest[EOM_AOT_DIGEST_LEN];
  eom_sha256(seg, size, digest);
  void *blob = NULL;
  size_t len = 0;
  if (eom_aot_load(digest, (uint32_t)arch_machine(), &blob, &len))
    return 0;
  struct aot_r r = {blob, len, 0, 0};
  uint32_t schema = aot_r_u32(&r), config = aot_r_u32(&r);
  uint32_t ns = aot_r_u32(&r), ni = aot_r_u32(&r), nf = aot_r_u32(&r);
  uint32_t nb = aot_r_u32(&r), np = aot_r_u32(&r), bf = aot_r_u32(&r);
  int ok = !r.bad && schema == AOT_META_SCHEMA && config == aot_config_word() &&
           ns <= 16384 && ni <= 16384 && nf <= 262144 && np <= 16384 &&
           nb <= (uint32_t)MAX_BRANCH_TARGETS;
  if (ok)
    for (uint32_t i = 0; i < ns; i++) {
      uint64_t off = aot_r_u64(&r);
      if (r.bad || off + 2 > size || seg[off] != 0x0f || seg[off + 1] != 0x05) {
        ok = 0;
        break;
      }
      sites[i] = (uint64_t)(uintptr_t)(seg + off);
    }
  if (ok)
    for (uint32_t i = 0; i < np; i++) {
      uint64_t off = aot_r_u64(&r);
      if (r.bad || off >= size) { ok = 0; break; }
      syscall_prefixes[i] = (uint64_t)(uintptr_t)(seg + off);
    }
  if (ok)
    for (uint32_t i = 0; i < nb; i++) {
      uint64_t off = aot_r_u64(&r);
      if (r.bad || off >= size) { ok = 0; break; }
      record_branch_target((uint64_t)(uintptr_t)(seg + off));
    }
  size_t loaded_fs = 0;
  if (ok)
    for (uint32_t i = 0; i < nf; i++) {
      uint32_t off = aot_r_u32(&r), plen = aot_r_u32(&r), reg = aot_r_u32(&r);
      uint32_t op = aot_r_u32(&r);
      int64_t disp = aot_r_i64(&r);
      uint32_t pseg = aot_r_u32(&r), has_desc = aot_r_u32(&r);
      if (r.bad || (uint64_t)off + plen > size || has_desc > 1) { ok = 0; break; }
      fsimms[i] = (imm_patch_t){.off = off, .len = plen, .reg = (int)reg, .op = (int)op,
                               .disp = disp, .seg = (int)pseg, .addr = 0};
      if (has_desc) {
        fs_access_t *d = calloc(1, sizeof(*d));
        if (!d) { ok = 0; break; }
        aot_r_get(&r, d, sizeof(*d));
        fsimms[i].addr = (uintptr_t)d;
      }
      loaded_fs = i + 1;
    }
  if (ok)
    for (uint32_t i = 0; i < ni; i++) {
      uint32_t off = aot_r_u32(&r), plen = aot_r_u32(&r), reg = aot_r_u32(&r);
      uint32_t op = aot_r_u32(&r);
      int64_t disp = aot_r_i64(&r);
      uint32_t pseg = aot_r_u32(&r), vaddr = 0;
      uint64_t av = aot_r_u64(&r);
      vaddr = (uint32_t)av;
      if (r.bad || (uint64_t)off + plen > size) { ok = 0; break; }
      imms[i] = (imm_patch_t){.off = off, .len = plen, .reg = (int)reg, .op = (int)op,
                             .disp = disp, .seg = (int)pseg,
                             .addr = op == 8 ? (uint64_t)vaddr + (uint64_t)img_bias : 0};
    }
  if (!ok) { /* release descriptors from a rejected entry */
    for (size_t i = 0; i < loaded_fs; i++)
      if (fsimms[i].addr && (fsimms[i].op == 9 || fsimms[i].op == 10 || fsimms[i].op == 11))
        free((void *)(uintptr_t)fsimms[i].addr);
    *nsites = 0;
    *nimms = 0;
    *nfs = 0;
    n_branch_targets = 0;
    branch_targets_full = 0;
    free(blob);
    return 0;
  }
  *nsites = ns;
  *nimms = ni;
  *nfs = nf;
  n_syscall_prefixes = np;
  branch_targets_full = bf ? 1 : 0;
  free(blob);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[AOT] hit seg=%p sites=%u fs=%u imms=%u branches=%u\n",
            (void *)seg, ns, nf, ni, nb);
  return 1;
}

/* Linear decode used when the patch metadata came from the AOT cache:
 * the window search still needs instruction boundaries and the targets of
 * real branches.  Runs before anything is patched. */
static void scan_instruction_boundaries(uint8_t *seg, size_t size) {
  csh h;
  if (cs_open(CS_ARCH_X86, CS_MODE_64, &h) != CS_ERR_OK)
    return;
  cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
  int ranges = n_exec_ranges ? n_exec_ranges : 1;
  for (int ri = 0; ri < ranges; ri++) {
    uint64_t vaddr = n_exec_ranges ? exec_ranges[ri].addr : img_vmin;
    size_t rsize = n_exec_ranges ? exec_ranges[ri].size : size;
    if (vaddr < img_vmin || vaddr + rsize > img_vmax)
      continue;
    uint8_t *base = (uint8_t *)(uintptr_t)(img_vmin + (uint64_t)img_bias);
    uint64_t seg_vaddr = img_vmin + (uint64_t)(seg - base);
    uint8_t *start = seg + (vaddr - seg_vaddr);
    if (rsize > size || start < seg || start >= seg + size ||
        rsize > size - (size_t)(start - seg))
      continue;
    cs_insn *ins = cs_malloc(h);
    if (!ins)
      continue;
    uint8_t *p = start;
    size_t rem = rsize;
    uint64_t a = vaddr;
    while (rem) {
      uint8_t *ip = p;
      const uint8_t *ca = p;
      size_t crem = rem;
      uint64_t caddr = a;
      if (!cs_disasm_iter(h, &ca, &crem, &caddr, ins)) {
        p++; rem--; a++;
        continue;
      }
      p = (uint8_t *)ca; rem = crem; a = caddr;
      insn_starts_add((uint64_t)(uintptr_t)ip);
      if ((cs_insn_group(h, ins, CS_GRP_JUMP) ||
           cs_insn_group(h, ins, CS_GRP_CALL)) && ins->detail) {
        cs_x86 *bx = &ins->detail->x86;
        for (int oi = 0; oi < bx->op_count; oi++)
          if (bx->operands[oi].type == X86_OP_IMM) {
            record_real_branch_target((uint64_t)bx->operands[oi].imm +
                                      (uint64_t)img_bias);
            break;
          }
      }
    }
    cs_free(ins, 1);
  }
  cs_close(&h);
  if (n_insn_starts > 1)
    qsort(insn_starts, n_insn_starts, sizeof(*insn_starts), cmp_u64);
  sort_branch_targets();
  real_targets_ready = 1;
}

void arch_patch_segment(void *seg, size_t size) {
  init_jit();
  insn_starts_reset();
  if (!hook_stack_top) {
    void *p = mmap(NULL, 1024 * 1024, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED)
      die("mmap hook stack");
    hook_stack_top = ((uint64_t)p + 1024 * 1024 - 16) & ~0xFULL;
    hook_stack_leaf_enabled = !getenv("EOM_X86_LEGACY_STACK") &&
                              eom_x86_hook_stack_supported();
    publish_hook_stack(hook_stack_top - 256);
  }
  /* SIGTRAP remains for TLS fixups only, never for syscalls. */
  install_tls_trap_handler();

  /* Capstone: lista de imediatos absolutos antes de qualquer patch */
  static imm_patch_t imms[16384], fsimms[262144];
  size_t nfs = 0, nimms = 0;
  static uint64_t sites[16384];
  n_branch_targets = 0;
  branch_targets_full = 0;
  n_real_branch_targets = 0;
  real_branch_targets_full = 0;
  real_targets_ready = 0;
  n_syscall_prefixes = 0;
  size_t nsites = 0;
  int aot_hit = aot_meta_restore(seg, size, sites, &nsites, imms, &nimms, fsimms, &nfs);
  if (!aot_hit) {
    nimms = collect_imm_patches(seg, size, imms, 16384, NULL, 0, NULL);
    if (getenv("ELFONMAC_NO_IMM"))
      nimms = 0;
    nsites = collect_code_info(seg, size, sites, 16384, fsimms, 262144, &nfs);
    /* Executable ranges may be visited out of address order. */
    if (n_insn_starts > 1)
      qsort(insn_starts, n_insn_starts, sizeof(*insn_starts), cmp_u64);
    real_targets_ready = 1;
    aot_meta_save(seg, size, sites, nsites, imms, nimms, fsimms, nfs);
  } else {
    scan_instruction_boundaries((uint8_t *)seg, size);
  }
  /* A full table may have silently discarded sites. Do not execute an
   * image containing potentially unmediated Linux syscalls or TLS access. */
  if (nsites >= 16384 || nimms >= 16384 || nfs >= 262144) {
    fprintf(stderr, "[JIT] patch table capacity exhausted; refusing guest image\n");
    _exit(127);
  }
  size_t hooks_here = 0, stolen_here = 0, prefix_hooks = 0;
  g_tls_traps = 0;
  /* Highest guest address already written by a patch in this segment.
   * A backward window must start at or after it. */
  uint64_t patched_end = 0;
  for (size_t i = 0; i < nsites; i++) {
    uint8_t *p = seg + (sites[i] - (uint64_t)seg);
    if (getenv("ELFONMAC_DEBUG") && (p[0] == 0xE9 || p[0] == 0xCC))
      fprintf(stderr, "[JIT-ODD] site=%p first=%02x second=%02x\n", p, p[0],
              p[1]);
    /* Overlapping executable ranges may report an already patched site. */
    if (p[0] != 0x0F || p[1] != 0x05)
      continue;
    size_t tlen = 0, tcopy = 0;
    uint64_t tret = 0;
    int64_t jit_delta = (int64_t)(uintptr_t)jit_cur - (int64_t)(uintptr_t)(p + 5);
    size_t off = (size_t)(p - (uint8_t *)seg);
    /* Replay a complete `mov eax,imm32' in the trampoline and jump from
     * the MOV, leaving only NOPs at the syscall. */
    int prefix_ok = off >= 5 && p[-5] == 0xB8 &&
                    has_syscall_prefix(sites[i]) &&
                    in_exec_range(sites[i] - 5, sites[i] + 2) &&
                    !has_incoming_real_branch(sites[i] - 4, sites[i] + 2) &&
                    !patch_overlaps(off - 5, off + 2, imms, nimms) &&
                    !patch_overlaps(off - 5, off + 2, fsimms, nfs);
    int64_t prefix_delta = (int64_t)(uintptr_t)jit_cur - (int64_t)(uintptr_t)p;
    if (prefix_ok && prefix_delta >= INT32_MIN && prefix_delta <= INT32_MAX) {
      if ((jit_cur - jit_base) + TRAMP_SIZE + 5 > JIT_SIZE)
        die("JIT prefix capacity exhausted");
      uint8_t *prefix = jit_cur;
      memcpy(jit_cur, p - 5, 5); /* mov eax, syscall number */
      jit_cur += 5;
      build_trampoline(hook_stack_top, (uint64_t)p + 2, p + 2, 0);
      p[0] = 0x90;
      p[1] = 0x90;
      int32_t rel = (int32_t)((int64_t)(uintptr_t)prefix - (int64_t)(uintptr_t)p);
      p[-5] = 0xE9;
      memcpy(p - 4, &rel, 4);
      if (sites[i] + 2 > patched_end)
        patched_end = sites[i] + 2;
      ++prefix_hooks;
      continue;
    }
    int tail_ok = steal_tail(seg, size, sites[i] + 2, 3, &tlen, &tcopy, &tret);
    int safe_tail = jit_delta >= INT32_MIN && jit_delta <= INT32_MAX &&
                    size - off >= 5 && tail_ok &&
                    in_exec_range(sites[i], sites[i] + 2 + tlen) &&
                    (tret == sites[i] + 2 + tlen || in_exec_range(tret, tret + 1)) &&
                    !has_incoming_real_branch(sites[i] + 2, sites[i] + 2 + tlen) &&
                    !patch_overlaps(off + 2, off + 2 + tlen, imms, nimms) &&
                    !patch_overlaps(off + 2, off + 2 + tlen, fsimms, nfs);
    if (safe_tail) {
      if ((jit_cur - jit_base) + TRAMP_SIZE > JIT_SIZE)
        die("JIT region exhausted");
      uint8_t *tramp = build_trampoline(hook_stack_top, tret, p + 2, tcopy);
      int32_t rel = (int32_t)((int64_t)tramp - ((int64_t)p + 5));
      p[0] = 0xE9;
      memcpy(p + 1, &rel, 4);
      for (size_t k = 5; k < 2 + tlen; ++k)
        p[k] = 0x90;
      if (n_direct_patches < 16384) {
        direct_patches[n_direct_patches].site = sites[i];
        direct_patches[n_direct_patches].tail_addr = g_last_tail_addr;
        n_direct_patches++;
      }
      if (sites[i] + 2 + tlen > patched_end)
        patched_end = sites[i] + 2 + tlen;
      hooks_here++;
      continue;
    }
    /* No room after the syscall: steal whole instructions before it and
     * replay them in the JIT before entering the trampoline. */
    uint8_t *b = find_backward_window((uint8_t *)seg, p, jit_cur, 2);
    if (!b && getenv("ELFONMAC_VERBOSE"))
      fprintf(stderr, "[STEAL] no window for %p (boundaries=%zu)\n",
              (void *)p, n_insn_starts);
    if (b) {
      size_t boff = (size_t)(b - (uint8_t *)seg);
      int64_t rel = (int64_t)(uintptr_t)jit_cur - ((int64_t)(uintptr_t)b + 5);
      int ok = rel >= INT32_MIN && rel <= INT32_MAX &&
               (jit_cur - jit_base) + TRAMP_SIZE + (size_t)(p - b) + 5 <= JIT_SIZE &&
               !patch_overlaps(boff, off + 2, imms, nimms) &&
               !patch_overlaps(boff, off + 2, fsimms, nfs) &&
               (uint64_t)(uintptr_t)b >= patched_end;
      if (!ok && getenv("ELFONMAC_VERBOSE"))
        fprintf(stderr,
                "[STEAL] %p window %p rejected rel=%lld overlap_imm=%d "
                "overlap_fs=%d prev=%d\n",
                (void *)p, (void *)b, (long long)rel,
                (int)patch_overlaps(boff, off + 2, imms, nimms),
                (int)patch_overlaps(boff, off + 2, fsimms, nfs),
                (int)(i != 0 && sites[i - 1] + 5 > (uint64_t)(uintptr_t)b));
      if (ok) {
        relocate_window(jit_cur, b, (size_t)(p - b));
        jit_cur += (size_t)(p - b);
        build_trampoline(hook_stack_top, (uint64_t)p + 2, p + 2, 0);
        int32_t rel32 = (int32_t)rel;
        b[0] = 0xE9;
        memcpy(b + 1, &rel32, 4);
        for (size_t k = 5; k < (size_t)(p - b) + 2; ++k)
          b[k] = 0x90;
        if (sites[i] + 2 > patched_end)
          patched_end = sites[i] + 2;
        stolen_here++;
        continue;
      }
    }
    fprintf(stderr,
            "[JIT] unsupported x86 syscall at %p (image offset %#zx): no safe "
            "direct trampoline window or rel32 range\n",
            (void *)p, off);
    if (getenv("ELFONMAC_VERBOSE")) {
      uint8_t *d = p - 32;
      fprintf(stderr, "[JIT] bytes:");
      for (int k = 0; k < 48; k++)
        fprintf(stderr, "%s%02x", d + k == p ? " |" : " ", d[k]);
      fprintf(stderr, "\n");
    }
    die("unpatchable syscall site");
  }


  /* troca cada `mov $imm32,%reg' por um salto ao helper de 64 bits */
  for (size_t i = 0; i < nimms; i++) {
    imm_patch_t *m = &imms[i];
    uint8_t *site = (uint8_t *)seg + m->off;
    if (getenv("ELFONMAC_IMMDBG"))
      fprintf(stderr, "[IMMPATCH] site=%p reg=%d target=%#llx len=%zu\n",
              (void *)site, m->reg, (unsigned long long)m->addr, m->len);
    uint64_t ret = (uint64_t)(site + 5);
    void *h = m->op == 0 ? emit_imm_helper(m->addr, m->reg, ret)
                         : m->op == 8
                               ? emit_imm_mem_helper(m->addr, m->reg, m->disp, ret)
                               : emit_arith_helper(m->addr, m->reg, m->op, ret);
    /* o E9 tem 5 bytes: RIP apos ele e site+5 (nao site+len) */
    int64_t delta=(int64_t)h-((int64_t)site+5);
    if(delta<INT32_MIN||delta>INT32_MAX)die("x86 immediate helper out of range");
    int32_t rel=(int32_t)delta;
    site[0] = 0xE9;
    memcpy(site + 1, &rel, 4);
    for (size_t k = 5; k < m->len; k++)
      site[k] = 0x90; /* nop no espaco restante */
    uint64_t e = (uint64_t)(uintptr_t)site + (m->len > 5 ? m->len : 5);
    if (e > patched_end)
      patched_end = e;
  }
  for (size_t i = 0; i < nfs; i++) {
    imm_patch_t *m = &fsimms[i];
    uint8_t *site = (uint8_t *)seg + m->off;
    uint64_t ret = (uint64_t)(site + m->len);
    if (m->op == 10 || m->op == 11) {
      /* SSE TLS access: spill/restore the XMM register below the red zone and
       * copy the memory side from C, where guest_fs_base is available. */
      const fs_access_t *access = (const fs_access_t *)(uintptr_t)m->addr;
      int load = !access->store;
      uint8_t *b = NULL;
      int trap = 0;
      if (m->len < 5) {
        b = find_backward_window((uint8_t *)seg, site, jit_cur, m->len);
        if (b) {
          size_t boff = (size_t)(b - (uint8_t *)seg);
          /* No instruction boundary can exist inside this decoded
           * instruction, so only the window itself and earlier patches
           * need checking. */
          if (patch_overlaps(boff, m->off + m->len, imms, nimms) ||
              patch_overlaps(boff, m->off, fsimms, nfs) ||
              (uint64_t)(uintptr_t)b < patched_end)
            b = NULL;
        }
        if (!b)
          trap = 1;
      }
      /* Allow the emitter's full capacity plus the SSE spill/restore wrappers. */
      if ((jit_cur - jit_base) + TRAMP_SIZE + 64 +
              (b ? (size_t)(site - b) : 0) > JIT_SIZE)
        die("JIT region exhausted (FS SSE)");
      uint8_t *entry = jit_cur;
      if (b) {
        relocate_window(jit_cur, b, (size_t)(site - b));
        jit_cur += (size_t)(site - b);
      }
      uint8_t *prefix = jit_cur;
      emit_fs_sse_stack_adjust(&jit_cur, -FS_SSE_STACK_SPACE);
      if (!load)
        emit_fs_sse_spill(&jit_cur, access->reg, 0, access->width);
      uint8_t *to_tramp = jit_cur;
      jit_cur[0] = 0xE9;
      jit_cur += 5;
      uint8_t *suffix = jit_cur;
      if (load)
        emit_fs_sse_spill(&jit_cur, access->reg, 1, access->width);
      emit_fs_sse_stack_adjust(&jit_cur, FS_SSE_STACK_SPACE);
      /* jmp *0(%rip), followed by the absolute guest resume address. */
      static const uint8_t jump[] = {0xff, 0x25, 0, 0, 0, 0};
      memcpy(jit_cur, jump, sizeof(jump));
      jit_cur += sizeof(jump);
      memcpy(jit_cur, &ret, sizeof(ret));
      jit_cur += sizeof(ret);
      uint8_t *tramp = jit_cur;
      size_t tn = emit_hook_trampoline(tramp, (size_t)(jit_base + JIT_SIZE - tramp),
                              (uintptr_t)elfonmac_get_hook_stack,
                               (uintptr_t)apply_guest_fs_sse, m->addr, 0,
                              (uintptr_t)suffix, NULL, 0, NULL, 0);
      if (!tn)
        die("FS SSE trampoline capacity");
      jit_cur += tn;
      int32_t trel = (int32_t)((int64_t)tramp - ((int64_t)to_tramp + 5));
      memcpy(to_tramp + 1, &trel, 4);
      if (!b && trap) {
        register_tls_trap(site, prefix);
        if ((uint64_t)(uintptr_t)site + 2 > patched_end)
          patched_end = (uint64_t)(uintptr_t)site + 2;
        continue;
      }
      if (!b) {
        int64_t rel = (int64_t)prefix - ((int64_t)site + 5);
        if (rel < INT32_MIN || rel > INT32_MAX)
          die("FS SSE jump out of range");
        int32_t rel32 = (int32_t)rel;
        site[0] = 0xE9;
        memcpy(site + 1, &rel32, sizeof(rel32));
        for (size_t k = 5; k < m->len; k++)
          site[k] = 0x90;
      } else {
        int64_t rel = (int64_t)(uintptr_t)entry - ((int64_t)(uintptr_t)b + 5);
        if (rel < INT32_MIN || rel > INT32_MAX)
          die("FS SSE stolen jump out of range");
        int32_t rel32 = (int32_t)rel;
        b[0] = 0xE9;
        memcpy(b + 1, &rel32, sizeof(rel32));
        for (size_t k = 5; k < (size_t)(site - b) + m->len; k++)
          b[k] = 0x90;
      }
      if ((uint64_t)(uintptr_t)site + m->len > patched_end)
        patched_end = (uint64_t)(uintptr_t)site + m->len;
      continue;
    }
    if (m->op == 9) {
      uint64_t resume = (uint64_t)(site + m->len);
      uint64_t tret = resume;
      uint8_t *b = NULL;
      int trap = 0;
      if (m->len < 5) {
        /* Indirect entries can target the next instruction, so don't steal
         * forward bytes from a short TLS access. */
        b = find_backward_window((uint8_t *)seg, site, jit_cur, m->len);
        if (b) {
          size_t boff = (size_t)(b - (uint8_t *)seg);
          if (patch_overlaps(boff, m->off + m->len, imms, nimms) ||
              patch_overlaps(boff, m->off, fsimms, nfs) ||
              (uint64_t)(uintptr_t)b < patched_end)
            b = NULL;
        }
        if (!b)
          trap = 1;
      }
      uint8_t *entry = jit_cur;
      if (b) {
        relocate_window(jit_cur, b, (size_t)(site - b));
        jit_cur += (size_t)(site - b);
      }
      uint8_t *tramp = jit_cur;
      size_t n = emit_hook_trampoline(tramp, (size_t)(jit_base + JIT_SIZE - tramp),
                              (uintptr_t)elfonmac_get_hook_stack, (uintptr_t)fs_access,
                              m->addr, 0, tret, NULL, 0, NULL, 1);
      if (!n)
        die("FS trampoline capacity");
      jit_cur += n;
      size_t cover = m->len;
      if (!b && trap) {
        register_tls_trap(site, tramp);
        if ((uint64_t)(uintptr_t)site + 2 > patched_end)
          patched_end = (uint64_t)(uintptr_t)site + 2;
        continue;
      }
      if (!b) {
        int64_t delta = (int64_t)tramp - ((int64_t)site + 5);
        if (delta < INT32_MIN || delta > INT32_MAX)
          die("FS jump out of range");
        int32_t rel = (int32_t)delta;
        site[0] = 0xE9;
        memcpy(site + 1, &rel, 4);
        for (size_t k = 5; k < cover; k++)
          site[k] = 0x90;
      } else {
        int64_t delta = (int64_t)(uintptr_t)entry - ((int64_t)(uintptr_t)b + 5);
        if (delta < INT32_MIN || delta > INT32_MAX)
          die("FS stolen jump out of range");
        int32_t rel = (int32_t)delta;
        b[0] = 0xE9;
        memcpy(b + 1, &rel, 4);
        for (size_t k = 5; k < (size_t)(site - b) + m->len; k++)
          b[k] = 0x90;
      }
      if ((uint64_t)(uintptr_t)site + cover > patched_end)
        patched_end = (uint64_t)(uintptr_t)site + cover;
      continue;
    }
    uint64_t resume = (uint64_t)(site + m->len);
    uint64_t tret = resume;
    const uint8_t *ftail = NULL;
    size_t ftail_len = 0, fsteal = 0;
    uint8_t *b = NULL;
    int trap = 0;
    if (m->len < 5) {
      size_t st = 0, cp = 0;
      uint64_t cand = resume;
      if (steal_tail(seg, size, resume, 5 - m->len, &st, &cp, &cand) &&
          in_exec_range(resume, resume + st) &&
          !has_incoming_branch(resume, resume + st) &&
          !patch_overlaps(m->off + m->len, m->off + m->len + st, imms, nimms) &&
          !patch_overlaps(m->off + m->len, m->off + m->len + st, fsimms, nfs)) {
        ftail = site + m->len;
        ftail_len = cp;
        fsteal = st;
        tret = cand;
      } else {
        b = find_backward_window((uint8_t *)seg, site, jit_cur, m->len);
        if (b) {
          size_t boff = (size_t)(b - (uint8_t *)seg);
          if (patch_overlaps(boff, m->off + m->len, imms, nimms) ||
              patch_overlaps(boff, m->off, fsimms, nfs) ||
              (uint64_t)(uintptr_t)b < patched_end)
            b = NULL;
        }
        if (!b)
          trap = 1;
      }
    }
    uint8_t *entry = jit_cur;
    if (b) {
      relocate_window(jit_cur, b, (size_t)(site - b));
      jit_cur += (size_t)(site - b);
    }
    void *h = m->op
                  ? emit_fs_arith_helper(m->reg, m->disp, m->op, tret, m->seg,
                                         ftail, ftail_len)
                  : emit_fs_helper(m->reg, m->disp, tret, m->seg, ftail, ftail_len);
    size_t cover = m->len + fsteal;
    if (!b && trap) {
      register_tls_trap(site, h);
      if ((uint64_t)(uintptr_t)site + 2 > patched_end)
        patched_end = (uint64_t)(uintptr_t)site + 2;
      continue;
    }
    if (!b) {
      int64_t delta=(int64_t)h-((int64_t)site+5);
      if(delta<INT32_MIN||delta>INT32_MAX)die("x86 FS helper out of range");
      int32_t rel=(int32_t)delta;
      site[0] = 0xE9;
      memcpy(site + 1, &rel, 4);
      for (size_t k = 5; k < cover; k++)
        site[k] = 0x90;
    } else {
      int64_t delta=(int64_t)(uintptr_t)entry-((int64_t)(uintptr_t)b+5);
      if(delta<INT32_MIN||delta>INT32_MAX)die("x86 FS stolen jump out of range");
      int32_t rel=(int32_t)delta;
      b[0] = 0xE9;
      memcpy(b + 1, &rel, 4);
      for (size_t k = 5; k < (size_t)(site - b) + m->len; k++)
        b[k] = 0x90;
    }
    uint64_t e = (uint64_t)(uintptr_t)site + cover;
    if (e > patched_end)
      patched_end = e;
  }
  if (elfonmac_verbose)
    fprintf(stderr,
            "[JIT] %zu direct tail, %zu direct prefix, %zu stolen, %zu TLS "
            "breakpoints, %zu immediates, %zu TLS(FS)\n",
            hooks_here, prefix_hooks, stolen_here, g_tls_traps, nimms, nfs);
  insn_starts_reset();
}

/* ------------------------------------------------------------------ */
/*  Entrada no codigo Linux                                            */
/* ------------------------------------------------------------------ */
__attribute__((naked, noreturn)) static void enter_linux(uint64_t entry,
                                                         uint64_t rsp) {
  __asm__ volatile("mov %rsi, %rsp\n\tjmp *%rdi");
}

void arch_enter(void *entry, int argc, const char **argv) {
  guest_argv_global = argv;
  guest_argc_global = argc;
  if (getenv("ELFONMAC_VERBOSE")) {
    int ldt = eom_ldt_probe();
    fprintf(stderr, "[+] LDT/native FS: %s\n",
            ldt > 0 ? "supported" : ldt == 0 ? "denied" : "not applicable");
  }
  /*
   * Os slots de dados do trampoline ficam na mesma pagina do codigo,
   * portanto a regiao precisa ser RWX (binario sem hardened runtime).
   */
  if (mprotect(jit_base, JIT_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC) < 0)
    die("mprotect jit RWX");

  extern const char **g_guest_envp;
  extern int g_guest_envc;
  extern const char *g_guest_elf;
  extern const uint64_t *g_guest_auxv;
  uint64_t at_base = 0;
  if (g_guest_auxv)
    for (size_t i = 0; g_guest_auxv[i]; i += 2)
      if (g_guest_auxv[i] == 7) {
        at_base = g_guest_auxv[i + 1];
        break;
      }
  size_t stack_size=eom_guest_stack_bytes(8ULL*1024*1024);
  size_t guard=(size_t)sysconf(_SC_PAGESIZE);
  int stack_exec=eom_guest_stack_exec();
  void *mem=mmap(NULL,stack_size+guard,PROT_READ|PROT_WRITE|(stack_exec?PROT_EXEC:0),MAP_PRIVATE|MAP_ANON,-1,0);
  if(mem==MAP_FAILED&&stack_exec){
    fprintf(stderr,"[-] executable guest stack unavailable: %s\n",strerror(errno));
    mem=mmap(NULL,stack_size+guard,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
  }
  if(mem==MAP_FAILED)die("mmap guest stack");
  if(mprotect(mem,guard,PROT_NONE))die("protect guest stack guard");
  uint64_t aux[]={
    3,aux_phdr,4,aux_phent,5,aux_phnum,6,g_guest_page_size,
    7,at_base,9,aux_entry,11,(uint64_t)hook_getuid(),12,(uint64_t)hook_geteuid(),
    13,(uint64_t)hook_getgid(),14,(uint64_t)hook_getegid(),
    17,100,23,0
  };
  unsigned char random[16];arc4random_buf(random,sizeof(random));
  uintptr_t q;
  /* Always scan for the NULL element that push_string rejects with EFAULT;
   * print only when one is found so the next failing apk trigger is caught. */
  if (!g_guest_envp && g_guest_envc)
    fprintf(stderr, "[EXECDBG] g_guest_envp=NULL envc=%d exec=%s\n",
            g_guest_envc, g_guest_elf ? g_guest_elf : "(null)");
  for (int i = 0; i < argc; i++)
    if (!argv[i])
      fprintf(stderr, "[EXECDBG] argv[%d]=NULL argc=%d exec=%s\n", i, argc,
              g_guest_elf ? g_guest_elf : "(null)");
  for (int i = 0; i < g_guest_envc; i++)
    if (g_guest_envp && !g_guest_envp[i]) {
      extern char **environ;
      fprintf(stderr,
              "[EXECDBG] envp[%d]=NULL envc=%d exec=%s envp=%p environ=%p\n",
              i, g_guest_envc, g_guest_elf ? g_guest_elf : "(null)",
              (void *)(uintptr_t)g_guest_envp, (void *)(uintptr_t)environ);
      for (int k = 0; k < g_guest_envc && k < 8; k++)
        fprintf(stderr, "[EXECDBG]   envp[%d]=%p\n", k,
                (void *)(uintptr_t)g_guest_envp[k]);
      for (int k = 0; environ && environ[k] && k < 10; k++)
        fprintf(stderr, "[EXECDBG]   environ[%d]=%s\n", k, environ[k]);
      break;
    }
  if (!g_guest_elf && argc && !argv[0])
    fprintf(stderr, "[EXECDBG] execfn candidate argv[0]=NULL argc=%d\n", argc);
  if(eom_stack_build((char *)mem+guard,stack_size,argc,argv,g_guest_envp,
                     (size_t)g_guest_envc,aux,sizeof(aux)/sizeof(aux[0])/2,
                     random,g_guest_elf?g_guest_elf:(argc?argv[0]:""),&q))
    die("build guest initial stack");

  if (elfonmac_verbose)
    fprintf(stderr, "[+] Linux stack @ 0x%llx -> entry %p\n",
            (unsigned long long)q, entry);
  enter_linux((uint64_t)(uintptr_t)entry, q);
}

void arch_patch_module(void *base, uint64_t vaddr_lo, size_t size, int is_dyn) {
  struct timespec began;
  clock_gettime(CLOCK_MONOTONIC, &began);
  uint64_t svmin = img_vmin, svmax = img_vmax;
  int64_t sbias = img_bias;
  int sdyn = img_is_dyn;
  int nrange = n_exec_ranges;
  exec_range_t saved[MAX_EXEC_RANGES];
  memcpy(saved, exec_ranges, (size_t)nrange * sizeof(*saved));
  img_vmin = vaddr_lo;
  img_vmax = vaddr_lo + size;
  img_bias = (int64_t)(uintptr_t)base - (int64_t)vaddr_lo;
  img_is_dyn = is_dyn;
  n_exec_ranges = 0;
  uint64_t segment_end = vaddr_lo + size;
  if (nrange == 0) {
    arch_add_exec_range(vaddr_lo, size);
  } else {
    for (int i = 0; i < nrange; i++) {
      uint64_t range_start = saved[i].addr;
      uint64_t range_size = (uint64_t)saved[i].size;
      if (range_size > UINT64_MAX - range_start)
        continue;
      uint64_t range_end = range_start + range_size;
      if (range_start < vaddr_lo)
        range_start = vaddr_lo;
      if (range_end > segment_end)
        range_end = segment_end;
      if (range_start < range_end)
        arch_add_exec_range(range_start, (size_t)(range_end - range_start));
    }
  }
  if (n_exec_ranges)
    arch_patch_segment(base, size);
  img_vmin = svmin; img_vmax = svmax; img_bias = sbias; img_is_dyn = sdyn;
  n_exec_ranges = nrange;
  memcpy(exec_ranges, saved, (size_t)nrange * sizeof(*saved));
  if (getenv("ELFONMAC_DEBUG")) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long ms = (long)(now.tv_sec - began.tv_sec) * 1000 +
              (long)(now.tv_nsec - began.tv_nsec) / 1000000;
    fprintf(stderr, "[PATCH] base=%p vaddr=%#llx size=%#zx %ld ms\n", base,
            (unsigned long long)vaddr_lo, size, ms);
  }
}

/* Sem estado JIT por imagem a resetar nesta metade. */
void arch_reset_jit_region(void) {}
void eom_syscall_ring_dump(void) {}
void arch_set_arena_range(uint64_t base, uint64_t size) {
  (void)base;
  (void)size;
}
void arch_set_arena_floor(uintptr_t floor) { (void)floor; }

/* The libc stub's Variant II TLS uses the same virtual FS base as
 * ARCH_SET_FS. Never change Darwin's actual segment registers. */
void arch_register_tp(uintptr_t tp) {
  guest_fs_base=tp;
  if (tp) *(uintptr_t *)tp=tp;
  if(hook_stack_top&&!tls_hook_stack) {
    void *p=mmap(NULL,1024*1024,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
    if(p==MAP_FAILED)_exit(127);
    eom_native_thread_track_mapping(p,1024*1024);
    publish_hook_stack((uintptr_t)p+1024*1024-256);
  }
}
void arch_unregister_tp(void) {
  eom_x86_hook_stack_unregister();
  guest_fs_base=0;
  tls_hook_stack=0;
}
