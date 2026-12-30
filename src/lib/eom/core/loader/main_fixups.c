/* Main image absolute-pointer fixups, extracted from loader.c. */
#include "eom/core/loader/main_fixups.h"

#include "eom/core/loader/elf_image.h"
#include "eom/elfonmac.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int printable_bytes(const uint8_t *p, size_t len) {
  for (size_t i = 0; i < len; i++)
    if (p[i] < 0x20 || p[i] > 0x7e)
      return 0;
  return 1;
}

static int eom_cmp_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

/* Tamanho aproximado de uma tabela de saltos lida por carga estreita
 * indexada: usa o limite do `cmp wIndex, #N` que precede o adrp.
 * Retorna 0 quando nao ha limite identificavel. */
static size_t eom_jump_table_span(const uint32_t *code, size_t adrp_k,
                                  uint32_t load_ins) {
  unsigned rm = (load_ins >> 16) & 31;
  unsigned size = (load_ins & 0xFFE00000u) == 0x78600000u   ? 2u  /* ldrh */
                  : (load_ins & 0xFFE00000u) == 0x78A00000u ? 2u  /* ldrsh */
                  : (load_ins & 0xFFE00000u) == 0xB8A00000u ? 4u  /* ldrsw */
                                                           : 1u; /* ldrb */
  unsigned shift = ((load_ins >> 12) & 1) ? (size == 4 ? 2u : size == 2 ? 1u : 0u)
                                          : 0u;
  size_t scale = (size_t)1 << shift;
  /* A forward b.ls can skip a whole default block containing another
   * comparison of the same register. Prefer the edge into the table. */
  size_t fallthrough = 0;
  for (size_t z = adrp_k; z-- > 0 && adrp_k - z <= 12;) {
    uint32_t ins = code[z];
    if ((ins & 0xFFC00000u) == 0x71000000u /* subs imediato */ &&
        ((ins >> 5) & 31) == rm && (ins & 31) == 31 /* cmp */) {
      size_t span = ((size_t)((ins >> 10) & 0xFFFu) + 1) * scale;
      uint32_t branch = code[z + 1];
      size_t target = z + 1 + ((branch >> 5) & 0x7ffffu);
      if ((branch & 0xff00001fu) == 0x54000009u &&
          target <= adrp_k && adrp_k - target <= 2)
        return span;
      if (!fallthrough && (size != 1 || (branch & 0xff00001fu) == 0x54000008u))
        fallthrough = span;
    }
  }
  return fallthrough;
}

/* Registra [start, start+span) como regiao lida por cargas estreitas
 * indexadas (tabela de saltos ou similar). */
static void eom_note_narrow(uint64_t **arr, size_t *n, size_t *cap,
                            uint64_t start, size_t span) {
  if (*n + 2 > *cap) {
    size_t next = *cap ? *cap * 2 : 256;
    uint64_t *grown = realloc(*arr, next * sizeof(uint64_t));
    if (!grown)
      return;
    *arr = grown;
    *cap = next;
  }
  (*arr)[(*n)++] = start;
  (*arr)[(*n)++] = start + span;
}

