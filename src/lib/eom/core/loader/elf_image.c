/* ELF validation helpers extracted from loader.c. They only inspect the
 * file descriptor and headers: no loader state, no mapping side effects. */
#include "eom/core/loader/elf_image.h"

#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int eom_elf_file_size(int fd, uint64_t *size) {
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 0 || !S_ISREG(st.st_mode))
    return -1;
  *size = (uint64_t)st.st_size;
  return 0;
}

int eom_elf_range_ok(uint64_t off, uint64_t len, uint64_t size) {
  return off <= size && len <= size - off;
}

int eom_elf_header_ok(const Elf64_Ehdr *eh, uint64_t size) {
  return memcmp(eh->e_ident, ELFMAG, SELFMAG) == 0 &&
         eh->e_ident[EI_CLASS] == ELFCLASS64 &&
         eh->e_ident[EI_DATA] == ELFDATA2LSB &&
         eh->e_ident[EI_VERSION] == EV_CURRENT && eh->e_version == EV_CURRENT &&
         eh->e_ehsize == sizeof(*eh) &&
         (eh->e_type == ET_EXEC || eh->e_type == ET_DYN) &&
         eh->e_phnum != 0 && eh->e_phnum != PN_XNUM &&
         eh->e_phentsize == sizeof(Elf64_Phdr) &&
         eom_elf_range_ok(eh->e_phoff,
                          (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr), size) &&
         (!eh->e_shnum ||
          (eh->e_shentsize == sizeof(Elf64_Shdr) &&
           eom_elf_range_ok(eh->e_shoff,
                            (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr), size)));
}

int eom_elf_load_segment_ok(const Elf64_Phdr *ph, uint64_t size, uint64_t page) {
  /* The ELF spec requires p_vaddr == p_offset (mod p_align) for PT_LOAD.
   * A violating segment cannot be mapped at both its file and virtual
   * alignment, and the dynamic loader rejects it too. */
  if (ph->p_align > 1 && (ph->p_align & (ph->p_align - 1)) == 0 &&
      ((ph->p_vaddr - ph->p_offset) & (ph->p_align - 1)) != 0)
    return 0;
  return ph->p_filesz <= ph->p_memsz &&
         eom_elf_range_ok(ph->p_offset, ph->p_filesz, size) &&
         ph->p_vaddr <= UINT64_MAX - (page - 1) &&
         ph->p_memsz <= UINT64_MAX - (page - 1) - ph->p_vaddr;
}

/* Bound metadata independently of image size. Reject out-of-image sections
 * before any heuristic scan can read or modify unrelated host mappings. */
int eom_elf_metadata_ok(int fd, const Elf64_Ehdr *eh, uint64_t size,
                        uint64_t lo, uint64_t hi) {
  if (hi <= lo)
    return 0;
  for (unsigned i = 0; i < eh->e_phnum; i++) {
    Elf64_Phdr p;
    if (pread(fd, &p, sizeof(p), eh->e_phoff + i * sizeof(p)) != sizeof(p))
      return 0;
    if (p.p_filesz && !eom_elf_range_ok(p.p_offset, p.p_filesz, size))
      return 0;
    if (p.p_type == PT_DYNAMIC) {
      if (p.p_filesz > p.p_memsz || p.p_memsz > EOM_ELF_METADATA_MAX ||
          p.p_memsz % sizeof(Elf64_Dyn) || p.p_vaddr < lo ||
          !eom_elf_range_ok(p.p_vaddr - lo, p.p_memsz, hi - lo))
        return 0;
      int terminated = 0;
      for (uint64_t k = 0; k < p.p_filesz / sizeof(Elf64_Dyn); k++) {
        Elf64_Dyn d;
        if (pread(fd, &d, sizeof(d), p.p_offset + k * sizeof(d)) != sizeof(d))
          return 0;
        if (d.d_tag == DT_NULL) {
          terminated = 1;
          break;
        }
        /* Large PIEs such as Chrome carry over a million RELA entries. */
        if (d.d_tag == DT_RELASZ &&
            (d.d_un.d_val > 64ULL * 1024 * 1024 || d.d_un.d_val > size ||
             d.d_un.d_val % sizeof(Elf64_Rela)))
          return 0;
        if ((d.d_tag == DT_PLTRELSZ || d.d_tag == DT_STRSZ) &&
            d.d_un.d_val > EOM_ELF_METADATA_MAX)
          return 0;
        if (d.d_tag == DT_RELAENT && d.d_un.d_val != sizeof(Elf64_Rela))
          return 0;
      }
      if (!terminated)
        return 0;
    }
  }
  for (unsigned i = 0; i < eh->e_shnum; i++) {
    Elf64_Shdr sh;
    if (pread(fd, &sh, sizeof(sh), eh->e_shoff + i * sizeof(sh)) != sizeof(sh))
      return 0;
    if (sh.sh_type != SHT_NOBITS && sh.sh_size &&
        !eom_elf_range_ok(sh.sh_offset, sh.sh_size, size))
      return 0;
    /* TLS NOBITS (.tbss) is allocated per thread, not inside a PT_LOAD:
     * its address range may sit in a hole or past the last segment. */
    if ((sh.sh_flags & SHF_ALLOC) && !(sh.sh_flags & SHF_TLS) && sh.sh_size &&
        (sh.sh_addr < lo || !eom_elf_range_ok(sh.sh_addr - lo, sh.sh_size, hi - lo)))
      return 0;
    if (sh.sh_type == SHT_DYNSYM && sh.sh_size > EOM_ELF_METADATA_MAX)
      return 0;
  }
  return 1;
}
