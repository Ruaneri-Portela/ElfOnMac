/* Main guest image loading, extracted from loader.c. */
#include "eom/core/loader/main_image.h"
#include "eom/core/loader/rosetta_route.h"

#include "eom/core/loader/elf_image.h"
#include "eom/elfonmac.h"
#include "eom/fex_backend.h"
#include "eom/guest_vm.h"
#include "eom/core/loader/image_map.h"
#include "eom/core/loader/process_title.h"
#include "eom/core/elf/dynamic_loader.h"
#include "eom/x18_abi.h"
#include "eom/x18_rewrite.h"

#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* Fatal error in host context (same contract as loader.c's die). */
static void die(const char *msg) {
  perror(msg);
  exit(1);
}

#define align_down(x) ((x) & ~(page_size - 1))
#define align_up(x) (((x) + page_size - 1) & ~(page_size - 1))

#if defined(__x86_64__)
/* Keep the usual Linux ET_EXEC range free while X11/CGL initialize. With a
 * small Mach-O PAGEZERO, their early allocations would otherwise occupy it. */
extern unsigned char *eom_x86_image_base;
static int x86_image_used;
static const size_t x86_image_reservation_size = 64ULL * 1024 * 1024;
#endif

int eom_main_image_load(int argc, const char **argv, int exec_mode,
                        uint64_t page, eom_main_image *image) {
  uint64_t page_size = page;
  char elf_host_path[EOM_PATH_CAP];
  memset(image, 0, sizeof(*image));
  const char *elf_path = g_guest_elf ? g_guest_elf : argv[1];
  /* ps/Activity Monitor mostram o binario do convidado, nao o loader.
   * Usa o nome visivel ao convidado: /bin/sleep continua "sleep" mesmo
   * quando o host resolve o symlink para busybox. */
  const char *guest_title = strrchr(elf_path, '/');
  guest_title = guest_title ? guest_title + 1 : elf_path;
  eom_title_apply(guest_title);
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
  if (eom_elf_file_size(fd, &elf_size) != 0 ||
      pread(fd, &eh, sizeof(eh), 0) != sizeof(eh) ||
      !eom_elf_header_ok(&eh, elf_size)) {
    fprintf(stderr, "[-] invalid or unsupported ELF64 header\n");
    close(fd);
    return 1;
  }
  const char *selected_engine = getenv("EOM_GUEST_ENGINE");
  if (selected_engine &&
      ((!strcmp(selected_engine, "fex") && eh.e_machine != EM_X86_64) ||
       (!strcmp(selected_engine, "rosetta") && eh.e_machine != EM_X86_64))) {
    fprintf(stderr, "[-] backend '%s' requires an x86-64 Linux guest\n",
            selected_engine);
    close(fd);
    return 1;
  }
  if (eh.e_machine == EM_X86_64 && eom_rosetta_route_guest(eh.e_machine, exec_mode) < 0) {
    close(fd);
    return 1;
  }
  int eom_fex_x86_guest =
      eh.e_machine == EM_X86_64 &&
#if defined(__aarch64__) || defined(__arm64__)
      eom_fex_enabled();
#else
      0;
#endif
  if (eh.e_machine != arch_machine() && !eom_fex_x86_guest) {
    fprintf(stderr, "[-] wrong architecture: expected %d, got %d\n",
            arch_machine(), eh.e_machine);
    return 1;
  }
  if (elfonmac_verbose)
    fprintf(stderr, "[+] ELF64 %s OK (entry=0x%llx)\n",
            eh.e_machine == EM_X86_64 ? "x86-64" : "AArch64",
            (unsigned long long)eh.e_entry);

  /* Intervalo virtual ocupado pelo binario, lacunas entre segmentos e
   * buracos entre secoes (ver src/lib/core/loader/image_map.c). */
  eom_elf_layout layout;
  int lr = eom_elf_layout_read(fd, &eh, elf_size, page_size, &layout);
  if (lr == EOM_ELF_LAYOUT_READ_ERR)
    die("read phdr");
  if (lr == EOM_ELF_LAYOUT_BAD_SEGMENT) {
    fprintf(stderr, "[-] invalid ELF load segment %d\n", layout.bad_segment);
    close(fd);
    return 1;
  }
  if (lr == EOM_ELF_LAYOUT_EMPTY)
    die("no PT_LOAD segments");
  uint64_t vmin = layout.vmin, vmax = layout.vmax;
  uint64_t *gap_lo = layout.gap_lo, *gap_hi = layout.gap_hi;
  int ngap = layout.ngap;
  uint64_t *hole_lo = layout.hole_lo, *hole_hi = layout.hole_hi;
  int nhole = layout.nhole;
  uint64_t lo = layout.lo, hi = layout.hi;
  g_main_image_vmin = lo;
  g_main_image_vmax = hi;
  if (hi <= lo || hi - lo > EOM_VM_MAX_MAIN_IMAGE) {
    fprintf(stderr, "[-] invalid ELF image span\n");
    close(fd);
    return 1;
  }
  /*
   * MAP_FIXED e rejeitado em alguns macOS recentes. Pedimos o endereco
   * original como dica e aceitamos qualquer base: o bias resultante e
   * aplicado a segmentos e entry point. Binarios PIE/ET_DYN (e o teste
   * sem libc, que so usa enderecamento relativo ao RIP) funcionam assim.
   */
  if (!eom_elf_metadata_ok(fd, &eh, elf_size, lo, hi)) {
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

  switch (eom_elf_map_segments(fd, &eh, base, lo)) {
  case EOM_ELF_MAP_READ_PHDR:
    die("read load phdr");
  case EOM_ELF_MAP_READ_SEGMENT:
    die("read segment");
  default:
    break;
  }
  /* Remove guest x18 uses before the svc sites are patched: Darwin restores
   * x18 from the thread's platform state on exception returns. */
  if (eh.e_machine == EM_AARCH64 && eom_x18_rewrite_active()) {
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

  image->fd = fd;
  image->eh = eh;
  image->elf_size = elf_size;
  image->elf_path = elf_path;
  image->is_script = is_script;
  if (is_script)
    image->script = script;
  image->base = base;
  image->lo = lo;
  image->hi = hi;
  image->bias = bias;
  image->arm_arena = arm_arena;
  image->arm_arena_size = arm_arena_size;
  image->vmin = vmin;
  image->vmax = vmax;
  if ((uintptr_t)elf_path >= (uintptr_t)elf_host_path &&
      (uintptr_t)elf_path < (uintptr_t)elf_host_path + sizeof(elf_host_path)) {
    size_t off = (size_t)(elf_path - elf_host_path);
    memcpy(image->elf_host_path, elf_host_path, sizeof(elf_host_path));
    image->elf_path = image->elf_host_path + off;
  }
  return 0;
}

/* Program headers carry absolute p_vaddr/p_paddr: glibc reads its own table
 * through AT_PHDR, so both the table and e_entry need the load bias. */
void eom_main_image_bias_headers(uint8_t *base, const Elf64_Ehdr *eh,
                                 int64_t bias) {
  uint64_t *e = (uint64_t *)base;
  e[3] += (uint64_t)bias; /* e_entry */
  Elf64_Phdr *ph = (Elf64_Phdr *)(base + eh->e_phoff);
  for (int i = 0; i < eh->e_phnum; i++) {
    ph[i].p_vaddr += (uint64_t)bias;
    ph[i].p_paddr += (uint64_t)bias;
  }
}
