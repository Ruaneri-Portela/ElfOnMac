/* Main image permissions and stack/RELRO policy, extracted from loader.c. */
#include "eom/core/loader/image_permissions.h"

#include "eom/elfonmac.h"
#include "eom/fex_backend.h"
#include "eom/guest_vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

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

#define align_down(x) ((x) & ~(page - 1))
#define align_up(x) (((x) + page - 1) & ~(page - 1))

/* Fatal loader error in host context (same contract as loader.c's die). */
static void die(const char *msg) {
  perror(msg);
  exit(1);
}

void eom_apply_image_permissions(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                                 uint64_t lo, uint64_t page, int use_libc_stub) {
  int x86_fex =
      eh->e_machine == EM_X86_64 && eom_fex_enabled();
#if defined(__x86_64__)
  int exec_sections_known = 0;
  int exec_section_count = 0;
  if (!x86_fex) {
    arch_reset_exec_ranges();
    if (eh->e_shoff && eh->e_shnum &&
        eh->e_shentsize == sizeof(Elf64_Shdr)) {
      exec_sections_known = 1;
      for (unsigned i = 0; i < eh->e_shnum; i++) {
        Elf64_Shdr sh;
        if (pread(fd, &sh, sizeof(sh),
                  eh->e_shoff + (off_t)i * sizeof(sh)) != sizeof(sh)) {
          arch_reset_exec_ranges();
          exec_sections_known = 0;
          exec_section_count = 0;
          break;
        }
        if (sh.sh_flags & SHF_EXECINSTR) {
          arch_add_exec_range(sh.sh_addr, sh.sh_size);
          exec_section_count++;
        }
      }
    }
  }
#endif
  for (int i = 0; i < eh->e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X))
      continue;
    void *seg = (uint8_t *)base + (ph.p_vaddr - lo);
    if (!x86_fex) {
#if defined(__x86_64__)
      if (!exec_sections_known || exec_section_count)
        arch_patch_module(seg, ph.p_vaddr, ph.p_memsz, eh->e_type == ET_DYN);
#else
      arch_patch_segment(seg, ph.p_memsz);
#endif
    }
  }
#if defined(__x86_64__)
  if (!x86_fex)
    arch_reset_exec_ranges();
#endif
  /* Stack and RELRO policy come from the program headers. GNU_STACK's
   * p_memsz is normally 0 and only PF_X matters; RELRO is applied below
   * after every relocation has run. */
  g_gnu_stack_exec = 0;
  g_gnu_stack_size = 0;
  g_gnu_relro_lo = g_gnu_relro_hi = 0;
  for (int i = 0; i < eh->e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph));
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
  for (int i = 0; i < eh->e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph));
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
}
