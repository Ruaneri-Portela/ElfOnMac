/* PT_INTERP loading, extracted from loader.c. */
#include "eom/core/loader/interp_loader.h"

#include "eom/core/loader/elf_image.h"
#include "eom/elfonmac.h"
#include "eom/guest_paths.h"
#include "eom/guest_vm.h"
#include "eom/x18_abi.h"
#include "eom/x18_rewrite.h"
#include "eom/bind/libc/libc_stub.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* Fatal loader error in host context (same contract as loader.c's die). */
static void die(const char *msg) {
  perror(msg);
  exit(1);
}

#define align_down(x) ((x) & ~(page_size - 1))
#define align_up(x) (((x) + page_size - 1) & ~(page_size - 1))

int eom_load_interp(const eom_interp_params *params, eom_interp_result *result) {
  int fd = params->fd;
  Elf64_Ehdr eh = *params->eh;
  uint64_t elf_size = params->elf_size;
  uint64_t page_size = params->page;
  void *base = params->base;
  uint64_t lo = params->lo, hi = params->hi;
  void *arm_arena = params->arm_arena;
  size_t arm_arena_size = params->arm_arena_size;
  const char *elf_path = params->elf_path;
  const char *guest_elf = params->guest_elf;
  (void)hi;
  memset(result, 0, sizeof(*result));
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
        !eom_elf_range_ok(ph.p_offset, ph.p_filesz, elf_size) ||
        pread(fd, interp_name, ph.p_filesz, ph.p_offset) != (ssize_t)ph.p_filesz ||
        interp_name[ph.p_filesz - 1] != '\0' || interp_name[0] != '/') {
      fprintf(stderr, "[-] invalid ELF interpreter path\n");
      
      return -1;
    }
    interp_path = interp_name;
  }
  int use_libc_stub = eom_libc_missing(fd, &eh, interp_path, guest_elf ? guest_elf : elf_path);
  int has_interp = 0;
  void *interp_base = NULL;
  int64_t interp_bias = 0;
  uint64_t interp_entry = 0;
  uint64_t interp_span = 0;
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
          "/lib64/aarch64-linux-gnu",
          "/opt/google/runtime/lib/aarch64-linux-gnu"};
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
      return -1;
    }
    Elf64_Ehdr ieh;
    uint64_t interp_size;
    if (eom_elf_file_size(ifd, &interp_size) != 0 ||
        pread(ifd, &ieh, sizeof(ieh), 0) != sizeof(ieh) ||
        !eom_elf_header_ok(&ieh, interp_size) || ieh.e_machine != eh.e_machine ||
        ieh.e_type != ET_DYN) {
      fprintf(stderr, "[-] invalid ELF interpreter header\n");
      close(ifd);
      return -1;
    }
    int native_interpreter = ieh.e_machine == arch_machine();
    size_t phsize = ieh.e_phnum * sizeof(Elf64_Phdr);
    Elf64_Phdr *iph = malloc(phsize);
    if (!iph || pread(ifd, iph, phsize, ieh.e_phoff) != (ssize_t)phsize) {
      fprintf(stderr, "[-] cannot read ELF interpreter program headers\n");
      free(iph);
      close(ifd);
      return -1;
    }
    uint64_t ivmin = UINT64_MAX, ivmax = 0;
    for (int i = 0; i < ieh.e_phnum; i++) {
      if (iph[i].p_type != PT_LOAD)
        continue;
      if (!eom_elf_load_segment_ok(&iph[i], interp_size, page_size)) {
        fprintf(stderr, "[-] invalid interpreter load segment %d\n", i);
        free(iph);
        close(ifd);
        return -1;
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
      return -1;
    }
    uint64_t ilo = align_down(ivmin);
    uint64_t ispan = align_up(ivmax) - ilo;
    interp_span = ispan;
    if (ispan > EOM_VM_MAX_IMAGE) {
      fprintf(stderr, "[-] interpreter image exceeds memory limit\n");
      free(iph); close(ifd);  return -1;
    }
    if (!eom_elf_metadata_ok(ifd, &ieh, interp_size, ilo, ilo + ispan)) {
      fprintf(stderr, "[-] invalid ELF interpreter metadata\n");
      free(iph); close(ifd);  return -1;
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
    if (ib == MAP_FAILED) {
      fprintf(stderr, "[-] mmap interp: %s\n", strerror(errno));
      return -1;
    }
#ifdef __aarch64__
    if (native_interpreter && arm_arena != MAP_FAILED) {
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
    if (native_interpreter) {
      /* Register executable ranges only for code handled by the host JIT. */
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
    }
#if defined(__x86_64__)
    /* The interpreter is a separate image: rescan it so `%fs:` sites in
     * the guest loader are patched too (the main image was patched above). */
    if (native_interpreter) {
      arch_reset_isa_lists();
      eom_auto_instruction_lists(ipath, ilo, ilo + ispan, 0);
    }
#endif
    /* Compat: o resolver de simbolos da musl mantem o nome em x18, mas o
     * Darwin reserva x18 (o kernel o zera na entrega de sinais). Troca os
     * usos pelo slot livre [sp,#0x38], somente na assinatura exata. */
    if (native_interpreter && ilo == 0 && ispan > 0x6a800) {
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
    if (native_interpreter && eom_x18_rewrite_active()) {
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
    if (native_interpreter && arm_arena != MAP_FAILED) {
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
      if (native_interpreter && (iph[i].p_flags & PF_X)) {
#if defined(__aarch64__) || defined(__arm64__)
        arch_patch_module_sections(seg, iph[i].p_vaddr, iph[i].p_memsz);
#else
        arch_patch_module(seg, iph[i].p_vaddr, iph[i].p_memsz,
                          ieh.e_type == ET_DYN);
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
    if (native_interpreter && itramp)
      arch_set_module_jit(NULL, 0);
#else
    (void)itramp;
#endif
    if (native_interpreter)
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

  result->use_libc_stub = use_libc_stub;
  result->has_interp = has_interp;
  result->interp_base = interp_base;
  result->interp_size = interp_span;
  result->interp_bias = interp_bias;
  result->interp_entry = interp_entry;
  return 0;
}