size_t eom_fixup_main_image(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                            uint64_t lo, uint64_t hi, uint64_t vmin,
                            uint64_t vmax, int64_t bias, int has_interp,
                            int use_libc_stub) {
  /*
   * ET_EXEC nao tem relocacoes: ponteiros para dados/code ficam com os
   * enderecos virtuais originais. Aplicamos o bias a todo qword que aponta
   * para dentro da imagem (segmentos gravaveis).
   */
  if (getenv("ELFONMAC_FIXDBG") && eh->e_type == ET_EXEC) {
    uint32_t *gh = (uint32_t *)((uint8_t *)base + 0x2d0);
    fprintf(stderr, "[FIX] gnu.hash mem: %08x %08x %08x %08x\n", gh[0], gh[1],
            gh[2], gh[3]);
  }
  size_t fixed_up = 0;
  /* Simbolos definidos do .dynsym (para o scan saber quais qwords em
   * secoes gravaveis sao ponteiros de verdade, sem tocar em dados
   * empacotados que apenas parecem enderecos). */
  uint64_t *sym_vas = NULL;
  size_t n_sym_vas = 0;
  uint64_t *obj8_vas = NULL;
  size_t n_obj8_vas = 0;
  uint64_t *obj_va = NULL, *obj_sz = NULL;
  size_t n_obj = 0;
  uint64_t nobits_va[64], nobits_sz[64];
  size_t n_nobits = 0;
  uint64_t *sym_tab_val = NULL; /* per-index defined sym VA (0=undef) */
  size_t n_sym_tab = 0;
  uint64_t *reloc_slots = NULL; /* r_offsets cobertos por DT_RELA */
  size_t n_reloc_slots = 0;
  if (has_interp && eh->e_shoff && eh->e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh->e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh->e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_type != SHT_DYNSYM)
        continue;
      size_t cnt = sh.sh_size / sizeof(Elf64_Sym);
      sym_vas = malloc(cnt * sizeof(uint64_t));
      obj8_vas = malloc(cnt * sizeof(uint64_t));
      obj_va = malloc(cnt * sizeof(uint64_t));
      obj_sz = malloc(cnt * sizeof(uint64_t));
      if (!sym_vas || !obj8_vas || !obj_va || !obj_sz)
        break;
      sym_tab_val = calloc(cnt, sizeof(uint64_t));
      n_sym_tab = cnt;
      if (getenv("EOM_DEBUG_SYMS"))
        fprintf(stderr,
                "[SYMS] cnt=%zu sym_vas=%p obj8=%p obj=%p sz=%p pid=%d\n", cnt,
                (void *)sym_vas, (void *)obj8_vas, (void *)obj_va,
                (void *)obj_sz, getpid());
      for (size_t j = 0; j < cnt; j++) {
        Elf64_Sym sym;
        if (pread(fd, &sym, sizeof(sym), sh.sh_offset + j * sizeof(sym)) !=
            sizeof(sym))
          continue;
        if (sym.st_shndx == SHN_UNDEF || !sym.st_value)
          continue;
        if (sym_tab_val)
          sym_tab_val[j] = sym.st_value;
        sym_vas[n_sym_vas++] = sym.st_value;
        unsigned char type = ELF64_ST_TYPE(sym.st_info);
        if (type == STT_OBJECT) {
          if (sym.st_size == 8)
            obj8_vas[n_obj8_vas++] = sym.st_value;
          if (sym.st_size > 8) {
            if (n_obj >= cnt || (uintptr_t)obj_va < 0x10000 ||
                (uintptr_t)obj_sz < 0x10000) {
              fprintf(stderr,
                      "[SYMS] reject cnt=%zu n_obj=%zu va=%p sz=%p val=%#llx\n",
                      cnt, n_obj, (void *)obj_va, (void *)obj_sz,
                      (unsigned long long)sym.st_value);
              break;
            }
            obj_va[n_obj] = sym.st_value;
            obj_sz[n_obj] = sym.st_size;
            n_obj++;
          }
        }
      }
      break;
    }
    for (int i = 0; i < eh->e_shnum && n_nobits < 64; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh->e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_type == SHT_NOBITS && (sh.sh_flags & SHF_ALLOC) && sh.sh_size) {
        nobits_va[n_nobits] = sh.sh_addr;
        nobits_sz[n_nobits] = sh.sh_size;
        n_nobits++;
      }
    }
    /* Aplica as relocacoes do proprio binario (ABS64/RELATIVE definidos):
     * o ld.so as refara depois por cima, mas registrar os r_offsets
     * permite ao scan nao biasar duas vezes slots ja cobertos. */
    {
      uint64_t rela_va = 0, relasz = 0, jmprel_va = 0, pltrelsz = 0;
      for (int i = 0; i < eh->e_phnum; i++) {
        Elf64_Phdr ph;
        if (pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph)) != sizeof(ph))
          continue;
        if (ph.p_type != PT_DYNAMIC)
          continue;
        for (uint64_t off = 0; off + 16 <= ph.p_filesz; off += 16) {
          Elf64_Dyn dyn;
          if (pread(fd, &dyn, sizeof(dyn), ph.p_offset + off) != sizeof(dyn))
            break;
          if (dyn.d_tag == DT_RELA) rela_va = dyn.d_un.d_ptr;
          else if (dyn.d_tag == DT_RELASZ) relasz = dyn.d_un.d_val;
          else if (dyn.d_tag == DT_JMPREL) jmprel_va = dyn.d_un.d_ptr;
          else if (dyn.d_tag == DT_PLTRELSZ) pltrelsz = dyn.d_un.d_val;
          if (dyn.d_tag == DT_NULL) break;
        }
        break;
      }
      if ((rela_va && relasz) || (jmprel_va && pltrelsz)) {
        /* VA -> offset no ficheiro via PT_LOAD */
        int64_t rela_off = -1, plt_off = -1;
        for (int i = 0; i < eh->e_phnum; i++) {
          Elf64_Phdr ph;
          if (pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph)) != sizeof(ph))
            continue;
          if (ph.p_type != PT_LOAD)
            continue;
          if (rela_va >= ph.p_vaddr && rela_va < ph.p_vaddr + ph.p_filesz)
            rela_off = (int64_t)(ph.p_offset + (rela_va - ph.p_vaddr));
          if (jmprel_va >= ph.p_vaddr && jmprel_va < ph.p_vaddr + ph.p_filesz)
            plt_off = (int64_t)(ph.p_offset + (jmprel_va - ph.p_vaddr));
        }
        if (rela_off >= 0 || plt_off >= 0) {
          size_t nrel = rela_off >= 0 ? relasz / sizeof(Elf64_Rela) : 0;
          /* JUMP_SLOTs do .rela.plt: o ld.so faz *slot += l_addr no lazy
           * binding, por isso o scan nao pode biasar estes slots antes. */
          size_t nplt = plt_off >= 0 ? pltrelsz / sizeof(Elf64_Rela) : 0;
          reloc_slots = malloc((nrel + nplt) * sizeof(uint64_t));
          if (reloc_slots) {
            size_t applied = 0;
            for (size_t j = 0; j < nrel; j++) {
              Elf64_Rela rel;
              if (pread(fd, &rel, sizeof(rel), rela_off + j * sizeof(rel)) !=
                  sizeof(rel))
                break;
              reloc_slots[n_reloc_slots++] = rel.r_offset;
              uint32_t type = (uint32_t)rel.r_info;
              uint64_t *slot = (uint64_t *)((uint8_t *)base + (rel.r_offset - lo));
              if (rel.r_offset < lo || !eom_elf_range_ok(rel.r_offset-lo,8,hi-lo))
                continue;
              if (type == 1027) { /* R_AARCH64_RELATIVE */
                *slot = (uint64_t)bias + (uint64_t)rel.r_addend;
                applied++;
              } else if (type == 1024) { /* R_AARCH64_ABS64 */
                uint64_t si = rel.r_info >> 32;
                if (si < n_sym_tab && sym_tab_val && sym_tab_val[si]) {
                  *slot = (uint64_t)bias + sym_tab_val[si] +
                          (uint64_t)rel.r_addend;
                  applied++;
                }
              }
            }
            for (size_t j = 0; j < nplt; j++) {
              Elf64_Rela rel;
              if (pread(fd, &rel, sizeof(rel), plt_off + j * sizeof(rel)) !=
                  sizeof(rel))
                break;
              reloc_slots[n_reloc_slots++] = rel.r_offset;
            }
            /* ordena para busca binaria no scan (insercao, n pequeno) */
            for (size_t a = 1; a < n_reloc_slots; a++) {
              uint64_t key = reloc_slots[a];
              size_t b = a;
              while (b > 0 && reloc_slots[b - 1] > key) {
                reloc_slots[b] = reloc_slots[b - 1];
                b--;
              }
              reloc_slots[b] = key;
            }
            if (getenv("ELFONMAC_FIXDBG"))
              fprintf(stderr, "[FIX] DT_RELA applied=%zu slots=%zu (plt=%zu)\n",
                      applied, n_reloc_slots, nplt);
          }
        }
      }
    }
    /* Large compiler frontends export tens of thousands of symbols.
     * Keep sym_tab_val in ELF index order for relocation processing. */
    if (n_sym_vas)
      qsort(sym_vas, n_sym_vas, sizeof(*sym_vas), eom_cmp_u64);
    if (getenv("ELFONMAC_FIXDBG"))
      fprintf(stderr, "[FIX] dynsym defined=%zu obj8=%zu objs=%zu nobits=%zu\n", n_sym_vas,
              n_obj8_vas, n_obj, n_nobits);
  }
  /* O patch do interprete esvaziou os intervalos executaveis (reset em
   * 982): recoloca os do executavel principal antes do scan, senao
   * arch_is_exec_addr() aceita qualquer valor e o scan corrompe qwords
   * de dados que apenas parecem enderecos de codigo. */
  if (has_interp && eh->e_shoff && eh->e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh->e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh->e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_flags & SHF_EXECINSTR)
        arch_add_exec_range(sh.sh_addr, sh.sh_size);
    }
  }
  /* Slots referenciados pelo codigo (adrp+ldr e adrp+add+ldr nas secoes
   * executaveis): evidencia de uso real como ponteiro, sem depender de
   * heuristicas de valor. */
  uint64_t *ref_slots = NULL;
  size_t n_ref_slots = 0, cap_ref_slots = 0;
  /* Regioes de dados acessadas por cargas estreitas indexadas (ldrh/ldrsh/
   * ldrsw). Tabelas de saltos guardam deslocamentos de 16/32 bits, nao
   * ponteiros: um qword com duas entradas pode parecer um endereco da
   * imagem e ser biasado por engano. */
  uint64_t *narrow_tables = NULL;
  size_t n_narrow_tables = 0, cap_narrow_tables = 0;
  size_t narrow_skipped = 0;
