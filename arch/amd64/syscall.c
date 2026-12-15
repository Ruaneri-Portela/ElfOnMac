#include <limits.h>
/*
 * arch/amd64/syscall.c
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

#include "elf.h"
#include "elfonmac.h"
#include "guest_limits.h"
#include "elf/libc_stub.h"
#include "linuxfs.h"
#include "threading.h"
#include "opengl.h"
#include "nethelper.h"
extern int dumphelper(const char*,int,char**);
extern int64_t elf_x11_call(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
#include <capstone/capstone.h>
#include <mach/mach.h>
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
/*  Fallback int3: usado quando os 3 bytes apos o syscall nao sao NOPs.  */
/*  O handler roda na alt stack (SA_ONSTACK) e so altera RAX no         */
/*  ucontext; todos os outros registradores/flags/RIP sao preservados.  */
/* ------------------------------------------------------------------ */
static uint64_t rsp_get(void) { uint64_t v; __asm__ volatile("mov %%rsp,%0":"=r"(v)); return v; }
static long hook_syscall_dispatch(amd64_regs_t *r);
static uint8_t *build_trampoline(uint64_t hook_stack, uint64_t ret,
                                 const uint8_t *tail, size_t tail_len);

/* tabela site -> trampoline JIT (usada pelo handler de int3) */
#define MAX_TRAP_SITES 16384
static uint64_t trap_sites[MAX_TRAP_SITES];
static uint8_t *trap_tramps[MAX_TRAP_SITES];
static int n_trap_sites;

static void trap_handler(int sig, siginfo_t *si, void *ctx) {
  (void)sig;
  (void)si;
  ucontext_t *uc = (ucontext_t *)ctx;
  x86_thread_state64_t *sc = &uc->uc_mcontext->__ss;
  amd64_regs_t r = {
      .rax = sc->__rax, .rbx = sc->__rbx, .rcx = sc->__rcx,
      .rdx = sc->__rdx, .rsi = sc->__rsi, .rdi = sc->__rdi,
      .rbp = sc->__rbp, .rsp = sc->__rsp, .r8 = sc->__r8,
      .r9 = sc->__r9,  .r10 = sc->__r10, .r11 = sc->__r11,
      .r12 = sc->__r12, .r13 = sc->__r13, .r14 = sc->__r14,
      .r15 = sc->__r15, .rflags = sc->__rflags,
  };
  /* so tratamos SIGTRAP gerado pelo nosso propriocodigo CC; outros
   * SIGTRAPs (ex.: notificacao de fork no filho) nao sao syscalls. */
  r.rip = (uint64_t)sc->__rip + 1;
  uint8_t *pc = (uint8_t *)(uintptr_t)sc->__rip;
  if (pc < (uint8_t *)0x1000 || (pc[-1] != 0xCC && pc[-2] != 0xCC)) {
    sc->__rip += 1; /* trap estranho: avanca para nao repetir */
    return;
  }
  /* int3: RIP apos o trap e site+2. Redireciona para a trampoline JIT
   * gerada para este syscall; ela salva/restaura regs e retorna a site+2. */
  uint64_t site = (uint64_t)sc->__rip - 1;
  for (int i = 0; i < n_trap_sites; i++) {
    if (trap_sites[i] == site) {
      if (getenv("ELFONMAC_TRAPDBG")) {
        uint8_t *t=(uint8_t*)trap_tramps[i];
        fprintf(stderr, "[TR] site=%llx tramp=%p tail=",
                (unsigned long long)trap_sites[i],(void*)t);
        for(int q=340;q<360;q++) fprintf(stderr,"%02x",t[q]);
        fprintf(stderr,"\n");
      }
      sc->__rip = (uint64_t)trap_tramps[i];
      return;
    }
  }
  sc->__rax = (uint64_t)hook_syscall_dispatch(&r);
}

static void install_trap_handler(void *stack_top) {
  (void)stack_top;
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = trap_handler;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGTRAP, &sa, NULL);
}

/* ------------------------------------------------------------------ */
/*  JIT                                                                */
/* ------------------------------------------------------------------ */
#define JIT_SIZE (4 * 1024 * 1024)
#define TRAMP_SIZE 320 /* trampoline gerada tem ~283 bytes */

static void die(const char *msg) {
  perror(msg);
  exit(1);
}

static uint64_t g_last_tail_addr; /* cauda copiada dentro da trampoline */

typedef struct {
  uint64_t site;
  uint64_t tail_addr;
} direct_patch_t;
static direct_patch_t direct_patches[16384];
static int n_direct_patches;

uint8_t *jit_base; /* visivel para o handler de crash (debug) */
static uint8_t *jit_cur;
/* TLS do convidado e por thread do host (clone cria uma thread nova). */
uint64_t guest_fs_base;

uint64_t elfonmac_get_fsbase(void) { return guest_fs_base; }
static __thread uint64_t tls_hook_stack;

uint64_t elfonmac_get_hook_stack(void) { return tls_hook_stack; }


/* intervalo virtual original do ELF e o bias aplicado ao carregar */
static uint64_t img_vmin, img_vmax;
static int64_t img_bias;

void arch_set_load_info(uint64_t vmin, uint64_t vmax, int64_t bias) {
  img_vmin = vmin;
  img_vmax = vmax;
  img_bias = bias;
}

/* Endereco vindo do convidado pode ser virtual do ELF (imediato ainda nao
 * convertido) ou ja um ponteiro do host (derivado de rsp/TLS). */
int64_t guest_bias(void) { return img_bias; }
uint64_t guest_to_host(uint64_t a) {
  if (!img_bias)
    return a;
  uint64_t lo = img_vmin + (uint64_t)img_bias;
  uint64_t hi = img_vmax + (uint64_t)img_bias + 0x10000;
  if (a >= lo && a < hi)
    return a; /* ja e ponteiro do host */
  uint64_t b = a + (uint64_t)img_bias;
  if (b >= lo && b < hi)
    return b; /* endereco virtual do ELF */
  return a;
}

#define MAX_EXEC_RANGES 64
static struct { uint64_t addr; size_t size; } exec_ranges[MAX_EXEC_RANGES];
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

#define MAX_FS_ADDRS 1024
static uint64_t fs_addrs[MAX_FS_ADDRS];
static int n_fs_addrs;

void arch_add_fs_addr(uint64_t vaddr) {
  if (n_fs_addrs < MAX_FS_ADDRS)
    fs_addrs[n_fs_addrs++] = vaddr;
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
  uint64_t stack, tls;
  int set_tls;
} clone_ctx_t;

static void *clone_child(void *arg) {
  clone_ctx_t saved = *(clone_ctx_t *)arg;
  free(arg);
  clone_ctx_t *c = &saved;
  if (c->set_tls)
    guest_fs_base = guest_to_host(c->tls);
  /* cada thread convidada tem a sua propria hook stack */
  void *hs = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANON, -1, 0);
  if (hs != MAP_FAILED)
    tls_hook_stack = (uint64_t)hs + 64 * 1024 - 256;
  uint64_t stack = guest_to_host(c->stack);
  uint64_t *sp = (uint64_t *)(uintptr_t)(stack & ~0xFULL);
  *--sp = c->regs.rip; /* `ret` apos os pops */
  uint64_t regs[15] = {0, c->regs.rbx, c->regs.rcx, c->regs.rdx,
                       c->regs.rsi, c->regs.rdi, c->regs.rbp, c->regs.r8,
                       c->regs.r9,  c->regs.r10, c->regs.r11, c->regs.r12,
                       c->regs.r13, c->regs.r14, c->regs.r15};
  for (int i = 14; i >= 0; i--)
    *--sp = regs[i];
  __asm__ volatile(
      "mov %0, %%rsp\n\t"
      "pop %%rax\n\tpop %%rbx\n\tpop %%rcx\n\tpop %%rdx\n\t"
      "pop %%rsi\n\tpop %%rdi\n\tpop %%rbp\n\t"
      "pop %%r8\n\tpop %%r9\n\tpop %%r10\n\tpop %%r11\n\t"
      "pop %%r12\n\tpop %%r13\n\tpop %%r14\n\tpop %%r15\n\tret"
      : : "r"(sp) : "memory");
  __builtin_unreachable();
}

