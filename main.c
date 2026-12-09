/*
 * ElfOnMac — carregador de ELF64 Linux sem recompilacao e sem VM.
 * A unica diferenca em relacao ao Linux e a camada JIT que reescreve
 * cada instrucao `syscall' e transporta o contexto para o macOS.
 */
#define _XOPEN_SOURCE 700

#include "elf.h"
#include "elfonmac.h"
#include "linuxfs.h"
#include "elf/dynload.h"

static uint64_t elf_undyn(uint64_t v, uint64_t lo, int64_t bias) {
  return v >= lo + (uint64_t)bias ? v - (uint64_t)bias : v;
}
#include <ctype.h>
#include <signal.h>
#include <termios.h>
#include <ucontext.h>
#include <sys/stat.h>

#ifndef MAP_ANON
#define MAP_ANON 0x1000
#endif

extern int main(int, const char **);
static void crash_handler(int sig, siginfo_t *si, void *ctx) {
  ucontext_t *uc = (ucontext_t *)ctx;
#if defined(__x86_64__)
  fprintf(stderr, "[CRASH] sig=%d addr=%p rip=0x%llx rsp=0x%llx\n", sig,
          si->si_addr, (unsigned long long)uc->uc_mcontext->__ss.__rip,
          (unsigned long long)uc->uc_mcontext->__ss.__rsp);
#elif defined(__aarch64__) || defined(__arm64__)
  fprintf(stderr, "[CRASH] sig=%d addr=%p pc=0x%llx sp=0x%llx\n", sig,
          si->si_addr, (unsigned long long)uc->uc_mcontext->__ss.__pc,
          (unsigned long long)uc->uc_mcontext->__ss.__sp);
#else
  fprintf(stderr, "[CRASH] sig=%d addr=%p\n", sig, si->si_addr);
#endif
  _exit(128 + sig);
}

static void install_crash_handler(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = crash_handler;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS, &sa, NULL);
  sigaction(SIGILL, &sa, NULL);
  sigaction(SIGFPE, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
}

/*
 * Gera automaticamente a lista de instrucoes com imediato absoluto usando
 * o objdump cross do MacPorts (mesmo formato usado por run_busybox.sh).
 */
static void auto_imm_list(const char *path, uint64_t vmin, uint64_t vmax) {
  struct stat st;
  char cache[256];
  if (stat(path, &st) == 0) {
    snprintf(cache, sizeof(cache), "/tmp/elfonmac_imm_%llx_%llx_%llx",
             (unsigned long long)st.st_dev, (unsigned long long)st.st_ino,
             (unsigned long long)st.st_mtime);
    FILE *c = fopen(cache, "r");
    if (c) {
      char line[64];
      while (fgets(line, sizeof(line), c)) {
        uint64_t a = strtoull(line, NULL, 16);
        if (a)
          arch_add_imm_addr(a);
      }
      fclose(c);
      return;
    }
  } else {
    cache[0] = 0;
  }

  char cmd[1024];
  snprintf(cmd, sizeof(cmd), "x86_64-linux-objdump -d '%s' 2>/dev/null", path);
  FILE *f = popen(cmd, "r");
  if (!f)
    return;
  char line[512];
  char *dump = malloc(1 << 20);
  size_t dump_len = 0;
  if (dump)
    dump[0] = 0;
  size_t added = 0;
  while (fgets(line, sizeof(line), f)) {
    char *p = line;
    while (*p == ' ' || *p == '\t')
      p++;
    if (!isxdigit((unsigned char)*p))
      continue;
    char *end = NULL;
    uint64_t addr = strtoull(p, &end, 16);
    if (!end || *end != ':')
      continue;
    char *d = strchr(p, '$');
    if (!d || d[1] != '0' || (d[2] != 'x' && d[2] != 'X'))
      continue;
    char *vend = NULL;
    uint64_t v = strtoull(d + 3, &vend, 16);
    if (vend == d + 3 || *vend != ',')
      continue;
    if (v >= vmin && v < vmax) {
      arch_add_imm_addr(addr);
      added++;
      if (dump && dump_len + 32 < (1 << 20))
        dump_len += snprintf(dump + dump_len, (1 << 20) - dump_len,
                             "%llx\n", (unsigned long long)addr);
    }
  }
  pclose(f);
  if (cache[0] && dump) {
    FILE *c = fopen(cache, "w");
    if (c) {
      fwrite(dump, 1, dump_len, c);
      fclose(c);
    }
  }
  free(dump);
  if (elfonmac_verbose && added)
    fprintf(stderr, "[+] %zu enderecos de imediato detectados\n", added);
}