#define EOM_NARROW_INDEXED(ins)                                      \
  ((((ins) & 0xFFE00C00u) == 0x38600800u) /* ldrb  reg */            \
   || (((ins) & 0xFFE00000u) == 0x78600000u) /* ldrh  reg */         \
   || (((ins) & 0xFFE00000u) == 0x78A00000u) /* ldrsh reg */         \
   || (((ins) & 0xFFE00000u) == 0xB8A00000u)) /* ldrsw reg */
  if (has_interp && eh->e_shoff && eh->e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh->e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh->e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (!(sh.sh_flags & SHF_EXECINSTR) || sh.sh_size < 8)
        continue;
      const uint32_t *code =
          (const uint32_t *)((uint8_t *)base + (sh.sh_addr - lo));
      size_t nins = sh.sh_size / 4;
      for (size_t k = 0; k + 1 < nins; k++) {
        uint32_t ins = code[k];
        if ((ins & 0x9F000000u) != 0x90000000u)
          continue; /* nao ADRP */
        uint64_t va = sh.sh_addr + k * 4;
        int64_t imm21 = (int64_t)(((ins >> 5) & 0x7FFFFu) << 2) |
                        ((ins >> 29) & 3u);
        if (imm21 & (1 << 20))
          imm21 -= (1 << 21);
        uint64_t page = (va & ~0xfffULL) + (uint64_t)(imm21 * 4096);
        unsigned rd = ins & 31;
        for (size_t j = k + 1; j < nins && j <= k + 6; j++) {
          uint32_t n2 = code[j];
          uint64_t slot = 0;
          int have = 0;
          if (EOM_NARROW_INDEXED(n2) && ((n2 >> 5) & 31) == rd && j == k + 1) {
            int has_br = 0;
            for (size_t z = j + 1; z < nins && z <= j + 4; z++)
              if ((code[z] & 0xFFFFFC1Fu) == 0xD61F0000u) {
                has_br = 1;
                break;
              }
            size_t span = has_br ? eom_jump_table_span(code, k, n2) : 0;
            if (span)
              eom_note_narrow(&narrow_tables, &n_narrow_tables,
                              &cap_narrow_tables, page, span);
          }
          if ((n2 & 0xFFC00000u) == 0xF9400000u && ((n2 >> 5) & 31) == rd) {
            slot = page + (uint64_t)((n2 >> 10) & 0xFFF) * 8; /* ldr direto */
            have = 1;
          } else if ((n2 & 0xFF800000u) == 0x91000000u &&
                     ((n2 >> 5) & 31) == rd) {
            unsigned rd2 = n2 & 31;
            uint64_t imm12 = (n2 >> 10) & 0xFFF;
            if ((n2 >> 22) & 1)
              imm12 <<= 12;
            uint64_t tgt = page + imm12;
            for (size_t m = j + 1; m < nins && m <= j + 6; m++) {
              uint32_t n3 = code[m];
              if (EOM_NARROW_INDEXED(n3) && ((n3 >> 5) & 31) == rd2 &&
                  ((n3 >> 30) != 0 || (j == k + 1 && m == j + 1))) {
                /* So trate como tabela de saltos se o valor lido virar
                 * alvo de um salto indireto logo em seguida (idioma
                 * adr/add sbfm/br). */
                int has_br = 0;
                for (size_t z = m + 1; z < nins && z <= m + 4; z++)
                  if ((code[z] & 0xFFFFFC1Fu) == 0xD61F0000u) {
                    has_br = 1;
                    break;
                  }
                size_t span =
                    has_br ? eom_jump_table_span(code, k, n3) : 0;
                if (span)
                  eom_note_narrow(&narrow_tables, &n_narrow_tables,
                                  &cap_narrow_tables, tgt, span);
                if (span && getenv("ELFONMAC_FIXDBG"))
                  fprintf(stderr,
                          "[FIX] narrow-mark base=%#llx span=%#zx code=%#llx\n",
                          (unsigned long long)tgt, span,
                          (unsigned long long)va);
              }
              if ((n3 & 0xFFC00000u) == 0xF9400000u &&
                  ((n3 >> 5) & 31) == rd2) {
                slot = tgt + (uint64_t)((n3 >> 10) & 0xFFF) * 8;
                have = 1;
                break;
              }
            }
          }
          if (!have)
            continue;
          if (slot < vmin || slot >= vmax)
            continue;
          if (n_ref_slots == cap_ref_slots) {
            if (cap_ref_slots >= EOM_ELF_METADATA_MAX / sizeof(uint64_t)) break;
            size_t next = cap_ref_slots ? cap_ref_slots * 2 : 4096;
            uint64_t *grown = realloc(ref_slots, next * sizeof(uint64_t));
            if (!grown) break;
            ref_slots = grown;
            cap_ref_slots = next;
          }
          ref_slots[n_ref_slots++] = slot;
          break;
        }
      }
    }
    if (ref_slots && n_ref_slots > 1)
      qsort(ref_slots, n_ref_slots, sizeof(uint64_t), eom_cmp_u64);
    if (getenv("ELFONMAC_FIXDBG"))
      fprintf(stderr, "[FIX] referenced slots=%zu\n", n_ref_slots);
  }
  /* ET_EXEC nao e relocalizavel pelo ld.so: com bias forcado (macOS exige
   * enderecos altos), corrigimos os ponteiros absolutos. Secoes que o
   * proprio ld.so interpreta como vaddrs (.dynamic, tabelas dyn) ficam
   * intactas. Para ET_DYN com interprete, o ld.so faz tudo. */
  /* O scan so faz sentido para ET_EXEC: binarios ET_DYN sao relocados
   * pelo proprio ld.so (inclusive quando ele e o programa principal,
   * caso em que varrer .dynamic corromperia os d_tag). ET_EXEC nao tem
   * relocacoes RELATIVE para os ponteiros absolutos, entao o scan e a
   * unica correcao possivel (com ou sem interprete). */
  int do_fixup = (eh->e_type == ET_EXEC &&
                  !getenv("EOM_NO_ETEXEC_FIXUP"));
  if (do_fixup && eh->e_shoff && eh->e_shentsize == sizeof(Elf64_Shdr)) {
    /* intervalos executaveis (para nao tocar em dados que parecem
     * ponteiros quando ha interprete) */
    struct { uint64_t a, s; } exr[64];
    int nexr = 0;
    for (int i = 0; i < eh->e_shnum && nexr < 64; i++) {
      Elf64_Shdr xs;
      if (pread(fd, &xs, sizeof(xs), eh->e_shoff + i * sizeof(xs)) != sizeof(xs))
        continue;
      if (xs.sh_flags & SHF_EXECINSTR) {
        exr[nexr].a = xs.sh_addr;
        exr[nexr].s = xs.sh_size;
        nexr++;
      }
    }
    /* Intervalos gravaveis da imagem: alvos plausiveis de ponteiros
     * absolutos guardados em .data (tabelas de specs, vtables estaticas). */
    struct { uint64_t a, s; } wrr[8];
    int nwrr = 0;
    for (int i = 0; i < eh->e_phnum && nwrr < 8; i++) {
      Elf64_Phdr wp;
      if (pread(fd, &wp, sizeof(wp), eh->e_phoff + i * sizeof(wp)) != sizeof(wp))
        continue;
      if (wp.p_type == PT_LOAD && (wp.p_flags & PF_W)) {
        wrr[nwrr].a = wp.p_vaddr;
        wrr[nwrr].s = wp.p_memsz;
        nwrr++;
      }
    }
    for (int i = 0; i < eh->e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh->e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (!(sh.sh_flags & SHF_ALLOC) || (sh.sh_flags & SHF_EXECINSTR) ||
          sh.sh_size < 8)
        continue;
      /* so secoes de dados: nunca .interp/.dynamic/.hash/.dynsym... */
      char name[64] = {0};
      /* e_shstrndx pode vir como SHN_XINDEX (0xffff): o indice real
       * esta em sh_link da secao 0. */
      unsigned shstrndx = eh->e_shstrndx;
      if (shstrndx == 0xffff && eh->e_shnum > 0) {
        Elf64_Shdr s0;
        pread(fd, &s0, sizeof(s0), eh->e_shoff);
        shstrndx = s0.sh_link;
      }
      if (shstrndx < eh->e_shnum) {
        Elf64_Shdr strsh;
        pread(fd, &strsh, sizeof(strsh),
              eh->e_shoff + shstrndx * sizeof(strsh));
        pread(fd, name, sizeof(name) - 1, strsh.sh_offset + sh.sh_name);
      }
      int writable = (sh.sh_flags & SHF_WRITE) != 0;
      /* ld.so of the guest relocates the main image with l_addr = bias, so
       * R_AARCH64_RELATIVE writes bias + addend. Biasing the addend here
       * would apply the bias twice. */
      if (has_interp && !strcmp(name, ".rela.dyn"))
        continue;
      int is_data = writable || !strncmp(name, ".rodata", 7) ||
                    !strncmp(name, ".data.rel.ro", 12);
      if (!is_data)
        continue;
      if (has_interp &&
          (!strncmp(name, ".dynamic", 8) || !strncmp(name, ".dyn", 4) ||
           !strncmp(name, ".hash", 5) || !strncmp(name, ".gnu", 4) ||
           !strncmp(name, ".rel", 4) || !strncmp(name, ".eh_frame", 9)))
        continue;
      /* .got NAO e excluido: para ET_EXEC com bias forcado, slots GOT que
       * apontam para dados do proprio binario (sem relocacao) contem VAs
       * absolutos que so o nosso scan corrige; slots geridos pelo ld.so
       * via relocacoes sao sobrescritos depois, sem dano. */
      uint8_t *seg = (uint8_t *)base + (sh.sh_addr - lo);
      /* Coleta os qwords de .rodata que apontam para a imagem: sao os
       * candidatos a ponteiro absoluto nao rebaseado que a recuperacao
       * em runtime pode corrigir com mprotect temporario. */
      if (!writable && !strncmp(name, ".rodata", 7)) {
        static size_t cap;
        for (size_t off = 0; off + 8 <= sh.sh_size; off += 8) {
          uint64_t v;
          memcpy(&v, seg + off, 8);
          if (v < vmin || v >= vmax)
            continue;
          if (g_ro_ptr_count == cap) {
            size_t ncap = cap ? cap * 2 : 4096;
            eom_ro_ptr_t *np = realloc(g_ro_ptrs, ncap * sizeof(*np));
            if (!np)
              break;
            g_ro_ptrs = np;
            cap = ncap;
          }
          g_ro_ptrs[g_ro_ptr_count].value = v;
          g_ro_ptrs[g_ro_ptr_count].slot = (uintptr_t)(seg + off);
          g_ro_ptr_count++;
        }
      }
      size_t data_slots = sh.sh_size / sizeof(uint64_t);
      uint8_t *array_ptr_slots = NULL;
      if (has_interp && writable && !strcmp(name, ".data") &&
          ref_slots && n_ref_slots) {
        array_ptr_slots = calloc(data_slots, 1);
        if (array_ptr_slots) {
          /* Stripped ET_EXEC files can keep pointer tables in .data without
           * relocations or local symbols. Recognize repeated pointer fields
           * only when code references their table base and at least five
           * entries at a regular stride contain in-image addresses. */
          for (size_t start = 0; start < data_slots; start++) {
            uint64_t first = 0;
            memcpy(&first, seg + start * sizeof(uint64_t), sizeof(first));
            if (first < vmin || first >= vmax)
              continue;
            uint64_t slot_va = sh.sh_addr + start * sizeof(uint64_t);
            size_t lo_i = 0, hi_i = n_ref_slots;
            while (lo_i < hi_i) {
              size_t mid = (lo_i + hi_i) / 2;
              if (ref_slots[mid] + 0x20 < slot_va)
                lo_i = mid + 1;
              else
                hi_i = mid;
            }
            if (lo_i >= n_ref_slots || ref_slots[lo_i] > slot_va + 0x20)
              continue;
            for (size_t stride = 8; stride <= 0x100; stride += 8) {
              size_t count = 0;
              for (size_t j = start; j < data_slots; j += stride / 8) {
                uint64_t value = 0;
                memcpy(&value, seg + j * sizeof(uint64_t), sizeof(value));
                if (value < vmin || value >= vmax)
                  break;
                count++;
              }
              if (count >= 5)
                for (size_t j = start; j < data_slots; j += stride / 8) {
                  uint64_t value = 0;
                  memcpy(&value, seg + j * sizeof(uint64_t), sizeof(value));
                  if (value < vmin || value >= vmax)
                    break;
                  array_ptr_slots[j] = 1;
                }
              }
          }
        }
      }
      if (getenv("ELFONMAC_FIXDBG"))
        fprintf(stderr, "[FIX] secao %s @%llx size=%llu base=%p\n", name,
                (unsigned long long)sh.sh_addr, (unsigned long long)sh.sh_size,
                base);
      for (size_t off = 0; off + 8 <= sh.sh_size; off += 8) {
        uint64_t v;
        memcpy(&v, seg + off, 8);
        if (reloc_slots && n_reloc_slots) {
          uint64_t sva = sh.sh_addr + off;
          size_t lo_i = 0, hi_i = n_reloc_slots;
          while (lo_i < hi_i) {
            size_t mid = (lo_i + hi_i) / 2;
            if (reloc_slots[mid] < sva) lo_i = mid + 1; else hi_i = mid;
          }
          if (lo_i < n_reloc_slots && reloc_slots[lo_i] == sva)
            continue; /* ld.so (ou nos) ja tratou este slot */
        }
        if (v >= vmin && v < vmax) {
          int narrow = 0;
          for (size_t k = 0; k + 1 < n_narrow_tables; k += 2)
            if (sh.sh_addr + off >= narrow_tables[k] &&
                sh.sh_addr + off < narrow_tables[k + 1]) {
              narrow = 1;
              break;
            }
          if (narrow) {
            narrow_skipped++;
            if (getenv("ELFONMAC_FIXDBG"))
              fprintf(stderr, "[FIX] narrow-skip %s+%#llx %#llx\n", name, off,
                      (unsigned long long)v);
            continue; /* tabela lida em pedacos estreitos: nao e ponteiro */
          }
          /* Densidade de ponteiros na vizinhanca do slot: distingue uma
           * tabela de ponteiros de bytes empacotados que apenas parecem um
           * endereco. */
          int neighbor_ptr = 0, isolated = 0;
          if (!writable) {
            for (int q = -4; q <= 4; q++) {
              if (q == 0) continue;
              int64_t no = (int64_t)off + (int64_t)q * 8;
              if (no < 0 || (uint64_t)no + 8 > sh.sh_size) continue;
              uint64_t nv;
              memcpy(&nv, seg + no, 8);
              /* Slots anteriores ja foram biasados nesta varredura: aceite
               * os dois estados, senao a ultima entrada de um bloco de
               * ponteiros fica sem vizinhos e e pulada. */
              if ((nv >= vmin && nv < vmax) ||
                  (nv >= vmin + (uint64_t)bias &&
                   nv < vmax + (uint64_t)bias)) {
                neighbor_ptr = 1;
                break;
              }
            }
            isolated = !neighbor_ptr;
          }
          /* Packed, NUL-padded literals can numerically resemble a low
           * ET_EXEC address (for example the qword "GiB"). Isso vale
           * tambem quando ha vizinhos-ponteiro: so um alvo executavel
           * pode ser um ponteiro de verdade nesse caso (uma string como
           * "FLT\\0" aponta para .rodata e nao pode ser endereco de codigo). */
          /* Short strings in literal pools (including GCC constraints)
           * can look like aligned code pointers. Check for a continuing
           * string or a neighboring literal longer than a low address. */
          if (!writable && !strncmp(name, ".rodata", 7) && !(v >> 24) &&
              printable_bytes(seg + off, 3) &&
              ((off >= 4 && printable_bytes(seg + off - 4, 4)) ||
               (off >= 8 && printable_bytes(seg + off - 8, 4)) ||
               (off + 12 <= sh.sh_size && printable_bytes(seg + off + 8, 4))))
            continue;
          if ((!neighbor_ptr || (v & 3) || !arch_is_exec_addr(v)) && !writable &&
              !strncmp(name, ".rodata", 7)) {
            /* Se o valor aponta para uma string imprimivel valida, ele e um
             * ponteiro para string, nao um literal empacotado tipo "GiB". */
            int target_string = 0;
            /* A suffix in .dynstr is not evidence for a literal pointer. */
            if (v >= sh.sh_addr && v - sh.sh_addr < sh.sh_size) {
              const unsigned char *tp =
                  (const unsigned char *)((uint8_t *)base + (v - lo));
              int tn = 0;
              size_t left = sh.sh_size - (v - sh.sh_addr);
              while (tn < 48 && (size_t)tn < left && tp[tn] >= 0x20 && tp[tn] <= 0x7e)
                tn++;
              if (tn > 1 && tn < 48 && (size_t)tn < left && tp[tn] == 0)
                target_string = 1;
            }
            const unsigned char *bytes = (const unsigned char *)&v;
            size_t n = 0;
            while (n < sizeof(v) && bytes[n] >= 0x20 && bytes[n] <= 0x7e)
              n++;
            if (!target_string && n >= 2 && n < sizeof(v) && bytes[n] == 0) {
              size_t tail = n + 1;
              while (tail < sizeof(v) && bytes[tail] == 0)
                tail++;
              if (tail == sizeof(v))
                continue;
            }
          }
          /* Com interprete, so corrige ponteiros para codigo em secoes
           * genericas: valores em .rodata que apenas parecem enderecos
           * (strings, tabelas) ficariam corrompidos. Mas .data.rel.ro e
           * .got sao tabelas de ponteiros por construcao: ai biasamos
           * tambem ponteiros para dados (sem relocacao em ET_EXEC, o
           * ld.so nao os corrige). */
          if (has_interp) {
            int ptr_section =
                !strncmp(name, ".data.rel.ro", 12) || !strncmp(name, ".got", 4);
            /* Um alvo executavel desalinhado nunca e ponteiro de codigo:
             * instrucoes sao 4-alinhadas. Campos empacotados em tabelas de
             * .data.rel.ro (ex.: flags|len da tabela de diretivas do libcpp)
             * caem na faixa de .text e seriam biasados por engano. */
            if (ptr_section && arch_is_exec_addr(v) && (v & 3))
              continue;
            /* Descritor {nome, flags|len, handler}: o qword anterior aponta
             * para um identificador curto e os 16 bits baixos de v sao o
             * comprimento desse identificador. E um campo empacotado (ex.:
             * 0x1000004 para "else"), nao um ponteiro de codigo. */
            if (ptr_section && arch_is_exec_addr(v) && off >= 8) {
              uint64_t prev = 0;
              memcpy(&prev, seg + off - 8, 8);
              /* O slot do nome pode ja ter sido biasado nesta varredura. */
              if (prev >= vmin + (uint64_t)bias &&
                  prev < vmax + (uint64_t)bias)
                prev -= (uint64_t)bias;
              if (prev >= vmin && prev + 24 <= vmax) {
                const unsigned char *pn =
                    (const unsigned char *)((uint8_t *)base + (prev - lo));
                size_t pl = 0;
                while (pl < 24 && pn[pl] &&
                       ((pn[pl] >= 'a' && pn[pl] <= 'z') ||
                        (pn[pl] >= 'A' && pn[pl] <= 'Z') ||
                        (pn[pl] >= '0' && pn[pl] <= '9') || pn[pl] == '_'))
                  pl++;
                if (pl > 0 && pl < 24 && pn[pl] == 0 && (v & 0xffff) == pl)
                  continue;
              }
            }
            /* Ponteiro exato para simbolo definido, ou valor inicial de
             * um objeto global de 8 bytes (variavel ponteiro em .data):
             * so nesses casos biasamos em secoes gravaveis genericas. */
            int sym_ptr = array_ptr_slots && off / sizeof(uint64_t) < data_slots &&
                          array_ptr_slots[off / sizeof(uint64_t)];
            /* Simbolo definido exato identifica um ponteiro em qualquer
             * secao (inclusive .rodata com vtables/tabelas const). */
            int dyn_ptr = !ptr_section && n_sym_vas &&
                          bsearch(&v, sym_vas, n_sym_vas, sizeof(*sym_vas), eom_cmp_u64);
            if (dyn_ptr)
              sym_ptr = 1;
            if (writable && !ptr_section) {
              uint64_t slot_va = sh.sh_addr + off;
              if (!sym_ptr)
                for (size_t k = 0; k < n_obj8_vas; k++)
                  if (slot_va == obj8_vas[k]) { sym_ptr = 1; break; }
              if (!sym_ptr) {
                /* Campo ponteiro dentro de objeto global definido cujo
                 * alvo cai em .bss: padrao de variaveis ponteiro para
                 * objetos estaticos (ex.: contexto de diagnostico). */
                int in_obj = 0, in_bss = 0;
                for (size_t k = 0; k < n_obj; k++)
                  if (slot_va >= obj_va[k] &&
                      slot_va < obj_va[k] + obj_sz[k]) { in_obj = 1; break; }
                if (in_obj)
                  for (size_t k = 0; k < n_nobits; k++)
                    if (v >= nobits_va[k] && v < nobits_va[k] + nobits_sz[k]) {
                      in_bss = 1;
                      break;
                    }
                if (in_obj && in_bss)
                  sym_ptr = 1;
              }
            }
            /* A code reference identifies pointer slots in read-only tables
             * too (e.g. .rodata pointer arrays); use it for data and text
             * targets without scanning unrelated aligned constants. */
            if (!sym_ptr && ref_slots && n_ref_slots) {
              uint64_t slot_va = sh.sh_addr + off;
              size_t lo_i = 0, hi_i = n_ref_slots;
              while (lo_i < hi_i) {
                size_t mid = (lo_i + hi_i) / 2;
                if (ref_slots[mid] < slot_va) lo_i = mid + 1;
                else hi_i = mid;
              }
              if (lo_i < n_ref_slots && ref_slots[lo_i] == slot_va)
                sym_ptr = 1;
            }
            /* Legacy fallback: bias every in-image qword in .data. This can
             * corrupt integer state that merely resembles an image VA, so
             * keep it opt-in; symbol and instruction-referenced slots above
             * remain the default targeted fixups. */
            int data_all = getenv("EOM_SCAN_DATA_ALL") != NULL;
            /* Tabelas de ponteiros em .rodata (const com enderecos
             * absolutos, ex.: static_spec_functions): o alvo e 8-alinhado,
             * ao contrario das strings - literais empacotados ja foram
             * filtrados acima. */
            if (!sym_ptr && !writable && (v & 7) == 0)
              sym_ptr = 1;
            int code_ptr = arch_is_exec_addr(v) &&
                           (writable || ((v & 3) == 0 && neighbor_ptr));
            if (!ptr_section && !sym_ptr && !data_all && !code_ptr) {
              /* Ponteiro em secao gravavel para outro objeto gravavel da
               * imagem (.bss/.data: variavel global estatica nao
               * exportada). Inteiros raramente caem nesse intervalo. */
              int data_ptr = 0;
              {
                for (size_t k = 0; k < n_nobits && !data_ptr; k++)
                  if (v >= nobits_va[k] && v < nobits_va[k] + nobits_sz[k])
                    data_ptr = 1;
                for (int k = 0; k < nwrr && !data_ptr; k++)
                  if (v >= wrr[k].a && v < wrr[k].a + wrr[k].s)
                    data_ptr = 1;
              }
              /* Nome de spec/string: aponta para um identificador C curto em
               * .rodata (ex.: tabelas {nome, funcao}). Inteiros que caem
               * exatamente num inicio de string valida sao raros. */
              int str_ptr = 0;
              if (!data_ptr) {
                const unsigned char *sp =
                    (const unsigned char *)((uint8_t *)base + (v - lo));
                int n = 0;
                while (n < 32) {
                  unsigned char ch = sp[n];
                  if (!ch) break;
                  if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' ||
                        ch == '.'))
                    break;
                  n++;
                }
                if (n > 0 && n < 32 && sp[n] == 0)
                  str_ptr = 1;
              }
              if (!data_ptr && !str_ptr)
                continue;
            }
            /* Descritor de opcao de linha de comando (cl_option):
             * {neg_index=-1, bitfields|flag_var_offset|var_enum, var_type=0}.
             * O qword do meio e um campo u16 empacotado, nao um ponteiro,
             * mesmo com vizinhos-ponteiro da entrada seguinte da tabela. */
            if (!writable && arch_is_exec_addr(v) && off >= 8 &&
                off + 16 <= sh.sh_size) {
              uint64_t prev, next;
              memcpy(&prev, seg + off - 8, 8);
              memcpy(&next, seg + off + 8, 8);
              if (prev >= (uint64_t)bias &&
                  prev < (uint64_t)bias + vmax)
                prev -= (uint64_t)bias;
              if ((prev & 0xffffffffu) == 0xffffffffu && next < 0x100 &&
                  (v >> 32) == 0 && (v & 0xffff) < 0x400)
                continue;
            }
            /* Um valor de .text isolado em .rodata (sem vizinhos que sejam
             * ponteiros da imagem) e tipicamente um campo empacotado, nao um
             * ponteiro de codigo. */
            /* Sparse descriptors can hold a single BSS pointer and a
             * length. Rebase before callees derive independent end pointers. */
            if (isolated && !(v & 7)) {
              for (size_t k = 0; k < n_nobits; k++)
                if (v >= nobits_va[k] && v - nobits_va[k] < nobits_sz[k]) {
                  isolated = 0;
                  break;
                }
            }
            if (!writable && (isolated || arch_is_exec_addr(v)) &&
                !code_ptr && !dyn_ptr)
              continue;
          }
          v += (uint64_t)bias;
          if (getenv("ELFONMAC_FIXDBG"))
            fprintf(stderr, "[FIX] bias %s+%#llx %#llx base=%p\n", name,
                    (unsigned long long)off,
                    (unsigned long long)(v - (uint64_t)bias), base);
          memcpy(seg + off, &v, 8);
          fixed_up++;
        }
      }
      free(array_ptr_slots);
    }
    if (getenv("ELFONMAC_FIXDBG"))
      fprintf(stderr, "[FIX] narrow tables=%zu skipped=%zu base=%p bias=%#llx\n",
              n_narrow_tables / 2, narrow_skipped, base,
              (unsigned long long)bias);
  } else if (do_fixup) {
    for (int i = 0; i < eh->e_phnum; i++) {
      Elf64_Phdr ph;
      pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph));
      if (ph.p_type != PT_LOAD || (ph.p_flags & PF_X))
        continue;
      uint8_t *seg = (uint8_t *)base + (ph.p_vaddr - lo);
      for (size_t off = 0; off + 8 <= ph.p_memsz; off += 8) {
        uint64_t v;
        memcpy(&v, seg + off, 8);
        if (v >= vmin && v < vmax) {
          if (has_interp && !arch_is_exec_addr(v))
            continue;
          v += (uint64_t)bias;
          memcpy(seg + off, &v, 8);
          fixed_up++;
        }
      }
    }
  }
  free(sym_vas);
  free(obj8_vas);
  free(obj_va);
  free(obj_sz);
  free(sym_tab_val);
  free(reloc_slots);
  free(narrow_tables);
  free(ref_slots);
  return fixed_up;
}