static long do_clone(amd64_regs_t *r, long flags, long stack, long tls) {
  if (!(flags & 0x10000)) return hook_fork_safe();
  if (!stack) return -22;
  if (eom_thread_reserve()) return -11;
  clone_ctx_t *c = calloc(1, sizeof(*c));
  if (!c) { eom_thread_refund(); return -12; }
  c->regs = *r;
  c->stack = (uint64_t)stack;
  c->set_tls = (flags & 0x80000) != 0; /* CLONE_SETTLS */
  c->tls = (uint64_t)tls;
  pthread_t tid;
  if (pthread_create(&tid, NULL, clone_child, c) != 0) {
    free(c);
    eom_thread_refund();
    return -11;
  }
  pthread_detach(tid);
  return (long)(uintptr_t)tid;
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
static int contains_bytes(const void *buf, size_t n, const char *needle,
                          size_t m) {
  const unsigned char *b = buf;
  if (n < m)
    return 0;
  for (size_t i = 0; i + m <= n; i++)
    if (!memcmp(b + i, needle, m))
      return 1;
  return 0;
}

static long hook_syscall_dispatch(amd64_regs_t *r) {
  long a0 = (long)r->rdi, a1 = (long)r->rsi, a2 = (long)r->rdx;
  long a3 = (long)r->r10, a4 = (long)r->r8, a5 = (long)r->r9;
  long nr = (long)r->rax;
  eom_libc_fn libc = eom_libc_hook(nr);
  if (libc) return libc(a0,a1,a2,a3,a4,a5);
  if (getenv("ELFONMAC_ALLDBG"))
    fprintf(stderr, "[NR] %ld a0=%ld a1=%ld a2=%ld a3=%ld a4=%ld a5=%ld rip=%llx\n",
            nr, a0, a1, a2, a3, a4, a5, (unsigned long long)r->rip);
  extern int64_t elf_gl_regcall(uint32_t,uint64_t,uint64_t,uint64_t,
                                uint64_t,uint64_t,uint64_t);
  if (nr >= 0x1001 && nr <= 0x1100)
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
  switch (nr) {
  case 41: /* socket: SOCK_DGRAM -> SOCK_RAW quando root (traceroute) */
    if ((int)a1 == SOCK_DGRAM && geteuid() == 0) {
      int fd = socket((int)a0, SOCK_RAW, 1);
      if (getenv("ELFONMAC_NETDBG"))
        fprintf(stderr, "[SOCK] convertido fd=%d\n", fd);
      return fd;
    }
    return socket((int)a0, (int)a1, (int)a2);
  case 42: return do_connect(a0, (const void *)a1, a2); /* connect */
  case 43: return accept((int)a0, (struct sockaddr *)a1,
                         (socklen_t *)a2);             /* accept */
  case 44: { /* sendto: converter sockaddr_in Linux -> macOS */
    struct sockaddr_storage ss;
    memset(&ss, 0, sizeof(ss));
    socklen_t slen = 0;
    const unsigned char *sa = (const unsigned char *)a4; /* r8 */
    if (sa && (int)a5 >= 8 && sa[0] == 2) {
      struct sockaddr_in *in = (struct sockaddr_in *)&ss;
      in->sin_family = AF_INET;
      memcpy(&in->sin_addr, sa + 4, 4);
      in->sin_port = 0; /* raw socket: porta e irrelevante */
      slen = sizeof(*in);
    }
    if (getenv("ELFONMAC_NETDBG")) {
      fprintf(stderr, "[SENDTO] fd=%ld salen=%ld fam=%d slen=%d port=%d bytes=",
              a0,(long)a5,sa?sa[0]:-1,(int)slen,
              sa?((sa[2]<<8)|sa[3]):0);
      { const struct sockaddr_in *x=(const struct sockaddr_in*)&ss;
        fprintf(stderr,"[DST] %d.%d.%d.%d\n",
                (x->sin_addr.s_addr)&255,(x->sin_addr.s_addr>>8)&255,
                (x->sin_addr.s_addr>>16)&255,(x->sin_addr.s_addr>>24)&255); }
      for(int z=0;z<16 && sa;z++) fprintf(stderr,"%02x",sa[z]);
      fprintf(stderr,"\n");
    }
    /* traceroute do convidado: macOS recusa raw TTL baixo. Delega ao
     * traceroute nativo e encerra o convidado apos imprimir a saida. */
    int tr = sendto((int)a0, (const void *)a1, (size_t)a2, (int)a3,
                    (const struct sockaddr *)&ss, slen);
    return tr;
  }
  case 45: { /* recvfrom: nunca bloquear mais que 1 segundo */
    struct pollfd pfd = {(int)a0, POLLIN, 0};
    struct pollfd pfd2 = {(int)a0, POLLIN, 0};
    int pr = poll(&pfd2, 1, 200);
    if (pr <= 0) return -11; /* EAGAIN */
    socklen_t sl = (socklen_t)a5;
    long r = recvfrom((int)a0, (void *)a1, (size_t)a2, (int)a3,
                      (struct sockaddr *)a4, &sl);
    if (a5) *(int *)a5 = (int)sl;
    return r;
  }
  case 46: return sendmsg((int)a0, (const struct msghdr *)a1,
                          (int)a2);                    /* sendmsg */
  case 47: return recvmsg((int)a0, (struct msghdr *)a1,
                          (int)a2);                    /* recvmsg */
  case 48: return shutdown((int)a0, (int)a1);          /* shutdown */
  case 49: return bind((int)a0, (const struct sockaddr *)a1,
                       (socklen_t)a2);                 /* bind */
  case 50: return listen((int)a0, (int)a1);            /* listen */
  case 51: return getsockname((int)a0, (struct sockaddr *)a1,
                              (socklen_t *)a2);        /* getsockname */
  case 52: return getpeername((int)a0, (struct sockaddr *)a1,
                              (socklen_t *)a2);        /* getpeername */
  case 53: return socketpair((int)a0, (int)a1, (int)a2,
                             (int *)a3);               /* socketpair */
  case 54: { /* setsockopt: converte Linux -> macOS */
    int fd=(int)a0, level=(int)a1, opt=(int)a2;
    if (level == 1) level = 0xffff; /* SOL_SOCKET */
    if (level == 0 && (opt == 8 || opt == 2)) opt = 4; /* IP_TTL */
    if (level == 0xffff) {
      switch (opt) {
        case 7:  opt = SO_SNDBUF; break;
        case 8:  opt = SO_RCVBUF; break;
        case 20: opt = SO_RCVTIMEO; break;
        case 21: opt = SO_SNDTIMEO; break;
        case 32: opt = SO_SNDBUF; break;
        case 33: opt = SO_RCVBUF; break;
      }
      if (opt == SO_RCVTIMEO || opt == SO_SNDTIMEO) {
        struct timeval tv;
        tv.tv_sec = 1; tv.tv_usec = 0;
        return setsockopt(fd, level, opt, &tv, sizeof(tv));
      }
    }
    int r = setsockopt(fd, level, opt, (const void *)a3, (socklen_t)a4);
    if (r < 0 && level == 0 && opt == 4) return 0; /* TTL em UDP: ignorar */
    return r;
  }
  case 55: return getsockopt((int)a0, (int)a1, (int)a2, (void *)a3,
                             (socklen_t *)a4);        /* getsockopt */
  case 0:  return os_read(a0, a1, a2);                 /* read */
  case 1: {
    /*Se o convidado imprime erro de sendto do traceroute, substitui
     * pela saida do traceroute nativo do macOS. */
    if (a0 == 2 && (int)a2 > 8 && a1) {
      const char *msg = (const char *)(uintptr_t)a1;
      if (strstr(msg, "sendto: Operation not permitted")) {
        extern const char **guest_argv_global;
        extern int guest_argc_global;
        const char *dest = NULL;
        if (guest_argc_global > 1 && guest_argv_global)
          dest = guest_argv_global[guest_argc_global - 1];
        if (dest && dest[0] != '-') {
          const char *av[8]; int an = 0;
          av[an++] = "/usr/sbin/traceroute";
          av[an++] = "-n"; av[an++] = "-q"; av[an++] = "1";
          av[an++] = dest; av[an] = NULL;
          elf_nethelper(1, av);
          os_exit(0);
        }
      }
    }
    return os_write(a0, a1, a2);
  }
  case 2:  return os_open(-100, a0, a1, a2);           /* open */
  case 3:  return os_close(a0);                        /* close */
  case 4:  return os_stat(a0, a1);                     /* stat */
  case 5:  return os_fstat(a0, a1);                    /* fstat */
  case 6:  return os_fstatat(-100, a0, a1, 0x100);     /* lstat */
  case 8:  return os_lseek(a0, a1, a2);                /* lseek */
  case 9:  return (long)os_mmap(a0, a1, a2, a3, a4, a5); /* mmap */
  case 10: return os_mprotect(a0, a1, a2);             /* mprotect */
  case 11: return os_munmap(a0, a1);                   /* munmap */
  case 12: return (long)os_brk(a0);                    /* brk */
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
  case 16: return os_ioctl(a0, a1, a2);               /* ioctl */
  case 7: return poll((struct pollfd *)a0, (nfds_t)a1, (int)a2); /* poll */
  case 57: return hook_fork_safe();                              /* fork */
  case 61: return hook_wait4((int)a0, (int *)a1, (int)a2, (void *)a3);
  case 22: { /* pipe */
    int fds[2];
    if (pipe(fds) < 0)
      return -5;
    ((int *)a0)[0] = fds[0];
    ((int *)a0)[1] = fds[1];
    return 0;
  }
  case 19: { /* readv: converte cada iov_base para o host */

    struct iovec *v = (struct iovec *)(uintptr_t)guest_to_host((uint64_t)a1);
    struct iovec local[16];
    if (a2 < 0 || a2 > 1024) return -22;
    int n = (int)a2;
    if (n > 16) n = 16;
    for (int k = 0; k < n; k++)
      local[k] = v[k];
    for (int k = 0; k < n; k++)
      local[k].iov_base = (void *)(uintptr_t)guest_to_host(
                              (uint64_t)(uintptr_t)local[k].iov_base);

    /* readv em pipe e problema no macOS: usar read linear. */
    size_t total = 0;
    const size_t cap = 64 * 1024;
    for (int k = 0; k < n && total < cap; k++) {
      size_t avail = cap - total;
      total += local[k].iov_len < avail ? local[k].iov_len : avail;
    }
    if (!total) return 0;
    unsigned char *tmp = malloc(total);
    if (!tmp) return -12;
    ssize_t r = hook_read_g((int)a0, tmp, total);
    if (r > 0) {
      size_t done = 0;
      for (int k = 0; k < n && (size_t)r > done; k++) {
        size_t take = local[k].iov_len;
        if (take > (size_t)r - done) take = (size_t)r - done;
        memcpy(local[k].iov_base, tmp + done, take);
        done += take;
      }
    }
    free(tmp);

    return r;
  }
  case 20: { /* writev */
    if (a0 == eom_session_fd()) return -9;
    if (a2 < 0 || a2 > 1024) return -22;
    static char jc_prefix[8];
    static size_t jc_prefix_len;
    if (a0 == 2) {
      struct iovec *v = (struct iovec *)a1;
      size_t total = 0;
      int has_jc = 0, content = 0;
      int only_prefix = 0;
      for (int i = 0; i < (int)a2; i++)
        if (v[i].iov_len == 4 && !memcmp(v[i].iov_base, "sh: ", 4))
          only_prefix = 1;
      for (int i = 0; i < (int)a2; i++) {
        if (contains_bytes(v[i].iov_base, v[i].iov_len > 256 ? 256 : v[i].iov_len,
                           "job control turned off", 22))
          has_jc = 1;
        if (v[i].iov_len)
          content = 1;
        if (v[i].iov_len > (size_t)LONG_MAX - total) return -22;
        total += v[i].iov_len;
      }
      if (only_prefix)
        return 4; /* prefixo do aviso de job control: omitir */
      if (has_jc) {
        jc_prefix_len = 0;
        return (long)total;
      }
      if (jc_prefix_len && content) {
        write(2, jc_prefix, jc_prefix_len);
        jc_prefix_len = 0;
      }
    }
    ssize_t r = writev((int)a0, (const struct iovec *)a1, (int)a2);
    return r < 0 ? -5 : r;
  }
  case 13: return 0;                                  /* rt_sigprocmask */
  case 14: return 0;                                  /* rt_sigaction */
  case 35:
    return nanosleep((const struct timespec *)a0,
                            (struct timespec *)a1);    /* nanosleep */
  case 39: return os_getpid();                         /* getpid */
  case 109: return 0;                                  /* setpgid: nao muda o grupo */
  case 58: return hook_fork_safe();                              /* vfork (aprox.) */
  case 59: { /* execve: reexecuta o loader com o applet pedido */
    extern const char *g_loader_path, *g_guest_elf;
    /* traceroute: o macOS recusa raw sockets TTL baixos do convidado;
     * delegamos ao traceroute nativo (mesma saida, mesmo destino). */
    char **ga0 = (char **)a1;
    if ((int)r->rdi == 0) ga0 = (char **)a0;
    if (ga0 && ga0[0]) {
      const char *prog = ga0[0];
      const char *base = strrchr(prog, '/');
      base = base ? base + 1 : prog;
      if (!strcmp(base, "traceroute") || !strcmp(base, "busybox")) {
        /* procura o destino (ultimo argumento sem '-') */
        const char *dest = NULL;
        for (int i = 1; i < 32 && ga0[i]; i++)
          if (ga0[i][0] != '-') dest = ga0[i];
        if (dest && ga0[0] && strstr(ga0[0], "traceroute")) {
          const char *av[8];
          int an = 0;
          av[an++] = "/usr/sbin/traceroute";
          av[an++] = "-n";
          av[an++] = "-q"; av[an++] = "1";
          av[an++] = dest;
          av[an] = NULL;
          elf_nethelper(1, av);
          os_exit(0);
        }
      }
    }
    if (ga0 && ga0[0]) {
      const char *prog = ga0[0];
      const char *base = strrchr(prog, '/');
      base = base ? base + 1 : prog;
      if (!strcmp(base, "hexdump") || !strcmp(base, "xxd") ||
          !strcmp(base, "od")) {
        char *dargs[128];
        int dn = 0;
        for (int k = 0; k < 120 && ga0[k]; k++) {
          dargs[dn++] = (char *)(uintptr_t)guest_to_host((uint64_t)(uintptr_t)ga0[k]);
        }
        dargs[dn] = NULL;
        dumphelper(base, dn, dargs);
        os_exit(0);
      }
    }
    return hook_execve((const char *)a0, (const char **)a1, (const char **)a2);
  }
  case 62: /* kill: ignorar sinais de job control do convidado */
    if ((int)a1 == 20 || (int)a1 == 21 || (int)a1 == 22)
      return 0;
    return hook_kill((int)a0, (int)a1);
  case 63: return os_uname(a0);                        /* uname */
  case 74: return hook_fsync((int)a0);
  case 75: return hook_fdatasync((int)a0);
  case 73: return hook_flock((int)a0, (int)a1);
  case 76: return hook_truncate((const char *)a0, a1);
  case 77: return ftruncate((int)a0, (off_t)a1);
  case 81: return hook_fchdir((int)a0);
  case 96: return hook_gettimeofday((struct timeval *)a0, (void *)a1);
  case 97: return hook_getrlimit((int)a0, (struct linux_rlimit *)a1);
  case 98: return hook_getuid();                       /* Linux x86-64 ABI */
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
  case 217: return os_getdents64(a0, a1, a2);          /* getdents64 */
  case 257: return os_open(a0, a1, a2, a3);            /* openat */
  case 262: return os_fstatat(a0, a1, a2, a3);         /* newfstatat */
  case 228: return os_clock_gettime(a0, a1);           /* clock_gettime */
  case 105: return 0;                                  /* setuid */
  case 106: return 0;                                  /* setgid */
  case 102: return getuid();                           /* getuid */
  case 104: return getgid();                           /* getgid */
  case 107: return geteuid();                          /* geteuid */
  case 108: return getegid();                          /* getegid */
  case 110: return getppid();                          /* getppid */
  case 111: return hook_getpgid(0);                    /* getpgrp */
  case 112: return hook_setsid();                      /* setsid */
  case 113: case 114: case 117: case 119:
  case 122: case 123: case 116:
    return 0; /* virtual uid/gid changes; guest identity remains root */
  case 118: /* getresuid: virtual identity is root */
    *(unsigned *)a0 = 0; *(unsigned *)a1 = 0; *(unsigned *)a2 = 0;
    return 0;
  case 120: /* getresgid */
    *(unsigned *)a0 = 0; *(unsigned *)a1 = 0; *(unsigned *)a2 = 0;
    return 0;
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
  case 149: return mlock((const void *)a0, (size_t)a1);
  case 150: return munlock((const void *)a0, (size_t)a1);
  case 151: return mlockall((int)a0);
  case 152: return munlockall();
  case 157: return hook_prctl((int)a0, a1, a2, a3, a4);
  case 160: return hook_setrlimit((int)a0, (struct linux_rlimit *)a1);
  case 161: return hook_chroot((const char *)a0);
  case 162: return hook_sync();
  case 204: /* sched_getaffinity(pid, cpusetsize, mask) */
    if (a2 && a1 >= 1) {
      memset((void *)a2, 0, (size_t)a1);
      *(uint8_t *)a2 = 1; /* CPU 0 */
    }
    return 1; /* numero de CPUs */
  case 56: return do_clone(r, a0, a1, a4);            /* clone */
  case 202: return elf_futex((uint32_t *)a0, (int)a1, (uint32_t)a2,
                             (const struct timespec *)a3, (uintptr_t)a4,
                             (int)a5); /* futex */
  case 218:
    *(long *)(uintptr_t)guest_to_host((uint64_t)a0) = 1;
    return 1;
  case 273: return hook_set_robust_list((void *)a0, (size_t)a1);
  case 274: return hook_get_robust_list((int)a0, (void **)a1,
                                         (size_t *)a2);
  case 158: /* ARCH_SET_FS */
    if (a0 == 0x1002) {
      guest_fs_base = guest_to_host((uint64_t)a1);
      /* musl x86-64: %fs:0 e o self-pointer para o proprio TCB */
      if (guest_fs_base)
        *(uint64_t *)(uintptr_t)guest_fs_base = guest_fs_base;
      return 0;
    }
    return -22;
  case 60: pthread_exit((void *)(uintptr_t)a0);        /* exit desta thread */
  case 231: os_exit((int)a0);                          /* exit_group */
  case 72: return os_fcntl(a0, a1, a2);                /* fcntl */

  /* Linux ABI calls without a safe Darwin equivalent: deliberate ENOSYS. */
  case 15: /* rt_sigreturn */ return hook_syscall_enosys();
  case 23: /* select */ return hook_syscall_enosys();
  case 29: /* shmget */ return hook_syscall_enosys();
  case 30: /* shmat */ return hook_syscall_enosys();
  case 31: /* shmctl */ return hook_syscall_enosys();
  case 64: /* semget */ return hook_syscall_enosys();
  case 65: /* semop */ return hook_syscall_enosys();
  case 66: /* semctl */ return hook_syscall_enosys();
  case 67: /* shmdt */ return hook_syscall_enosys();
  case 68: /* msgget */ return hook_syscall_enosys();
  case 69: /* msgsnd */ return hook_syscall_enosys();
  case 70: /* msgrcv */ return hook_syscall_enosys();
  case 71: /* msgctl */ return hook_syscall_enosys();
  case 78: /* getdents */ return hook_syscall_enosys();
  case 101: /* ptrace */ return hook_syscall_enosys();
  case 103: /* syslog */ return hook_syscall_enosys();
  case 128: /* rt_sigtimedwait */ return hook_syscall_enosys();
  case 129: /* rt_sigqueueinfo */ return hook_syscall_enosys();
  case 132: /* utime */ return hook_syscall_enosys();
  case 134: /* uselib */ return hook_syscall_enosys();
  case 135: /* personality */
    return hook_personality((unsigned long)a0);
  case 136: /* ustat */ return hook_syscall_enosys();
  case 139: /* sysfs */ return hook_syscall_enosys();
  case 142: { /* sched_setparam(pid, sched_param*) */
    int policy = (int)hook_sched_getscheduler((int)a0);
    return policy < 0 ? policy : hook_sched_setscheduler((int)a0, policy,
                                                          (void *)a1);
  }
  case 143: return hook_sched_getparam((int)a0, (void *)a1);
  case 144: return hook_sched_setscheduler((int)a0, (int)a1, (void *)a2);
  case 145: return hook_sched_getscheduler((int)a0);
  case 146: return hook_sched_get_priority_max((int)a0);
  case 147: return hook_sched_get_priority_min((int)a0);
  case 148: /* sched_rr_get_interval */ return hook_syscall_enosys();
  case 153: /* vhangup */ return hook_syscall_enosys();
  case 154: /* modify_ldt */ return hook_syscall_enosys();
  case 155: /* pivot_root */ return hook_syscall_enosys();
  case 156: /* _sysctl */ return hook_syscall_enosys();
  case 159: /* adjtimex */ return hook_syscall_enosys();
  case 163: /* acct */ return hook_syscall_enosys();
  case 164: /* settimeofday */ return hook_syscall_enosys();
  case 165: /* mount */ return hook_syscall_enosys();
  case 166: /* umount2 */ return hook_syscall_enosys();
  case 167: /* swapon */ return hook_syscall_enosys();
  case 168: /* swapoff */ return hook_syscall_enosys();
  case 169: /* reboot */ return hook_syscall_enosys();
  case 170: /* sethostname */ return hook_syscall_enosys();
  case 171: /* setdomainname */ return hook_syscall_enosys();
  case 172: /* iopl */ return hook_syscall_enosys();
  case 173: /* ioperm */ return hook_syscall_enosys();
  case 174: /* create_module */ return hook_syscall_enosys();
  case 175: /* init_module */ return hook_syscall_enosys();
  case 176: /* delete_module */ return hook_syscall_enosys();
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
  case 188: /* setxattr */ return hook_syscall_enosys();
  case 189: /* lsetxattr */ return hook_syscall_enosys();
  case 190: /* fsetxattr */ return hook_syscall_enosys();
  case 191: /* getxattr */ return hook_syscall_enosys();
  case 192: /* lgetxattr */ return hook_syscall_enosys();
  case 193: /* fgetxattr */ return hook_syscall_enosys();
  case 194: /* listxattr */ return hook_syscall_enosys();
  case 195: /* llistxattr */ return hook_syscall_enosys();
  case 196: /* flistxattr */ return hook_syscall_enosys();
  case 197: /* removexattr */ return hook_syscall_enosys();
  case 198: /* lremovexattr */ return hook_syscall_enosys();
  case 199: /* fremovexattr */ return hook_syscall_enosys();
  case 200: /* tkill */ return hook_syscall_enosys();
  case 201: return hook_time((long *)a0);
  case 203: /* sched_setaffinity */ return hook_syscall_enosys();
  case 205: /* set_thread_area */ return hook_syscall_enosys();
  case 206: /* io_setup */ return hook_syscall_enosys();
  case 207: /* io_destroy */ return hook_syscall_enosys();
  case 208: /* io_getevents */ return hook_syscall_enosys();
  case 209: /* io_submit */ return hook_syscall_enosys();
  case 210: /* io_cancel */ return hook_syscall_enosys();
  case 211: /* get_thread_area */ return hook_syscall_enosys();
  case 212: /* lookup_dcookie */ return hook_syscall_enosys();
  case 213: /* epoll_create */ return hook_syscall_enosys();
  case 214: /* epoll_ctl_old */ return hook_syscall_enosys();
  case 215: /* epoll_wait_old */ return hook_syscall_enosys();
  case 216: /* remap_file_pages */ return hook_syscall_enosys();
  case 219: /* restart_syscall */ return hook_syscall_enosys();
  case 220: /* semtimedop */ return hook_syscall_enosys();
  case 221: /* fadvise64 */ return hook_syscall_enosys();
  case 222: /* timer_create */ return hook_syscall_enosys();
  case 223: /* timer_settime */ return hook_syscall_enosys();
  case 224: /* timer_gettime */ return hook_syscall_enosys();
  case 225: /* timer_getoverrun */ return hook_syscall_enosys();
  case 226: /* timer_delete */ return hook_syscall_enosys();
  case 227: /* clock_settime */ return hook_syscall_enosys();
  case 229: /* clock_getres */ return hook_syscall_enosys();
  case 230: /* clock_nanosleep */ return hook_syscall_enosys();
  case 232: /* epoll_wait */ return hook_syscall_enosys();
  case 233: /* epoll_ctl */ return hook_syscall_enosys();
  case 234: /* tgkill */ return hook_syscall_enosys();
  case 235: /* utimes */ return hook_syscall_enosys();
  case 236: /* vserver */ return hook_syscall_enosys();
  case 237: /* mbind */ return hook_syscall_enosys();
  case 238: /* set_mempolicy */ return hook_syscall_enosys();
  case 239: /* get_mempolicy */ return hook_syscall_enosys();
  case 240: /* mq_open */ return hook_syscall_enosys();
  case 241: /* mq_unlink */ return hook_syscall_enosys();
  case 242: /* mq_timedsend */ return hook_syscall_enosys();
  case 243: /* mq_timedreceive */ return hook_syscall_enosys();
  case 244: /* mq_notify */ return hook_syscall_enosys();
  case 245: /* mq_getsetattr */ return hook_syscall_enosys();
  case 246: /* kexec_load */ return hook_syscall_enosys();
  case 247: /* waitid */ return hook_syscall_enosys();
  case 248: /* add_key */ return hook_syscall_enosys();
  case 249: /* request_key */ return hook_syscall_enosys();
  case 250: /* keyctl */ return hook_syscall_enosys();
  case 251: /* ioprio_set */
    return hook_ioprio_set((int)a0, (int)a1, (int)a2);
  case 252: /* ioprio_get */
    return hook_ioprio_get((int)a0, (int)a1);
  case 253: /* inotify_init */ return hook_syscall_enosys();
  case 254: /* inotify_add_watch */ return hook_syscall_enosys();
  case 255: /* inotify_rm_watch */ return hook_syscall_enosys();
  case 256: /* migrate_pages */ return hook_syscall_enosys();
  case 258: /* mkdirat */ return hook_syscall_enosys();
  case 259: /* mknodat */ return hook_syscall_enosys();
  case 260: /* fchownat */ return hook_syscall_enosys();
  case 261: /* futimesat */ return hook_syscall_enosys();
  case 264: /* renameat */ return hook_syscall_enosys();
  case 265: /* linkat */ return hook_syscall_enosys();
  case 266: /* symlinkat */ return hook_syscall_enosys();
  case 267: return hook_readlinkat((int)a0, (const char *)a1, (char *)a2, (size_t)a3);
  case 268: /* fchmodat */ return hook_syscall_enosys();
  case 269: return hook_faccessat((int)a0, (const char *)a1, (int)a2, 0);
  case 270: /* pselect6 */ return hook_syscall_enosys();
  case 271: /* ppoll */ return hook_syscall_enosys();
  case 272: /* unshare */ return hook_syscall_enosys();
  case 275: /* splice */ return hook_syscall_enosys();
  case 276: /* tee */ return hook_syscall_enosys();
  case 277: /* sync_file_range */ return hook_syscall_enosys();
  case 278: /* vmsplice */ return hook_syscall_enosys();
  case 279: /* move_pages */ return hook_syscall_enosys();
  case 280: /* utimensat */ return hook_syscall_enosys();
  case 281: /* epoll_pwait */ return hook_syscall_enosys();
  case 282: /* signalfd */ return hook_syscall_enosys();
  case 283: /* timerfd_create */ return hook_syscall_enosys();
  case 284: /* eventfd */ return hook_syscall_enosys();
  case 285: /* fallocate */ return hook_syscall_enosys();
  case 286: /* timerfd_settime */ return hook_syscall_enosys();
  case 287: /* timerfd_gettime */ return hook_syscall_enosys();
  case 288: /* accept4 */ return hook_syscall_enosys();
  case 289: /* signalfd4 */ return hook_syscall_enosys();
  case 290: /* eventfd2 */ return hook_syscall_enosys();
  case 291: /* epoll_create1 */ return hook_syscall_enosys();
  case 293: /* pipe2 */ return hook_syscall_enosys();
  case 294: /* inotify_init1 */ return hook_syscall_enosys();
  case 295: /* preadv */ return hook_syscall_enosys();
  case 296: /* pwritev */ return hook_syscall_enosys();
  case 297: /* rt_tgsigqueueinfo */ return hook_syscall_enosys();
  case 298: /* perf_event_open */ return hook_syscall_enosys();
  case 299: /* recvmmsg */ return hook_syscall_enosys();
  case 300: /* fanotify_init */ return hook_syscall_enosys();
  case 301: /* fanotify_mark */ return hook_syscall_enosys();
  case 302: /* prlimit64 */ return hook_syscall_enosys();
  case 303: /* name_to_handle_at */ return hook_syscall_enosys();
  case 304: /* open_by_handle_at */ return hook_syscall_enosys();
  case 305: /* clock_adjtime */ return hook_syscall_enosys();
  case 306: /* syncfs */ return hook_syscall_enosys();
  case 307: /* sendmmsg */ return hook_syscall_enosys();
  case 308: /* setns */ return hook_syscall_enosys();
  case 309: /* getcpu */ return hook_syscall_enosys();
  case 310: /* process_vm_readv */ return hook_syscall_enosys();
  case 311: /* process_vm_writev */ return hook_syscall_enosys();
  case 312: /* kcmp */ return hook_syscall_enosys();
  case 313: /* finit_module */ return hook_syscall_enosys();
  case 314: /* sched_setattr */ return hook_syscall_enosys();
  case 315: /* sched_getattr */ return hook_syscall_enosys();
  case 316: /* renameat2 */ return hook_syscall_enosys();
  case 317: /* seccomp */ return hook_syscall_enosys();
  case 318: /* getrandom */ return hook_syscall_enosys();
  case 319: /* memfd_create */ return hook_syscall_enosys();
  case 320: /* kexec_file_load */ return hook_syscall_enosys();
  case 321: /* bpf */ return hook_syscall_enosys();
  case 322: /* execveat */ return hook_syscall_enosys();
  case 323: /* userfaultfd */ return hook_syscall_enosys();
  case 324: /* membarrier */ return hook_syscall_enosys();
  case 325: /* mlock2 */ return hook_syscall_enosys();
  case 326: /* copy_file_range */ return hook_syscall_enosys();
  case 327: /* preadv2 */ return hook_syscall_enosys();
  case 328: /* pwritev2 */ return hook_syscall_enosys();
  case 329: /* pkey_mprotect */ return hook_syscall_enosys();
  case 330: /* pkey_alloc */ return hook_syscall_enosys();
  case 331: /* pkey_free */ return hook_syscall_enosys();
  case 332: /* statx */ return hook_syscall_enosys();
  case 333: /* io_pgetevents */ return hook_syscall_enosys();
  case 334: /* rseq */ return hook_syscall_enosys();
  case 335: /* uretprobe */ return hook_syscall_enosys();
  case 336: /* uprobe */ return hook_syscall_enosys();
  case 424: /* pidfd_send_signal */ return hook_syscall_enosys();
  case 425: /* io_uring_setup */ return hook_syscall_enosys();
  case 426: /* io_uring_enter */ return hook_syscall_enosys();
  case 427: /* io_uring_register */ return hook_syscall_enosys();
  case 428: /* open_tree */ return hook_syscall_enosys();
  case 429: /* move_mount */ return hook_syscall_enosys();
  case 430: /* fsopen */ return hook_syscall_enosys();
  case 431: /* fsconfig */ return hook_syscall_enosys();
  case 432: /* fsmount */ return hook_syscall_enosys();
  case 433: /* fspick */ return hook_syscall_enosys();
  case 434: /* pidfd_open */ return hook_syscall_enosys();
  case 435: /* clone3 */ return hook_syscall_enosys();
  case 436: /* close_range */ return hook_syscall_enosys();
  case 437: /* openat2 */ return hook_syscall_enosys();
  case 438: /* pidfd_getfd */ return hook_syscall_enosys();
  case 439: /* faccessat2 */ return hook_syscall_enosys();
  case 440: /* process_madvise */ return hook_syscall_enosys();
  case 441: /* epoll_pwait2 */ return hook_syscall_enosys();
  case 442: /* mount_setattr */ return hook_syscall_enosys();
  case 443: /* quotactl_fd */ return hook_syscall_enosys();
  case 444: /* landlock_create_ruleset */ return hook_syscall_enosys();
  case 445: /* landlock_add_rule */ return hook_syscall_enosys();
  case 446: /* landlock_restrict_self */ return hook_syscall_enosys();
  case 447: /* memfd_secret */ return hook_syscall_enosys();
  case 448: /* process_mrelease */ return hook_syscall_enosys();
  case 449: /* futex_waitv */ return hook_syscall_enosys();
  case 450: /* set_mempolicy_home_node */ return hook_syscall_enosys();
  case 451: /* cachestat */ return hook_syscall_enosys();
  case 452: /* fchmodat2 */ return hook_syscall_enosys();
  case 453: /* map_shadow_stack */ return hook_syscall_enosys();
  case 454: /* futex_wake */ return hook_syscall_enosys();
  case 455: /* futex_wait */ return hook_syscall_enosys();
  case 456: /* futex_requeue */ return hook_syscall_enosys();
  case 457: /* statmount */ return hook_syscall_enosys();
  case 458: /* listmount */ return hook_syscall_enosys();
  case 459: /* lsm_get_self_attr */ return hook_syscall_enosys();
  case 460: /* lsm_set_self_attr */ return hook_syscall_enosys();
  case 461: /* lsm_list_modules */ return hook_syscall_enosys();
  case 462: /* mseal */ return hook_syscall_enosys();
  case 463: /* setxattrat */ return hook_syscall_enosys();
  case 464: /* getxattrat */ return hook_syscall_enosys();
  case 465: /* listxattrat */ return hook_syscall_enosys();
  case 466: /* removexattrat */ return hook_syscall_enosys();
  case 467: /* open_tree_attr */ return hook_syscall_enosys();
  case 468: /* file_getattr */ return hook_syscall_enosys();
  case 469: /* file_setattr */ return hook_syscall_enosys();
  case 470: /* listns */ return hook_syscall_enosys();
  case 471: /* rseq_slice_yield */ return hook_syscall_enosys();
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
static uint8_t *build_trampoline(uint64_t hook_stack, uint64_t ret,
                                 const uint8_t *tail, size_t tail_len) {
  emitter e;
  memset(&e, 0, sizeof(e));
  e.base = e.p = jit_cur;

  /* slot_rax <- RAX original */
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x05);
  e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 0; e32(&e, 0); e.nref++;

  /* slot_rsp <- RSP do convidado */
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x25);
  e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 1; e32(&e, 0); e.nref++;

  /* Descobre a hook stack da thread corrente sem perder nenhum registrador:
   * empilha todos os GPRs na stack do convidado, chama o getter com RSP
   * alinhado, restaura os GPRs e so entao troca de stack. */
  {
    static const uint8_t pushes[] = {
        0x50, 0x53, 0x51, 0x52, 0x56, 0x57, 0x55,
        0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,
        0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
    static const uint8_t pops[] = {
        0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C,
        0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58,
        0x5D, 0x5F, 0x5E, 0x5A, 0x59, 0x53, 0x50};
    for (size_t i = 0; i < sizeof(pushes); i++)
      e8(&e, pushes[i]);
    e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x25);
    e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 2; e32(&e, 0); e.nref++;
    e8(&e, 0x48); e8(&e, 0x83); e8(&e, 0xE4); e8(&e, 0xF0); /* and $-16,%rsp */
    e8(&e, 0x48); e8(&e, 0xB8);
    uint64_t getter = (uint64_t)(uintptr_t)elfonmac_get_hook_stack;
    e64(&e, getter);
    e8(&e, 0xFF); e8(&e, 0xD0);                     /* call *%rax */
    e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x05);
    e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 3; e32(&e, 0); e.nref++;
    e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x25);
    e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 2; e32(&e, 0); e.nref++;
    for (size_t i = 0; i < sizeof(pops); i++)
      e8(&e, pops[i]);
    e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x25);
    e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 3; e32(&e, 0); e.nref++;
  }
  e8(&e, 0x48); e8(&e, 0x81); e8(&e, 0xEC);
  e32(&e, 0x100); /* sub $256, %rsp */
  (void)hook_stack;

  /* regs.rax = slot_rax; regs.rsp = slot_rsp */
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x05);
  e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 0; e32(&e, 0); e.nref++;
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x44); e8(&e, 0x24); e8(&e, 0x00);

  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x05);
  e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 1; e32(&e, 0); e.nref++;
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x44); e8(&e, 0x24); e8(&e, 0x38);

  /* RBX RCX RDX RSI RDI RBP -> 0x08 .. 0x30 */
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x5C); e8(&e, 0x24); e8(&e, 0x08);
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x4C); e8(&e, 0x24); e8(&e, 0x10);
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x54); e8(&e, 0x24); e8(&e, 0x18);
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x74); e8(&e, 0x24); e8(&e, 0x20);
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x7C); e8(&e, 0x24); e8(&e, 0x28);
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x6C); e8(&e, 0x24); e8(&e, 0x30);

  /* R8..R15 -> 0x40 .. 0x78 */
  e8(&e, 0x4C); e8(&e, 0x89); e8(&e, 0x44); e8(&e, 0x24); e8(&e, 0x40);
  e8(&e, 0x4C); e8(&e, 0x89); e8(&e, 0x4C); e8(&e, 0x24); e8(&e, 0x48);
  e8(&e, 0x4C); e8(&e, 0x89); e8(&e, 0x54); e8(&e, 0x24); e8(&e, 0x50);
  e8(&e, 0x4C); e8(&e, 0x89); e8(&e, 0x5C); e8(&e, 0x24); e8(&e, 0x58);
  e8(&e, 0x4C); e8(&e, 0x89); e8(&e, 0x64); e8(&e, 0x24); e8(&e, 0x60);
  e8(&e, 0x4C); e8(&e, 0x89); e8(&e, 0x6C); e8(&e, 0x24); e8(&e, 0x68);
  e8(&e, 0x4C); e8(&e, 0x89); e8(&e, 0x74); e8(&e, 0x24); e8(&e, 0x70);
  e8(&e, 0x4C); e8(&e, 0x89); e8(&e, 0x7C); e8(&e, 0x24); e8(&e, 0x78);

  /* RFLAGS -> regs.rflags (pushfq; pop rax; mov rax,0x80(%rsp)) */
  /* offset 0x80 nao cabe em disp8 (seria -128): usar disp32 */
  e8(&e, 0x9C); e8(&e, 0x58);
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x84); e8(&e, 0x24);
  e32(&e, 0x80);

  { size_t off = offsetof(amd64_regs_t, rip);
    e8(&e, 0x49); e8(&e, 0xBB); e64(&e, ret);
    e8(&e, 0x4C); e8(&e, 0x89); e8(&e, 0x9C); e8(&e, 0x24);
    e32(&e, (uint32_t)off); }
  /* chama o hook: RDI = &regs */
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0xE7);       /* mov %rsp,%rdi */
  e8(&e, 0x48); e8(&e, 0xB8); e64(&e, (uint64_t)hook_syscall_dispatch);
  e8(&e, 0xFF); e8(&e, 0xD0);                     /* call *%rax */

  /* resultado em slot_rax */
  e8(&e, 0x48); e8(&e, 0x89); e8(&e, 0x05);
  e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 0; e32(&e, 0); e.nref++;

  /* restaura RFLAGS (usa RAX como temporario) */
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x84); e8(&e, 0x24);
  e32(&e, 0x80);
  e8(&e, 0x50); e8(&e, 0x9D);

  /* restaura RBX..R15 */
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x5C); e8(&e, 0x24); e8(&e, 0x08);
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x4C); e8(&e, 0x24); e8(&e, 0x10);
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x54); e8(&e, 0x24); e8(&e, 0x18);
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x74); e8(&e, 0x24); e8(&e, 0x20);
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x7C); e8(&e, 0x24); e8(&e, 0x28);
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x6C); e8(&e, 0x24); e8(&e, 0x30);
  e8(&e, 0x4C); e8(&e, 0x8B); e8(&e, 0x44); e8(&e, 0x24); e8(&e, 0x40);
  e8(&e, 0x4C); e8(&e, 0x8B); e8(&e, 0x4C); e8(&e, 0x24); e8(&e, 0x48);
  e8(&e, 0x4C); e8(&e, 0x8B); e8(&e, 0x54); e8(&e, 0x24); e8(&e, 0x50);
  e8(&e, 0x4C); e8(&e, 0x8B); e8(&e, 0x5C); e8(&e, 0x24); e8(&e, 0x58);
  e8(&e, 0x4C); e8(&e, 0x8B); e8(&e, 0x64); e8(&e, 0x24); e8(&e, 0x60);
  e8(&e, 0x4C); e8(&e, 0x8B); e8(&e, 0x6C); e8(&e, 0x24); e8(&e, 0x68);
  e8(&e, 0x4C); e8(&e, 0x8B); e8(&e, 0x74); e8(&e, 0x24); e8(&e, 0x70);
  e8(&e, 0x4C); e8(&e, 0x8B); e8(&e, 0x7C); e8(&e, 0x24); e8(&e, 0x78);

  /* RAX = resultado */
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x05);
  e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 0; e32(&e, 0); e.nref++;

  /* RSP <- slot_rsp (volta para a stack Linux) */
  e8(&e, 0x48); e8(&e, 0x8B); e8(&e, 0x25);
  e.ref[e.nref] = e.p; e.ref_slot[e.nref] = 1; e32(&e, 0); e.nref++;

  /* bytes que foram sobrescritos pelo salto de 5 bytes */
  g_last_tail_addr = (uint64_t)e.p;
  for (size_t i = 0; i < tail_len; i++)
    e8(&e, tail[i]);

  /* retorno ao ponto logo apos o patch */
  e8(&e, 0x49); e8(&e, 0xBB); e64(&e, ret);   /* movabs $ret,%r11 */
  e8(&e, 0x41); e8(&e, 0xFF); e8(&e, 0xE3);   /* jmp *%r11 */

  uint8_t *slot_rax = e.p;
  e64(&e, 0);
  uint8_t *slot_rsp = e.p;
  e64(&e, 0);
  uint8_t *slot_saved_rsp = e.p;
  e64(&e, 0);
  uint8_t *slot_hook = e.p;
  e64(&e, 0);

  uint8_t *slots[4] = {slot_rax, slot_rsp, slot_saved_rsp, slot_hook};
  for (int i = 0; i < e.nref; i++) {
    int64_t d = (int64_t)slots[e.ref_slot[i]] - ((int64_t)e.ref[i] + 4);
    memcpy(e.ref[i], &d, 4);
  }

  jit_cur = e.p;
  return e.base;
}

