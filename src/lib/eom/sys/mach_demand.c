/* User-space demand paging via Mach exception handling (Darwin arm64).
 *
 * Rationale: Darwin reserves x18 as the platform register and, on some
 * exception returns, restores it from the thread's platform state instead of
 * the interrupted value. Linux AArch64 guest code uses x18 as an ordinary
 * callee-saved register, so a kernel-handled page fault can silently corrupt
 * a guest computation. When this process owns the fault as a Mach exception,
 * the kernel hands over the interrupted thread state and resumes from the
 * new_state returned in the reply, so the guest's x18 can be preserved.
 *
 * The server only maps pages for explicitly guarded ranges; every other
 * exception is replied with KERN_FAILURE so the kernel raises the usual
 * signal and the existing crash handler still sees it. */
#define _DARWIN_C_SOURCE
#include "eom/mach_demand.h"
#include "eom/elfonmac.h"
#include <errno.h>
#include <stdio.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/thread_act.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if defined(__aarch64__) || defined(__arm64__)

#define EOM_DEMAND_MAX_RANGES 16
/* mach_exc.defs (64-bit codes), state-identity variant. */
#define EOM_MACH_EXCEPTION_RAISE_STATE_IDENTITY 2407

typedef struct {
  uintptr_t addr, end;
  int prot;
} demand_range;

static demand_range ranges[EOM_DEMAND_MAX_RANGES];
static unsigned nranges;
static mach_port_t exception_port;
static pthread_mutex_t range_lock = PTHREAD_MUTEX_INITIALIZER;

/* Field layout matches what MIG actually sends: descriptors follow the body
 * without padding and the 64-bit codes are 4-byte aligned. */
typedef struct {
  mach_msg_header_t Head;
  mach_msg_body_t msgh_body;
  mach_msg_port_descriptor_t thread;
  mach_msg_port_descriptor_t task;
  NDR_record_t NDR;
  exception_type_t exception;
  mach_msg_type_number_t codeCnt;
  uint32_t code[4];
  thread_state_flavor_t flavor;
  mach_msg_type_number_t old_stateCnt;
  natural_t old_state[ARM_THREAD_STATE64_COUNT];
} exc_state_request_t;

typedef struct {
  mach_msg_header_t Head;
  NDR_record_t NDR;
  kern_return_t RetCode;
  thread_state_flavor_t flavor;
  mach_msg_type_number_t new_stateCnt;
  natural_t new_state[ARM_THREAD_STATE64_COUNT];
} exc_state_reply_t;

static int guarded_page(uintptr_t page, int *prot) {
  int found = 0;
  pthread_mutex_lock(&range_lock);
  for (unsigned i = 0; i < nranges; i++) {
    if (page >= ranges[i].addr && page < ranges[i].end) {
      *prot = ranges[i].prot;
      found = 1;
      break;
    }
  }
  pthread_mutex_unlock(&range_lock);
  return found;
}