/* Lista exata de instrucoes `mov %fs:...,%reg` via objdump. Varrer bytes
 * na mao gera falsos positivos (ex.: o 0x64 no `jmp eb 64`). */
static void auto_fs_list(const char *path) {
  struct stat st;
  char cache[256];
  if (stat(path, &st) == 0) {
    snprintf(cache, sizeof(cache), "/tmp/elfonmac_fs_%llx_%llx_%llx",
             (unsigned long long)st.st_dev, (unsigned long long)st.st_ino,
             (unsigned long long)st.st_mtime);
    FILE *c = fopen(cache, "r");
    if (c) {
      char line[64];
      while (fgets(line, sizeof(line), c)) {
        uint64_t a = strtoull(line, NULL, 16);
        if (a) arch_add_fs_addr(a);
      }
      fclose(c);
      return;
    }
  } else {
    cache[0] = 0;
  }

  char cmd[1024];
  snprintf(cmd, sizeof(cmd), "x86_64-linux-objdump -d '%s' 2>/dev/null", path);
  FILE *f = popen(cmd, "r");
  if (!f) return;
  char line[512];
  char *dump = malloc(1 << 16);
  size_t dump_len = 0;
  if (dump) dump[0] = 0;
  while (fgets(line, sizeof(line), f)) {
    if (!strstr(line, "%fs:"))
      continue;
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (!isxdigit((unsigned char)*p)) continue;
    char *end = NULL;
    uint64_t addr = strtoull(p, &end, 16);
    if (!end || *end != ':') continue;
    arch_add_fs_addr(addr);
    if (dump && dump_len + 32 < (1 << 16))
      dump_len += snprintf(dump + dump_len, (1 << 16) - dump_len,
                           "%llx\n", (unsigned long long)addr);
  }
  pclose(f);
  if (cache[0] && dump) {
    FILE *c = fopen(cache, "w");
    if (c) { fwrite(dump, 1, dump_len, c); fclose(c); }
  }
  free(dump);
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

static void die(const char *msg) {
  perror(msg);
  exit(1);
}

int elfonmac_verbose;
static uint64_t page_size;

/* usados pelo hook de execve: reexecuta o loader com outro applet */
const char *g_loader_path;
const char *g_guest_elf;

static uint64_t align_down(uint64_t x) { return x & ~(page_size - 1); }
static uint64_t align_up(uint64_t x) { return (x + page_size - 1) & ~(page_size - 1); }

int main(int argc, const char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  install_crash_handler();
  /* Nao alterar o grupo de processo do terminal: isso faz o zsh suspender
   * o loader quando o shell convidado manipula o foreground. */
  elfonmac_verbose = getenv("ELFONMAC_VERBOSE") != NULL;
  g_loader_path = argv[0];
  if (argc > 1)
    g_guest_elf = argv[1];
  /* Applets de dump de bytes: implementacao nativa no host (o caminho
   * readv/TLS do musl nao e suportado pelo Darwin). */
  if (argc > 2) {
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
    fprintf(stderr, "usage: %s <linux.elf> [args...]\n", argv[0]);
    return 1;
  }

  page_size = (uint64_t)sysconf(_SC_PAGESIZE);

  int fd = open(argv[1], O_RDONLY);
  if (fd < 0)
    die("open");

  /* Dispatcher: ELF Linux -> ElfOnMac; qualquer outro -> loader do macOS */
  unsigned char magic[4];
  if (pread(fd, magic, 4, 0) != 4 || memcmp(magic, ELFMAG, SELFMAG) != 0) {
    close(fd);
    execv(argv[1], (char *const *)&argv[1]);
    perror("execv");
    return 127;
  }

  Elf64_Ehdr eh;
  if (read(fd, &eh, sizeof(eh)) != sizeof(eh))
    die("read ehdr");
  if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
      eh.e_ident[EI_CLASS] != ELFCLASS64)
    die("not an ELF64 file");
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
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    if (pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph)) != sizeof(ph))
      die("read phdr");
    if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
      continue;
    if (ph.p_vaddr < vmin) vmin = ph.p_vaddr;
    if (ph.p_vaddr + ph.p_memsz > vmax) vmax = ph.p_vaddr + ph.p_memsz;
  }
  if (vmin == UINT64_MAX)
    die("no PT_LOAD segments");

  uint64_t lo = align_down(vmin), hi = align_up(vmax);
  /*
   * MAP_FIXED e rejeitado em alguns macOS recentes. Pedimos o endereco
   * original como dica e aceitamos qualquer base: o bias resultante e
   * aplicado a segmentos e entry point. Binarios PIE/ET_DYN (e o teste
   * sem libc, que so usa enderecamento relativo ao RIP) funcionam assim.
   */
  void *desired = eh.e_type == ET_EXEC ? (void *)lo : NULL;
  void *base = mmap(desired, hi - lo, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANON, -1, 0);
  if (base == MAP_FAILED)
    die("mmap load image");
  int64_t bias = (int64_t)base - (int64_t)lo;
  arch_set_load_info(vmin, vmax, bias);

  /* Lista opcional de enderecos de instrucoes (gerada com objdump). */
  const char *list_path = getenv("ELFONMAC_IMM_ADDRS");
  if (!list_path && eh.e_type == ET_EXEC)
    auto_imm_list(argv[1], vmin, vmax);
    auto_fs_list(argv[1]);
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
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
      continue;

    void *seg = (uint8_t *)base + (ph.p_vaddr - lo);
    if (pread(fd, seg, ph.p_filesz, ph.p_offset) != (ssize_t)ph.p_filesz)
      die("read segment");
    if (ph.p_memsz > ph.p_filesz)
      memset((uint8_t *)seg + ph.p_filesz, 0, ph.p_memsz - ph.p_filesz);

  }

  /*
   * ET_EXEC nao tem relocacoes: ponteiros para dados/code ficam com os
   * enderecos virtuais originais. Aplicamos o bias a todo qword que aponta
   * para dentro da imagem (segmentos gravaveis).
   */
  size_t fixed_up = 0;
  if (eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (!(sh.sh_flags & SHF_ALLOC) || (sh.sh_flags & SHF_EXECINSTR) ||
          sh.sh_size < 8)
        continue;
      /* so secoes de dados: nunca .interp/.dynamic/.hash/.dynsym... */
      char name[64] = {0};
      if (eh.e_shstrndx < eh.e_shnum && sh.sh_name < sizeof(name)) {
        Elf64_Shdr strsh;
        pread(fd, &strsh, sizeof(strsh),
              eh.e_shoff + eh.e_shstrndx * sizeof(strsh));
        pread(fd, name, sizeof(name) - 1, strsh.sh_offset + sh.sh_name);
      }
      int is_data = (sh.sh_flags & SHF_WRITE) || !strncmp(name, ".rodata", 7) ||
                    !strncmp(name, ".data.rel.ro", 12);
      if (!is_data)
        continue;
      uint8_t *seg = (uint8_t *)base + (sh.sh_addr - lo);
      for (size_t off = 0; off + 8 <= sh.sh_size; off += 8) {
        uint64_t v;
        memcpy(&v, seg + off, 8);
        if (v >= vmin && v < vmax) {
          v += (uint64_t)bias;
          memcpy(seg + off, &v, 8);
          fixed_up++;
        }
      }
    }
  } else {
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
          v += (uint64_t)bias;
          memcpy(seg + off, &v, 8);
          fixed_up++;
        }
      }
    }
  }
  if (elfonmac_verbose && fixed_up)
    fprintf(stderr, "[+] fixed up %zu absolute pointer(s)\n", fixed_up);

  /*
   * Program headers carregam p_vaddr/p_paddr absolutos: o proprio glibc
   * le a sua tabela atraves de AT_PHDR, entao precisam do nosso bias.
   */
  if (bias && eh.e_type == ET_EXEC) {
    uint64_t *e = (uint64_t *)base;
    e[3] += (uint64_t)bias; /* e_entry */
    Elf64_Phdr *ph = (Elf64_Phdr *)((uint8_t *)base + eh.e_phoff);
    for (int i = 0; i < eh.e_phnum; i++) {
      ph[i].p_vaddr += (uint64_t)bias;
      ph[i].p_paddr += (uint64_t)bias;
    }
  }

  /* Carrega modulos compartilhados (shims X11/OpenGL) pedidos por DT_NEEDED */
  {
    const char *libdir = getenv("ELFONMAC_LIB_PATH");
    if (!libdir) libdir = "/tmp/elfonmac_lib";
    for (int i = 0; i < eh.e_phnum; i++) {
      Elf64_Phdr ph;
      pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
      if (ph.p_type != PT_DYNAMIC) continue;
      Elf64_Dyn *dyn = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
      for (; dyn->d_tag != DT_NULL; dyn++) {
        if (dyn->d_tag != DT_NEEDED) continue;
        if (getenv("ELFONMAC_DYNDBG"))
          fprintf(stderr, "[DYNDBG] NEEDED val=%llu\n",
                  (unsigned long long)dyn->d_un.d_val);
        const char *name = 0;
        /* string vem da tabela dinamica; procuramos em .dynstr via DT_STRTAB */
        Elf64_Dyn *d2 = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
        uint64_t strtab = 0;
        for (; d2->d_tag != DT_NULL; d2++)
          if (d2->d_tag == DT_STRTAB) { strtab = d2->d_un.d_ptr; break; }
        strtab = elf_undyn(strtab, lo, bias);
        if (strtab) name = (const char *)((uint8_t *)base + strtab - lo + dyn->d_un.d_val);
        if (!name || !*name) continue;
        if (getenv("ELFONMAC_DYNDBG"))
          fprintf(stderr, "[DYNDBG] name=%s strtab=%llx\n", name,
                  (unsigned long long)strtab);
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", libdir, name);
        if (elf_dyn_load(path) == 0 && elfonmac_verbose)
          fprintf(stderr, "[+] modulo %s carregado\n", name);
      }
    }
  }

  /* Relocacoes R_X86_64_RELATIVE de binarios PIE/ET_DYN */
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_DYNAMIC)
      continue;
    Elf64_Dyn *dyn = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
    uint64_t rela = 0, relasz = 0, relaent = sizeof(Elf64_Rela);
    uint64_t symtab_off = 0, strtab_off = 0;
    uint64_t jmprel = 0, pltrelsz = 0;
    for (; dyn->d_tag != DT_NULL; dyn++) {
      if (dyn->d_tag == DT_RELA) rela = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_RELASZ) relasz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_RELAENT) relaent = dyn->d_un.d_val;
      if (dyn->d_tag == DT_JMPREL) jmprel = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_PLTRELSZ) pltrelsz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_SYMTAB) symtab_off = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_STRTAB) strtab_off = dyn->d_un.d_ptr;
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
    for (uint64_t off = 0; off + relaent <= tablesz; off += relaent) {
      Elf64_Rela *r = (Elf64_Rela *)((uint8_t *)base + table - lo + off);
      uint32_t type = ELF64_R_TYPE(r->r_info);
      uint64_t *slot = (uint64_t *)((uint8_t *)base + (r->r_offset - lo));
      if (getenv("ELFONMAC_RELDBG"))
        fprintf(stderr, "[REL] tab=%d off=%llx roff=%llx type=%u slot=%p\n",
                tab, (unsigned long long)off, (unsigned long long)r->r_offset,
                type, (void*)slot);
      if (type == 8) /* R_X86_64_RELATIVE */
        *slot = (uint64_t)base + (r->r_addend - lo);
      else if (type == 37) /* R_X86_64_IRELATIVE */
        *slot = ((uint64_t(*)(uint64_t))((uint8_t *)base +
                (r->r_addend - lo)))((uint64_t)base);
      else if (type == 6 || type == 7 || type == 1) {
        /* GLOB_DAT / JUMP_SLOT / R_X86_64_64 via conector de simbolos */
        Elf64_Sym *sym = (Elf64_Sym *)((uint8_t *)base + symtab_off - lo);
        const char *nm = (const char *)((uint8_t *)base + strtab_off - lo +
                                        sym[ELF64_R_SYM(r->r_info)].st_name);
        uint64_t v = elf_dyn_resolve(nm);
        if (!v) fprintf(stderr, "[DYN] simbolo nao resolvido: %s\n", nm);
        *slot = v + r->r_addend;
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
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X))
      continue;
    void *seg = (uint8_t *)base + (ph.p_vaddr - lo);
    arch_patch_segment(seg, ph.p_memsz);
  }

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
    if (mprotect((void *)s, e - s, prot) < 0)
      die("mprotect segment");
  }
  close(fd);

  int guest_argc = argc - 2;
  const char **guest_argv = argv + 2;
  static const char *default_argv[] = {"busybox", NULL};
  if (guest_argc < 1) {
    guest_argv = default_argv;
    guest_argc = 1;
  }
  if (elfonmac_verbose)
    fprintf(stderr, "[+] entering Linux entry with argc=%d\n", guest_argc);

  lfs_set_context(argv[1], guest_argv, guest_argc, (uint64_t)base,
                  (uint64_t)(hi - lo));
  arch_set_auxv((uint64_t)base + eh.e_phoff, eh.e_phentsize, eh.e_phnum,
                (uint64_t)base + (eh.e_entry - lo));
  arch_enter((void *)((uint8_t *)base + (eh.e_entry - lo)), guest_argc,
             guest_argv);
  return 0;
}