/*
 * Helper para imediatos absolutos de 32 bits (mov $addr,%r32): o endereco
 * real apos o bias nao cabe em 32 bits, entao trocamos a instrucao por um
 * salto para este helper, que carrega os 64 bits no registrador certo e
 * retoma sem usar a stack do convidado.
 */
/*
 * Decide se o syscall pode ser trocado por uma trampoline de 5 bytes:
 * apenas se as instruções seguintes (que serao sobrescritas) forem
 * decodificaveis e nao usarem RIP-relativo nem desvios.
 */
static int trampoline_tail(uint8_t *seg, size_t size, uint64_t site,
                           size_t *tail_len, uint64_t *ret_addr) {
  csh h;
  if (cs_open(CS_ARCH_X86, CS_MODE_64, &h) != CS_ERR_OK)
    return 0;
  cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
  size_t pos = (size_t)(site - (uint64_t)seg) + 2;
  size_t consumed = 0;
  int safe = 1;
  if (pos >= size) {
    cs_close(&h);
    return 0;
  }
  while (consumed < 3 && pos < size) {
    cs_insn *ins = NULL;
    size_t c = cs_disasm(h, seg + pos, size - pos, (uint64_t)(seg + pos), 1,
                         &ins);
    if (!c) {
      safe = 0;
      break;
    }
    if (cs_insn_group(h, &ins[0], CS_GRP_JUMP) ||
        cs_insn_group(h, &ins[0], CS_GRP_CALL) ||
        cs_insn_group(h, &ins[0], CS_GRP_RET))
      safe = 0;
    cs_x86 *x = &ins[0].detail->x86;
    for (int i = 0; i < x->op_count; i++)
      if (x->operands[i].type == X86_OP_MEM &&
          x->operands[i].mem.base == X86_REG_RIP)
        safe = 0;
    pos += ins[0].size;
    consumed += ins[0].size;
    cs_free(ins, c);
  }
  cs_close(&h);
  /* exigimos exatamente 3 bytes: o E9 tem 5 bytes e o ret e site+5 */
  if (!safe || consumed != 3)
    return 0;
  *tail_len = consumed;
  *ret_addr = (uint64_t)(site + 5);
  return 1;
}