/* Debug dump of the fixup candidates (ELFONMAC_DEBUG/FIXADDR). */
void eom_fixup_report(uint8_t *base, uint64_t lo, uint64_t vmin, uint64_t vmax) {
  if (getenv("ELFONMAC_DEBUG")) {
    size_t near = 0;
    for (size_t i = 0; i < g_ro_ptr_count; i++)
      if (g_ro_ptrs[i].value >= 0x1f00000 && g_ro_ptrs[i].value < 0x1f60000)
        near++;
    fprintf(stderr, "[FIX] candidatos .rodata=%zu (~0x1fxxxxx=%zu)\n",
            g_ro_ptr_count, near);
    if (vmin <= 0x2422fe0 && 0x2422fe0 < vmax) {
      uintptr_t want_slot = (uintptr_t)((uint8_t *)base + (0x2422fe0 - lo));
      uint64_t mem = 0;
      memcpy(&mem, (void *)want_slot, sizeof(mem));
      long found = -1;
      for (size_t i = 0; i < g_ro_ptr_count; i++)
        if (g_ro_ptrs[i].slot == want_slot) { found = (long)i; break; }
      fprintf(stderr, "[FIX] slot-0x2422fe0 host=%p mem=%#llx cand=%ld",
              (void *)want_slot, (unsigned long long)mem, found);
      if (found >= 0)
        fprintf(stderr, " candval=%#llx",
                (unsigned long long)g_ro_ptrs[found].value);
      fputc('\n', stderr);
    }
  }
  {
    const char *fa = getenv("ELFONMAC_FIXADDR");
    if (fa) {
      uint64_t a = strtoull(fa, NULL, 0);
      uint64_t *slot = (uint64_t *)((uint8_t *)base + (a - lo));
      fprintf(stderr, "[FIXADDR] slot %#llx = %#llx (base=%p lo=%#llx)\n",
              (unsigned long long)a, (unsigned long long)*slot, base,
              (unsigned long long)lo);
    }
  }

}
