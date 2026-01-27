#include "elf.h"
#include "elfonmac.h"
#include <stdio.h>

#define ALT_STACK_SIZE (32ULL * 1024 * 1024)
#define REDZONE 256

void *jit_stack_top; // TLS por thread

static void setup_alt_stack(void) {
  void *base = mmap(NULL, ALT_STACK_SIZE, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANON, -1, 0);

  if (base == MAP_FAILED) {
    perror("mmap alt stack");
    _exit(1);
  }

  uint64_t sp = (uint64_t)base + ALT_STACK_SIZE;
  sp -= REDZONE;
  sp &= ~0xFULL; // alinhamento 16B

  jit_stack_top = (void *)sp;

  printf("[+] Alt stack base=%p top=%p\n", base, jit_stack_top);
}

/* ============================================================
 *  Utilitários
 * ============================================================ */

static void die(const char *msg) {
  perror(msg);
  exit(1);
}

/* ============================================================
 *  ELF Loader
 * ============================================================ */

int main(int argc, const char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <file.elf>\n", argv[0]);
    return 1;
  }

  int fd = open(argv[1], O_RDONLY);
  if (fd < 0)
    die("open");

  Elf64_Ehdr eh;
  read(fd, &eh, sizeof(eh));

  if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0)
    die("Not ELF");
  if (eh.e_machine != EM_AARCH64)
    die("Not AArch64");

  printf("[+] ELF64 AArch64 OK\n");

  /* -------------------------------------------------------- */

  Elf64_Addr min = UINT64_MAX;
  Elf64_Addr max = 0;

  lseek(fd, eh.e_phoff, SEEK_SET);

  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    read(fd, &ph, sizeof(ph));

    if (ph.p_type != PT_LOAD)
      continue;

    if (ph.p_vaddr < min)
      min = ph.p_vaddr;
    if (ph.p_vaddr + ph.p_memsz > max)
      max = ph.p_vaddr + ph.p_memsz;
  }

  size_t span = (max - min + 0xFFF) & ~0xFFF;

  void *base =
      mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON  | MAP_JIT, -1, 0);
  if (base == MAP_FAILED)
    die("mmap");

  printf("[+] Base @ %p\n", base);

  /* -------------------------------------------------------- */

  lseek(fd, eh.e_phoff, SEEK_SET);
  setup_alt_stack();

  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    read(fd, &ph, sizeof(ph));

    if (ph.p_type != PT_LOAD)
      continue;

    void *seg = (uint8_t *)base + (ph.p_vaddr - min);

    lseek(fd, ph.p_offset, SEEK_SET);
    read(fd, seg, ph.p_filesz);

    if (ph.p_memsz > ph.p_filesz)
      memset((uint8_t *)seg + ph.p_filesz, 0, ph.p_memsz - ph.p_filesz);

    if (ph.p_flags & PF_X)
      scan_for_syscalls(seg, ph.p_memsz, jit_stack_top);

    int prot = 0;
    if (ph.p_flags & PF_R)
      prot |= PROT_READ;
    if (ph.p_flags & PF_W)
      prot |= PROT_WRITE;
    if (ph.p_flags & PF_X)
      prot |= PROT_EXEC;

    mprotect(seg, ph.p_memsz, prot);
  }

  /* -------------------------------------------------------- */

  void (*entry)(void) = (void *)((uint8_t *)base + (eh.e_entry - min));

  int linux_argc = argc - 1;          // exclui argv[0] e argv[1]
  const char **linux_argv = argv + 1; // aponta para argv[2]...

  printf("[+] Linux argc=%d\n", linux_argc);
  for (int i = 0; i < linux_argc; i++) {
    printf("[+] Linux argv[%d]='%s'\n", i, linux_argv[i]);
  }

  run_linux_entry(entry, linux_argc, linux_argv);
  __builtin_unreachable();
}