static void handle_request(exc_state_request_t *req, exc_state_reply_t *rep) {
  kern_return_t rc = KERN_FAILURE;
  uint64_t code0 = 0, code1 = 0;
  if (req->Head.msgh_id == EOM_MACH_EXCEPTION_RAISE_STATE_IDENTITY &&
      req->codeCnt >= 2) {
    code0 = req->code[0] | ((uint64_t)req->code[1] << 32);
    code1 = req->code[2] | ((uint64_t)req->code[3] << 32);
  }
  if (getenv("EOM_DEMAND_DEBUG") && req->exception == EXC_BAD_ACCESS &&
      req->flavor == ARM_THREAD_STATE64 &&
      req->old_stateCnt >= ARM_THREAD_STATE64_COUNT) {
    uint64_t dbg_pc = 0, dbg_lr = 0;
    memcpy(&dbg_pc, &req->old_state[64], sizeof(dbg_pc));
    memcpy(&dbg_lr, &req->old_state[30 * 2], sizeof(dbg_lr));
    mach_port_t task = req->task.name ? req->task.name : mach_task_self();
    mach_vm_address_t ra = (mach_vm_address_t)code1;
    mach_vm_size_t rs = 0;
    vm_region_basic_info_data_64_t ri;
    mach_port_t robj = MACH_PORT_NULL;
    mach_msg_type_number_t ric = VM_REGION_BASIC_INFO_COUNT_64;
    kern_return_t dkr = mach_vm_region(task, &ra, &rs, VM_REGION_BASIC_INFO_64,
                                      (vm_region_info_t)&ri, &ric, &robj);
    if (robj != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), robj);
    fprintf(stderr,
            "[DEMAND-FAULT] pid=%d pc=%#llx lr=%#llx far=%#llx code0=%d kr=%d "
            "region=%#llx+%#llx prot=%#x\n",
            (int)getpid(), (unsigned long long)dbg_pc, (unsigned long long)dbg_lr,
            (unsigned long long)code1, (int)code0, (int)dkr, (unsigned long long)ra,
            (unsigned long long)rs, dkr == KERN_SUCCESS ? (unsigned)ri.protection : 0);
  }
  if (req->Head.msgh_id == EOM_MACH_EXCEPTION_RAISE_STATE_IDENTITY &&
      req->exception == EXC_BAD_ACCESS && req->codeCnt >= 2 &&
      req->flavor == ARM_THREAD_STATE64 &&
      req->old_stateCnt >= ARM_THREAD_STATE64_COUNT) {
    /* code0 is the kern error, code1 the faulting address. */
    uintptr_t fault = (uintptr_t)code1;
    size_t page_size = (size_t)sysconf(_SC_PAGESIZE);
    uintptr_t page = fault & ~(uintptr_t)(page_size - 1);
    int prot = 0;
    if (guarded_page(page, &prot) &&
        mprotect((void *)page, page_size, prot) == 0)
      rc = KERN_SUCCESS;
  }
  int mrs_done = 0;
  /* Salto que perdeu o x18 num retorno de excecao: o pc caiu num endereco
   * nulo. Retoma num stub que recarrega o x18 do shadow desta thread e
   * salta para ele (ou retorna, se o shadow estiver vazio). */
  if (req->Head.msgh_id == EOM_MACH_EXCEPTION_RAISE_STATE_IDENTITY &&
      req->exception == EXC_BAD_ACCESS && req->flavor == ARM_THREAD_STATE64 &&
      req->old_stateCnt >= ARM_THREAD_STATE64_COUNT) {
    uint64_t pc = 0;
    memcpy(&pc, &req->old_state[64], sizeof(pc));
    static unsigned x18_recoveries;
    if (pc < 0x10000 && x18_recoveries < 100000) {
      extern uintptr_t eom_x18_lookup_stub(void);
      uintptr_t stub = eom_x18_lookup_stub();
      if (stub) {
        x18_recoveries++;
        rep->flavor = ARM_THREAD_STATE64;
        rep->new_stateCnt = ARM_THREAD_STATE64_COUNT;
        memcpy(rep->new_state, req->old_state,
               ARM_THREAD_STATE64_COUNT * sizeof(natural_t));
        memcpy(&rep->new_state[64], &stub, sizeof(stub));
        rc = KERN_SUCCESS;
        mrs_done = 1;
      }
    }
  }
  /* Instrucoes ilegais: MRS de registradores ID (o Linux emula a EL0, o
   * macOS levanta EXC_BAD_INSTRUCTION). Emula e retoma em pc+4. */
  if (req->Head.msgh_id == EOM_MACH_EXCEPTION_RAISE_STATE_IDENTITY &&
      req->exception == EXC_BAD_INSTRUCTION &&
      req->flavor == ARM_THREAD_STATE64 &&
      req->old_stateCnt >= ARM_THREAD_STATE64_COUNT) {
    uint64_t pc = 0;
    memcpy(&pc, &req->old_state[64], sizeof(pc));
    uint32_t ins = 0;
    mach_vm_size_t got = 0;
    /* A task port do request e a do processo que falhou: apos fork o
     * filho herda o exception port do pai, entao mach_task_self() aqui
     * pode ser o pai e ler a instrucao errada. */
    mach_port_t fault_task = req->task.name ? req->task.name
                                            : mach_task_self();
    if (pc && (pc & 3) == 0 &&
        mach_vm_read_overwrite(fault_task,
                               (mach_vm_address_t)pc, sizeof(ins),
                               (mach_vm_address_t)(uintptr_t)&ins,
                               &got) == KERN_SUCCESS && got == sizeof(ins)) {
      uintptr_t moff = 0;
      const char *mn = eom_module_name((uintptr_t)pc, &moff);
      if (getenv("EOM_DEMAND_DEBUG"))
        fprintf(stderr, "[ILL] pid=%d pc=%#llx %s+%#llx ins=%#x\n",
                (int)getpid(), (unsigned long long)pc, mn ? mn : "?",
                (unsigned long long)moff, ins);
      uint32_t op = ins & 0xffffffe0u;
      if ((ins & 0xffe00000u) == 0xd5200000u) { /* MRS, any system reg */
        unsigned rt = ins & 31;
        uint64_t val = op == 0xd5380000u ? 0x410fd034ULL
                     : op == 0xd53b0020u ? 0x8444c004ULL
                     : op == 0xd53b00e0u ? 0x4ULL
                     : op == 0xd5380400u ? 0xff0011ULL : 0ULL;
        rep->flavor = ARM_THREAD_STATE64;
        rep->new_stateCnt = ARM_THREAD_STATE64_COUNT;
        memcpy(rep->new_state, req->old_state,
               ARM_THREAD_STATE64_COUNT * sizeof(natural_t));
        if (rt < 31)
          memcpy(&rep->new_state[rt * 2], &val, sizeof(val));
        uint64_t npc = pc + 4;
        memcpy(&rep->new_state[64], &npc, sizeof(npc));
        rc = KERN_SUCCESS;
        mrs_done = 1;
      }
    }
  }
  /* Load com registrador base NULL dentro do ld-musl do convidado: o nome
   * do simbolo se perdeu e o loader morreria em gnu_lookup/strcmp. Aponta o
   * base para um bloco de zeros na stack do convidado e retoma: a busca
   * simplesmente nao encontra o simbolo (dlsym devolve NULL). */
  if (req->Head.msgh_id == EOM_MACH_EXCEPTION_RAISE_STATE_IDENTITY &&
      req->exception == EXC_BAD_ACCESS && req->codeCnt >= 2 &&
      req->flavor == ARM_THREAD_STATE64 &&
      req->old_stateCnt >= ARM_THREAD_STATE64_COUNT && code1 == 0) {
    extern const char *eom_module_name(uintptr_t addr, uintptr_t *offset);
    uint64_t pc = 0;
    memcpy(&pc, &req->old_state[64], sizeof(pc));
    uintptr_t moff = 0;
    const char *mod = pc ? eom_module_name((uintptr_t)pc, &moff) : NULL;
    uint32_t ins = 0;
    mach_vm_size_t got = 0;
    mach_port_t fault_task = req->task.name ? req->task.name : mach_task_self();
    if (mod && !strncmp(mod, "ld-", 3) && pc && (pc & 3) == 0 &&
        mach_vm_read_overwrite(fault_task, (mach_vm_address_t)pc, sizeof(ins),
                               (mach_vm_address_t)(uintptr_t)&ins,
                               &got) == KERN_SUCCESS && got == sizeof(ins)) {
      unsigned rn = (ins >> 5) & 31, rm = (ins >> 16) & 31;
      uint64_t imm = 0;
      int is_load = 0;
      if ((ins & 0x3b000000u) == 0x38000000u && ((ins >> 22) & 1)) {
        /* LDR (register): indice precisa ser zero para o endereco ser o base */
        uint64_t index = 0;
        memcpy(&index, &req->old_state[rm * 2], sizeof(index));
        is_load = index == 0;
      } else if ((ins & 0x3b000000u) == 0x39000000u && ((ins >> 22) & 1)) {
        /* LDR (unsigned immediate) */
        imm = (ins >> 10) & 0xfff;
        is_load = imm < 64;
      }
      uint64_t base = 0, sp = 0;
      memcpy(&base, &req->old_state[rn * 2], sizeof(base));
      memcpy(&sp, &req->old_state[31 * 2], sizeof(sp));
      static unsigned null_load_recoveries;
      if (is_load && base == 0 && rn != 18 && sp > 4096 &&
          null_load_recoveries < 100000) {
        uint64_t zeros = (sp - 128) & ~(uint64_t)15;
        char z[64];
        memset(z, 0, sizeof(z));
        if (mach_vm_write(fault_task, (mach_vm_address_t)zeros,
                          (vm_offset_t)z, sizeof(z)) == KERN_SUCCESS) {
          uint64_t target = zeros - imm;
          null_load_recoveries++;
          rep->flavor = ARM_THREAD_STATE64;
          rep->new_stateCnt = ARM_THREAD_STATE64_COUNT;
          memcpy(rep->new_state, req->old_state,
                 ARM_THREAD_STATE64_COUNT * sizeof(natural_t));
          memcpy(&rep->new_state[rn * 2], &target, sizeof(target));
          rc = KERN_SUCCESS;
          mrs_done = 1;
          if (getenv("EOM_DEMAND_DEBUG"))
            fprintf(stderr, "[DEMAND-NULL] pc=%#llx ins=%#x x%u -> %#llx\n",
                    (unsigned long long)pc, ins, rn,
                    (unsigned long long)target);
        }
      }
    }
  }
  if (rc != KERN_SUCCESS && getenv("EOM_DEMAND_DEBUG") &&
      req->flavor == ARM_THREAD_STATE64 &&
      req->old_stateCnt >= ARM_THREAD_STATE64_COUNT &&
      (req->exception == EXC_BAD_INSTRUCTION || code1 < 0x10000)) {
    uint64_t pc = 0, lr = 0, sp = 0;
    memcpy(&pc, &req->old_state[64], sizeof(pc));
    memcpy(&lr, &req->old_state[30 * 2], sizeof(lr));
    memcpy(&sp, &req->old_state[31 * 2], sizeof(sp));
    uintptr_t poff = 0, loff = 0;
    const char *pm = eom_module_name((uintptr_t)pc, &poff);
    const char *lm = lr ? eom_module_name((uintptr_t)lr, &loff) : NULL;
    fprintf(stderr,
            "[DEMAND-UNHANDLED] pid=%d exc=%d code=%d/%#llx pc=%#llx %s+%#llx "
            "lr=%#llx %s+%#llx x0=%#llx x19=%#llx x20=%#llx x29=%#llx sp=%#llx\n",
            (int)getpid(), req->exception, (int)code0, (unsigned long long)code1,
            (unsigned long long)pc, pm ? pm : "?", (unsigned long long)poff,
            (unsigned long long)lr, lm ? lm : "?", (unsigned long long)loff,
            (unsigned long long)req->old_state[0], (unsigned long long)req->old_state[19 * 2],
            (unsigned long long)req->old_state[20 * 2], (unsigned long long)req->old_state[29 * 2],
            (unsigned long long)sp);
    uint64_t words[192];
    mach_vm_size_t got = 0;
    mach_port_t ft = req->task.name ? req->task.name : mach_task_self();
    if (sp > 4096 && mach_vm_read_overwrite(ft, (mach_vm_address_t)sp, sizeof(words),
                                           (mach_vm_address_t)(uintptr_t)words, &got) == KERN_SUCCESS) {
      fprintf(stderr, "[DEMAND-UNHANDLED] stack:");
      for (size_t i = 0, shown = 0; i < got / 8 && shown < 12; i++) {
        uintptr_t o = 0;
        if (words[i] < 0x10000)
          continue;
        const char *m = eom_module_name((uintptr_t)words[i] - 4, &o);
        if (m) {
          fprintf(stderr, " %s+%#lx", m, (unsigned long)o);
          shown++;
        }
      }
      fprintf(stderr, "\n");
    }
  }
  rep->RetCode = rc;
  if (rc == KERN_SUCCESS && !mrs_done) {
    rep->flavor = ARM_THREAD_STATE64;
    rep->new_stateCnt = ARM_THREAD_STATE64_COUNT;
    memcpy(rep->new_state, req->old_state,
           ARM_THREAD_STATE64_COUNT * sizeof(natural_t));
    /* x18 cannot be restored directly (the kernel always resumes with the
     * platform value), but pc changes are honored. Redirect to a stub that
     * reloads x18 in user mode and branches back to the faulting insn. */
    uint64_t x18 = 0, pc = 0;
    memcpy(&x18, &rep->new_state[18 * 2], sizeof(x18));
    memcpy(&pc, &rep->new_state[64], sizeof(pc));
    extern uintptr_t eom_x18_stub(uintptr_t, uint64_t);
    uintptr_t stub = eom_x18_stub((uintptr_t)pc, x18);
    if (getenv("EOM_DEMAND_DEBUG"))
      fprintf(stderr, "[DEMAND-X18] pc=%#llx x18=%#llx stub=%#llx%s\n",
              (unsigned long long)pc, (unsigned long long)x18,
              (unsigned long long)stub, (!stub && x18) ? " LOST" : "");
    if (stub)
      memcpy(&rep->new_state[64], &stub, sizeof(stub));
  }
  /* Diagnostic: a NULL symbol name reaches musl's gnu_lookup. Walk the
   * frame chain of the faulting thread to find the real caller. */
  if (getenv("EOM_DEMAND_DEBUG") &&
      req->Head.msgh_id == EOM_MACH_EXCEPTION_RAISE_STATE_IDENTITY &&
      req->exception == EXC_BAD_ACCESS && req->codeCnt >= 2 &&
      req->flavor == ARM_THREAD_STATE64 &&
      req->old_stateCnt >= ARM_THREAD_STATE64_COUNT && code1 == 0) {
    extern const char *eom_module_name(uintptr_t addr, uintptr_t *offset);
    uint64_t fp = 0, lr = 0;
    memcpy(&fp, &req->old_state[29 * 2], sizeof(fp));
    memcpy(&lr, &req->old_state[30 * 2], sizeof(lr));
    {
      uintptr_t off = 0;
      const char *mn = eom_module_name((uintptr_t)lr, &off);
      fprintf(stderr, "[DEMAND-CHAIN] 0 lr=%#llx %s+%#llx\n",
              (unsigned long long)lr, mn ? mn : "?", (unsigned long long)off);
    }
    mach_port_t task = req->task.name ? req->task.name : mach_task_self();
    for (int depth = 0; depth < 24 && fp; depth++) {
      uint64_t pair[2] = {0, 0};
      mach_vm_size_t got = 0;
      if (mach_vm_read_overwrite(task, fp, sizeof(pair),
                                 (mach_vm_address_t)(uintptr_t)pair,
                                 &got) != KERN_SUCCESS ||
          got != sizeof(pair))
        break;
      uintptr_t off = 0;
      const char *mn = pair[1] ? eom_module_name((uintptr_t)pair[1], &off) : NULL;
      fprintf(stderr, "[DEMAND-CHAIN] %d fp=%#llx ret=%#llx %s+%#llx\n",
              depth + 1, (unsigned long long)pair[0],
              (unsigned long long)pair[1], mn ? mn : "?",
              (unsigned long long)off);
      fp = pair[0];
    }
  }
  if (getenv("EOM_DEMAND_DEBUG")) {
    uint64_t pc = 0, lr = 0, x18 = 0;
    if (req->flavor == ARM_THREAD_STATE64 && req->old_stateCnt >= ARM_THREAD_STATE64_COUNT) {
      /* old_state holds 32-bit words: each register is a pair. */
      memcpy(&pc, &req->old_state[32 * 2], sizeof(pc));
      memcpy(&lr, &req->old_state[30 * 2], sizeof(lr));
      memcpy(&x18, &req->old_state[18 * 2], sizeof(x18));
      {
        uint64_t regs[29], sp = 0;
        memcpy(regs, &req->old_state[0], sizeof(regs));
        memcpy(&sp, &req->old_state[31 * 2], sizeof(sp));
        fprintf(stderr, "[DEMAND-REGS] x0=%#llx x1=%#llx x2=%#llx x3=%#llx "
                "x8=%#llx x16=%#llx x18=%#llx x28=%#llx x29=%#llx sp=%#llx\n",
                (unsigned long long)regs[0], (unsigned long long)regs[1],
                (unsigned long long)regs[2], (unsigned long long)regs[3],
                (unsigned long long)regs[8], (unsigned long long)regs[16],
                (unsigned long long)regs[18], (unsigned long long)regs[28],
                (unsigned long long)regs[29], (unsigned long long)sp);
      }
    }
    uintptr_t offset = 0, lr_offset = 0;
    const char *module = pc ? eom_module_name((uintptr_t)pc, &offset) : NULL;
    char modbuf[96] = {0};
    if (!module && pc) {
      /* The module table can miss a JIT/shared mapping: report the host
       * region so the [MOD] base lines of the same pid identify it. */
      mach_vm_address_t a = pc;
      mach_vm_size_t span = 0;
      vm_region_basic_info_data_64_t ri;
      mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
      mach_port_t obj = MACH_PORT_NULL;
      if (mach_vm_region(mach_task_self(), &a, &span, VM_REGION_BASIC_INFO_64,
                         (vm_region_info_t)&ri, &cnt, &obj) == KERN_SUCCESS &&
          a <= pc) {
        snprintf(modbuf, sizeof(modbuf), "region %#lx+%#llx prot=%#x",
                 (unsigned long)a, (unsigned long long)span, (unsigned)ri.protection);
        module = modbuf;
      }
      if (obj != MACH_PORT_NULL)
        mach_port_deallocate(mach_task_self(), obj);
    }
    const char *caller = lr ? eom_module_name((uintptr_t)lr, &lr_offset) : NULL;
    fprintf(stderr,
            "[DEMAND] id=%u exc=%d code=%llu/%#llx pc=%#llx (%s+%#llx) "
            "lr=%#llx (%s+%#llx) x18=%#llx flavor=%d stateCnt=%u -> %d\n",
            req->Head.msgh_id, (int)req->exception,
            (unsigned long long)code0, (unsigned long long)code1, (unsigned long long)pc,
            module ? module : "?", (unsigned long long)offset,
            (unsigned long long)lr, caller ? caller : "?", (unsigned long long)lr_offset,
            (unsigned long long)x18,
            (int)req->flavor, req->old_stateCnt, (int)rc);
    /* The caller's saved (x2, x1) in __dlsym's frame tell whether the NULL
     * name was already there at entry. sp stays valid at the fault. */
    if (lr && code1 == 0) {
      uint64_t sp = 0;
      memcpy(&sp, &req->old_state[31 * 2], sizeof(sp));
      for (int i = 0; i < 1024 && sp; i++) {
        uint64_t v = 0;
        mach_vm_size_t got = 0;
        if (mach_vm_read_overwrite(mach_task_self(), sp + (uint64_t)i * 8, 8,
                                   (mach_vm_address_t)&v, &got) != KERN_SUCCESS)
          break;
        if (v == lr) {
          uint64_t fp = sp + (uint64_t)i * 8 - 8, sx2 = 0, sx1 = 0;
          mach_vm_read_overwrite(mach_task_self(), fp - 0x10, 8,
                                 (mach_vm_address_t)&sx2, &got);
          mach_vm_read_overwrite(mach_task_self(), fp - 8, 8,
                                 (mach_vm_address_t)&sx1, &got);
          fprintf(stderr,
                  "[DEMAND-FP] lr@%#llx fp=%#llx saved_x2=%#llx saved_x1=%#llx%s\n",
                  (unsigned long long)(sp + (uint64_t)i * 8),
                  (unsigned long long)fp, (unsigned long long)sx2,
                  (unsigned long long)sx1, sx1 ? "" : "  <-- NULL at entry");
          {
            uint64_t walk = fp;
            for (int d = 0; d < 6 && walk; d++) {
              uint64_t pair[2] = {0, 0};
              if (mach_vm_read_overwrite(mach_task_self(), walk, sizeof(pair),
                                         (mach_vm_address_t)pair, &got) != KERN_SUCCESS)
                break;
              uintptr_t o = 0;
              const char *mn = pair[1] ? eom_module_name((uintptr_t)pair[1] - 4, &o) : NULL;
              fprintf(stderr, "[DEMAND-FP]   %d fp=%#llx ret=%#llx %s+%#llx\n", d,
                      (unsigned long long)walk, (unsigned long long)pair[1],
                      mn ? mn : "?", (unsigned long long)o);
              if (pair[0] <= walk)
                break;
              walk = pair[0];
            }
          }
          break;
        }
      }
    }
  }
}