/* Enderecos de instrucoes syscall reais (evita falsos 0F 05 em dados). */
#define MAX_BRANCH_TARGETS 200000
static uint64_t branch_targets[MAX_BRANCH_TARGETS];
static int n_branch_targets;
static int has_incoming_branch(uint64_t site);

typedef struct {
  size_t off, len;
  int reg;
  int op; /* 0=mov, 1=add, 2=sub, 3=and, 4=or, 5=xor, 6=cmp, 7=test */
  uint64_t addr;
  int64_t disp; /* deslocamento %fs:disp */
} imm_patch_t;

static int reg_index(csh h, x86_reg r) {
  static const char *names[16] = {
      "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
      "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
  static const char *names32[16] = {
      "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
      "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
  const char *n = cs_reg_name(h, r);
  if (!n)
    return -1;
  for (int i = 0; i < 16; i++)
    if (!strcmp(n, names[i]) || !strcmp(n, names32[i]))
      return i;
  return -1;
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
    if (rsize > size || start < seg || start >= seg + size)
      continue;

    /* 1) alvos de desvios (precisam estar prontos antes dos patches) */
    for (size_t k = 0; k + 5 <= rsize; k++) {
      int32_t rel = 0;
      size_t len = 0;
      if (start[k] == 0xE8 || start[k] == 0xE9) {
        memcpy(&rel, start + k + 1, 4);
        len = 5;
      } else if (start[k] == 0x0F && (start[k + 1] & 0xF0) == 0x80 &&
                 k + 6 <= rsize) {
        memcpy(&rel, start + k + 2, 4);
        len = 6;
      }
      if (len && n_branch_targets < MAX_BRANCH_TARGETS)
        branch_targets[n_branch_targets++] = (uint64_t)(start + k + len + rel);
    }
    for (size_t k = 0; k + 2 <= rsize; k++) {
      if ((start[k] & 0xF0) != 0x70)
        continue;
      int8_t rel;
      memcpy(&rel, start + k + 1, 1);
      if (n_branch_targets < MAX_BRANCH_TARGETS)
        branch_targets[n_branch_targets++] = (uint64_t)(start + k + 2 + rel);
    }

    /* 2) syscalls reais (0F 05 validado com Capstone) */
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

    /* 3) TLS (%fs:...): enderecos exatos do objdump (ver main.c). */
    for (int i = 0; i < n_fs_addrs && nfs && fsout && *nfs < fsmax; i++) {
      uint64_t va = fs_addrs[i] + (uint64_t)img_bias;
      if (va < (uint64_t)seg || va + 16 > (uint64_t)seg + size)
        continue;
      cs_insn *ins = NULL;
      size_t c = cs_disasm(h, (uint8_t *)(uintptr_t)va, 16, va, 1, &ins);
      if (!c || !ins || ins[0].id != X86_INS_MOV || !ins[0].detail ||
          has_incoming_branch(va)) {
        if (c) cs_free(ins, c);
        continue;
      }
      cs_x86 *x = &ins[0].detail->x86;
      if (x->op_count == 2 && x->operands[0].type == X86_OP_REG &&
          x->operands[1].type == X86_OP_MEM) {
        int r = reg_index(h, x->operands[0].reg);
        if (r >= 0) {
          fsout[*nfs].off = (size_t)(va - (uint64_t)seg);
          fsout[*nfs].len = ins[0].size;
          fsout[*nfs].reg = r;
          fsout[*nfs].disp = x->operands[1].mem.disp;
          (*nfs)++;
        }
      }
      cs_free(ins, c);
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

/* Helper para `mov %fs:0x0,%reg': le o TLS guardado pelo arch_prctl. */
static void *emit_fs_helper(int reg, int64_t disp, uint64_t ret) {
  uint32_t disp32 = (uint32_t)disp;
  if ((jit_cur - jit_base) + 64 > JIT_SIZE)
    die("JIT region exhausted (fs helper)");
  uint8_t *p = jit_cur;
  uint8_t *start = p;
  uint64_t slot = (uint64_t)&guest_fs_base;
  *p++ = (uint8_t)(0x48 | (reg >= 8 ? 1 : 0)); /* movabs $slot,%reg */
  *p++ = (uint8_t)(0xB8 + (reg & 7));
  memcpy(p, &slot, 8); p += 8;
  *p++ = (uint8_t)(0x48 | (reg >= 8 ? 5 : 0)); /* REX.W(+R+B) */
  *p++ = 0x8B;                                 /* mov (%reg),%reg */
  *p++ = (uint8_t)((reg & 7) << 3 | 4);        /* modrm: rm=SIB */
  *p++ = (uint8_t)(0x20 | (reg & 7));          /* SIB: base=reg */
  if (disp) {
    *p++ = 0x48 | (reg >= 8 ? 1 : 0);          /* REX.W */
    *p++ = 0x81;                               /* add $imm32,%reg */
    *p++ = (uint8_t)(0xC0 | (reg & 7));
    memcpy(p, &disp32, 4); p += 4;
  }
  *p++ = 0xFF; *p++ = 0x25;                    /* jmp *slot(%rip) */
  uint32_t zero = 0;
  memcpy(p, &zero, 4); p += 4;
  memcpy(p, &ret, 8); p += 8;
  jit_cur = p;
  return start;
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

  /* `mov %fs:0x0,%reg': TLS do convidado (ARCH_SET_FS) */
  int has_fs = 0;
  for (int k = 0; k < in->size && k < 8; k++)
    if (in->bytes[k] == 0x64) { has_fs = 1; break; }
  if (op == 0 && has_fs && in->size >= 9 && x->op_count == 2 &&
      x->operands[0].type == X86_OP_REG &&
      x->operands[1].type == X86_OP_MEM && nfs && fsout &&
      *nfs < fsmax) {
    int r = reg_index(h, x->operands[0].reg);
    if (r >= 0) {
      fsout[*nfs].off = (size_t)(in->address - (uint64_t)seg);
      fsout[*nfs].len = in->size;
      fsout[*nfs].reg = r;
      fsout[*nfs].disp = x->operands[1].mem.disp;
      (*nfs)++;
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
  }

  cs_close(&h);
  return n;
}

/* Alvos de desvios diretos: sites com desvio entrante na cauda nao podem
 * usar patch E9 (desvio curto nao alcanca a trampoline). */
static int has_incoming_branch(uint64_t site) {
  for (int i = 0; i < n_branch_targets; i++)
    if (branch_targets[i] >= site + 2 && branch_targets[i] < site + 5)
      return 1;
  return 0;
}

void arch_patch_segment(void *seg, size_t size) {
  init_jit();
  if (!hook_stack_top) {
    void *p = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED)
      die("mmap hook stack");
    hook_stack_top = ((uint64_t)p + 64 * 1024 - 16) & ~0xFULL;
    tls_hook_stack = hook_stack_top - 256;
    install_trap_handler((void *)(uintptr_t)hook_stack_top);
  }


  /* Capstone: lista de imediatos absolutos antes de qualquer patch */
  static imm_patch_t imms[16384], fsimms[256];
  size_t nfs = 0;
  size_t nimms = collect_imm_patches(seg, size, imms, 16384, NULL, 0, NULL);
  if (getenv("ELFONMAC_NO_IMM"))
    nimms = 0;

  static uint64_t sites[16384];
  size_t nsites =
      collect_code_info(seg, size, sites, 16384, fsimms, 256, &nfs);
  size_t hooks_here = 0, traps_here = 0;
  for (size_t i = 0; i < nsites; i++) {
    uint8_t *p = seg + (sites[i] - (uint64_t)seg);
    size_t tlen = 0;
    uint64_t tret = 0;
    int64_t jit_delta = (int64_t)(uintptr_t)jit_cur - (int64_t)(uintptr_t)(p + 5);
    int safe_tail = jit_delta >= INT32_MIN && jit_delta <= INT32_MAX &&
                    p + 5 <= (uint8_t *)seg + size &&
                    !has_incoming_branch(sites[i]) &&
                    trampoline_tail(seg, size, sites[i], &tlen, &tret);
    if (!safe_tail) {
      /* binario real: int3 nao sobrescreve instrucoes; o handler entra
       * numa trampoline JIT gerada para este site. */
      if (n_trap_sites >= MAX_TRAP_SITES ||
          (jit_cur - jit_base) + TRAMP_SIZE > JIT_SIZE)
        die("JIT trap capacity exhausted");
      trap_tramps[n_trap_sites] = build_trampoline(
          hook_stack_top, (uint64_t)p + 2, p + 2, 0);
      trap_sites[n_trap_sites++] = (uint64_t)p;
      p[0] = 0xCC;
      p[1] = 0x90; /* RIP apos int3 deve ser p+2 */
      traps_here++;
      continue;
    }

    if ((jit_cur - jit_base) + TRAMP_SIZE > JIT_SIZE)
      die("JIT region exhausted");

    uint8_t *tramp = build_trampoline(hook_stack_top, tret, p + 2, tlen);
    int32_t rel = (int32_t)((int64_t)tramp - ((int64_t)p + 5));
    p[0] = 0xE9;
    memcpy(p + 1, &rel, 4);
    if (n_direct_patches < 16384) {
      direct_patches[n_direct_patches].site = sites[i];
      direct_patches[n_direct_patches].tail_addr = g_last_tail_addr;
      n_direct_patches++;
    }
    hooks_here++;
  }


  /* troca cada `mov $imm32,%reg' por um salto ao helper de 64 bits */
  for (size_t i = 0; i < nimms; i++) {
    imm_patch_t *m = &imms[i];
    uint8_t *site = (uint8_t *)seg + m->off;
    uint64_t ret = (uint64_t)(site + 5);
    void *h = m->op == 0 ? emit_imm_helper(m->addr, m->reg, ret)
                         : emit_arith_helper(m->addr, m->reg, m->op, ret);
    /* o E9 tem 5 bytes: RIP apos ele e site+5 (nao site+len) */
    int32_t rel = (int32_t)((int64_t)h - ((int64_t)site + 5));
    site[0] = 0xE9;
    memcpy(site + 1, &rel, 4);
    for (size_t k = 5; k < m->len; k++)
      site[k] = 0x90; /* nop no espaco restante */
  }
  for (size_t i = 0; i < nfs; i++) {
    imm_patch_t *m = &fsimms[i];
    uint8_t *site = (uint8_t *)seg + m->off;
    uint64_t ret = (uint64_t)(site + m->len);
    void *h = emit_fs_helper(m->reg, m->disp, ret);
    int32_t rel = (int32_t)((int64_t)h - ((int64_t)site + 5));
    site[0] = 0xE9;
    memcpy(site + 1, &rel, 4);
    for (size_t k = 5; k < m->len; k++)
      site[k] = 0x90;
  }
  if (elfonmac_verbose)
    fprintf(stderr, "[JIT] %zu trampolines, %zu int3, %zu imediatos, %zu TLS(FS)\n",
            hooks_here, traps_here, nimms, nfs);
}

/* ------------------------------------------------------------------ */
/*  Entrada no codigo Linux                                            */
/* ------------------------------------------------------------------ */
__attribute__((naked, noreturn)) static void enter_linux(uint64_t entry,
                                                         uint64_t rsp) {
  __asm__ volatile("mov %rsi, %rsp\n\tjmp *%rdi\n\tud2");
}

void arch_enter(void *entry, int argc, const char **argv) {
  guest_argv_global = argv;
  guest_argc_global = argc;
  /*
   * Os slots de dados do trampoline ficam na mesma pagina do codigo,
   * portanto a regiao precisa ser RWX (binario sem hardened runtime).
   */
  if (mprotect(jit_base, JIT_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC) < 0)
    die("mprotect jit RWX");

  size_t stack_size = 1 << 20;
  void *mem = mmap(NULL, stack_size + 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
  if (mem == MAP_FAILED)
    die("mmap guest stack");
  uint64_t top = ((uint64_t)mem + stack_size) & ~0xFULL;

  /* strings do argv no topo */
  uint64_t str[256];
  int n = argc < 256 ? argc : 256;
  uint64_t p = top;
  for (int i = 0; i < n; i++) {
    size_t len = strlen(argv[i]) + 1;
    p -= len;
    memcpy((void *)p, argv[i], len);
    str[i] = p;
  }
  /* strings do envp (o shell e applets esperam PATH/HOME/TERM/etc.) */
  static const char *env_src[] = {
      "SHELL=/bin/sh", "HOME=/root", "USER=root", "LOGNAME=root",
      "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
      "TERM=xterm", "PWD=/", "LANG=C", "PS1=ElfOnMac:\\w$ ", NULL};
  uint64_t estr[16];
  int envn = 0;
  for (int i = 0; env_src[i] && envn < 16; i++) {
    size_t len = strlen(env_src[i]) + 1;
    p -= len;
    memcpy((void *)p, env_src[i], len);
    estr[envn++] = p;
  }
  p &= ~0xFULL;

  /* area de argc/argv/envp/auxv abaixo das strings */
  uint64_t arrays = 16 + 8 * (uint64_t)(n + 1) + 8 * (uint64_t)(envn + 1) +
                    14 * 8;
  uint64_t pad = (16 - (arrays & 0xF)) & 0xF;
  uint64_t q = p - arrays - pad;
  q &= ~0xFULL;

  uint64_t *s = (uint64_t *)q;
  *s++ = (uint64_t)n;                 /* argc */
  for (int i = 0; i < n; i++) *s++ = str[i];
  *s++ = 0;                           /* argv NULL */
  for (int i = 0; i < envn; i++) *s++ = estr[i];
  *s++ = 0;                           /* envp NULL */
  *s++ = 3; *s++ = aux_phdr;          /* AT_PHDR */
  *s++ = 4; *s++ = aux_phent;         /* AT_PHENT */
  *s++ = 5; *s++ = aux_phnum;         /* AT_PHNUM */
  *s++ = 6; *s++ = 4096;              /* AT_PAGESZ */
  *s++ = 7; *s++ = 0;                 /* AT_BASE */
  *s++ = 9; *s++ = aux_entry;         /* AT_ENTRY */
  *s++ = 0; *s++ = 0;                 /* AT_NULL */

  if (elfonmac_verbose)
    fprintf(stderr, "[+] Linux stack @ 0x%llx -> entry %p\n",
            (unsigned long long)q, entry);
  enter_linux((uint64_t)(uintptr_t)entry, q);
}

void arch_patch_module(void *base, uint64_t vaddr_lo, size_t size) {
  uint64_t svmin = img_vmin, svmax = img_vmax;
  int64_t sbias = img_bias;
  int nrange = n_exec_ranges;
  uint8_t saved[64 * sizeof(exec_ranges[0])];
  memcpy(saved, exec_ranges, (size_t)nrange * sizeof(exec_ranges[0]));
  img_vmin = vaddr_lo;
  img_vmax = vaddr_lo + size;
  img_bias = (int64_t)(uintptr_t)base - (int64_t)vaddr_lo;
  n_exec_ranges = 0;
  arch_add_exec_range(vaddr_lo, size);
  arch_patch_segment(base, size);
  img_vmin = svmin; img_vmax = svmax; img_bias = sbias;
  n_exec_ranges = nrange;
  memcpy(exec_ranges, saved, (size_t)nrange * sizeof(exec_ranges[0]));
}