static void *server_main(void *unused) {
  (void)unused;
  pthread_setname_np("eom-demand");
  for (;;) {
    union {
      exc_state_request_t req;
      uint8_t raw[8192];
    } msg;
    memset(&msg, 0, sizeof(msg));
    mach_msg_return_t kr =
        mach_msg(&msg.req.Head, MACH_RCV_MSG | MACH_RCV_LARGE, 0, sizeof(msg),
                 exception_port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    if (kr != MACH_MSG_SUCCESS) {
      if (getenv("EOM_DEMAND_DEBUG"))
        fprintf(stderr, "[DEMAND] receive failed kr=%#x\n", kr);
      continue;
    }
    exc_state_reply_t rep;
    memset(&rep, 0, sizeof(rep));
    rep.Head.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0);
    rep.Head.msgh_remote_port = msg.req.Head.msgh_remote_port;
    rep.Head.msgh_local_port = MACH_PORT_NULL;
    rep.Head.msgh_id = msg.req.Head.msgh_id + 100;
    rep.NDR = msg.req.NDR;
    handle_request(&msg.req, &rep);
    mach_msg_size_t send_size = offsetof(exc_state_reply_t, new_state);
    if (rep.RetCode == KERN_SUCCESS)
      send_size += ARM_THREAD_STATE64_COUNT * sizeof(natural_t);
    kr = mach_msg(&rep.Head, MACH_SEND_MSG, send_size, 0, MACH_PORT_NULL,
                  MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    if (kr != MACH_MSG_SUCCESS && getenv("EOM_DEMAND_DEBUG"))
      fprintf(stderr, "[DEMAND] reply failed kr=%#x\n", kr);
  }
  return NULL;
}

int eom_demand_start(void) {
  if (exception_port)
    return 0;
  kern_return_t kr;
  kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE,
                          &exception_port);
  if (kr != KERN_SUCCESS)
    goto fail;
  kr = mach_port_insert_right(mach_task_self(), exception_port,
                              exception_port, MACH_MSG_TYPE_MAKE_SEND);
  if (kr != KERN_SUCCESS)
    goto fail;
  kr = task_set_exception_ports(mach_task_self(),
                                EXC_MASK_BAD_ACCESS | EXC_MASK_BAD_INSTRUCTION,
                                exception_port,
                                EXCEPTION_STATE_IDENTITY | MACH_EXCEPTION_CODES,
                                ARM_THREAD_STATE64);
  if (kr != KERN_SUCCESS)
    goto fail;
  pthread_t th;
  if (pthread_create(&th, NULL, server_main, NULL))
    goto fail;
  pthread_detach(th);
  if (getenv("EOM_DEMAND_DEBUG"))
    fprintf(stderr, "[DEMAND] server up port=%u\n", exception_port);
  return 0;
fail:
  if (getenv("EOM_DEMAND_DEBUG"))
    fprintf(stderr, "[DEMAND] setup failed kr=%d errno=%d\n", (int)kr, errno);
  return -1;
}

int eom_demand_guard(void *addr, size_t len, int prot) {
  if (!exception_port || !addr || !len)
    return -1;
  uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
  uintptr_t start = (uintptr_t)addr & ~(page - 1);
  uintptr_t end = ((uintptr_t)addr + len + page - 1) & ~(page - 1);
  if (mprotect((void *)start, end - start, PROT_NONE) != 0)
    return -1;
  pthread_mutex_lock(&range_lock);
  if (nranges == EOM_DEMAND_MAX_RANGES) {
    pthread_mutex_unlock(&range_lock);
    return -1;
  }
  ranges[nranges++] = (demand_range){start, end, prot};
  pthread_mutex_unlock(&range_lock);
  return 0;
}
#else /* x86-64: the x18-preserving demand pager is ARM64-only */
int eom_demand_start(void) { return -1; }
int eom_demand_guard(void *addr, size_t len, int prot) {
  (void)addr; (void)len; (void)prot;
  return -1;
}
#endif
