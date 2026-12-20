/* In-place x18 eliminator for AArch64 guest images (Darwin arm64 host).
 *
 * Darwin reserves x18 as the platform register and restores it from the
 * thread's platform state on some exception returns, so Linux guest code that
 * keeps a live value in x18 is silently corrupted. This pass renames x18 to a
 * register that is provably dead across its uses inside each function:
 *
 *  - function regions are recovered by recursive traversal from entry points
 *    (ELF entry, dynsym functions, function pointers stored in data);
 *  - liveness is computed over each region's CFG;
 *  - a substitute must not be read or written inside the x18 span, must be
 *    dead at the span start, and (when callee-saved) must be saved/restored by
 *    the function itself; caller-saved substitutes are only allowed when no
 *    call can clobber them;
 *  - every patched word is verified by re-disassembling: mnemonic and operand
 *    text must match with only the x18/w18 tokens replaced.
 *
 * Regions containing unfollowed indirect branches are skipped: the traversal
 * cannot prove the register footprint there. */
#define _DARWIN_C_SOURCE
#include "x18_rewrite.h"

#include <capstone/capstone.h>
#include <libkern/OSCacheControl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <fcntl.h>
#include <sys/stat.h>

#define REG_NONE 0xff

enum { K_NORMAL, K_COND, K_BRANCH, K_CALL, K_RET, K_INDIRECT };

typedef struct {
  uint32_t word;
  uint32_t reads, writes; /* GPR bitmask, bit r = xN/wN */
  uint8_t size, kind;
  uint8_t rw_kind;       /* 0 none, 1 store, 2 load */
  uint8_t op0, op1;       /* GPR operands of ld/st instructions */
  int64_t target;        /* branch/call target, -1 when not a direct branch */
} insn_t;

typedef struct {
  uint32_t magic;
  insn_t *ins;
  uint64_t text_va;
  size_t count;
  uint32_t *stamp;     /* per-instruction traversal generation */
  uint32_t *live_in, *live_out;
  uint32_t *region;    /* current region, instruction indices */
  size_t nregion;
  uint8_t *decoded;    /* lazily disassembled instructions */
  const uint8_t *code; /* guest text bytes */
  csh cap;
} rewriter_t;

static int gpr_of(csh h, unsigned reg);
static uint32_t gpr_mask(csh h, const uint16_t *regs, uint8_t n);

/* A64 instructions are fixed 4 bytes, so each one decodes independently and
 * can be decoded lazily only when a traversal visits it. */
static insn_t *get_insn(rewriter_t *rw, uint32_t i) {
  if (!rw->decoded[i]) {
    insn_t d;
    memset(&d, 0, sizeof(d));
    d.target = -1;
    d.op0 = d.op1 = REG_NONE;
    cs_insn *insn = cs_malloc(rw->cap);
    const uint8_t *p = rw->code + (size_t)i * 4;
    size_t left = 4;
    uint64_t addr = rw->text_va + (uint64_t)i * 4;
    if (insn && cs_disasm_iter(rw->cap, &p, &left, &addr, insn)) {
      cs_regs rr, ww;
      uint8_t nr = 0, nw = 0;
      memcpy(&d.word, insn->bytes, 4);
      d.size = (uint8_t)insn->size;
      cs_regs_access(rw->cap, insn, rr, &nr, ww, &nw);
      d.reads = gpr_mask(rw->cap, rr, nr);
      d.writes = gpr_mask(rw->cap, ww, nw);
      d.kind = K_NORMAL;
      if (insn->id != 0) {
        if (cs_insn_group(rw->cap, insn, CS_GRP_RET))
          d.kind = K_RET;
        else if (cs_insn_group(rw->cap, insn, CS_GRP_CALL))
          d.kind = K_CALL;
        else if (cs_insn_group(rw->cap, insn, CS_GRP_JUMP)) {
          const char *mn = insn->mnemonic;
          int cond = (mn[0] == 'b' && mn[1] == '.') || !strcmp(mn, "cbz") ||
                     !strcmp(mn, "cbnz") || !strcmp(mn, "tbz") ||
                     !strcmp(mn, "tbnz");
          if (cond)
            d.kind = K_COND;
          else if (insn->detail->arm64.op_count &&
                   insn->detail->arm64.operands[0].type == ARM64_OP_IMM)
            d.kind = K_BRANCH;
          else
            d.kind = K_INDIRECT;
        }
        if (!strncmp(insn->mnemonic, "st", 2))
          d.rw_kind = 1;
        else if (!strncmp(insn->mnemonic, "ld", 2))
          d.rw_kind = 2;
        if (d.rw_kind && insn->detail->arm64.op_count > 0 &&
            insn->detail->arm64.operands[0].type == ARM64_OP_REG) {
          int g = gpr_of(rw->cap, insn->detail->arm64.operands[0].reg);
          if (g >= 0)
            d.op0 = (uint8_t)g;
        }
        if (d.rw_kind && insn->detail->arm64.op_count > 1 &&
            insn->detail->arm64.operands[1].type == ARM64_OP_REG &&
            (!strcmp(insn->mnemonic, "stp") || !strcmp(insn->mnemonic, "ldp"))) {
          int g = gpr_of(rw->cap, insn->detail->arm64.operands[1].reg);
          if (g >= 0)
            d.op1 = (uint8_t)g;
        }
        if ((d.kind == K_CALL || d.kind == K_BRANCH) &&
            insn->detail->arm64.op_count &&
            insn->detail->arm64.operands[0].type == ARM64_OP_IMM)
          d.target = (int64_t)insn->detail->arm64.operands[0].imm;
        else if (d.kind == K_COND) {
          unsigned nops = insn->detail->arm64.op_count;
          if (nops && insn->detail->arm64.operands[nops - 1].type == ARM64_OP_IMM)
            d.target = (int64_t)insn->detail->arm64.operands[nops - 1].imm;
        }
      }
    } else {
      d.size = 4;
    }
    if (insn) cs_free(insn, 1);
    rw->ins[i] = d;
    rw->decoded[i] = 1;
  }
  return &rw->ins[i];
}

static int gpr_of(csh h, unsigned reg) {
  const char *nm = cs_reg_name(h, reg);
  if (!nm)
    return -1;
  /* Darwin/libsystem names x29/x30 fp/lr; treat them as ordinary GPRs. */
  if (!strcmp(nm, "fp"))
    return 29;
  if (!strcmp(nm, "lr"))
    return 30;
  if (nm[0] != 'x' && nm[0] != 'w')
    return -1;
  char *end = NULL;
  long v = strtol(nm + 1, &end, 10);
  if (!end || *end || v < 0 || v > 30)
    return -1;
  return (int)v;
}

static uint32_t gpr_mask(csh h, const uint16_t *regs, uint8_t n) {
  uint32_t mask = 0;
  for (uint8_t i = 0; i < n; i++) {
    int r = gpr_of(h, regs[i]);
    if (r >= 0)
      mask |= 1u << r;
  }
  return mask;
}

static int64_t branch_target(insn_t *d, uint64_t a) {
  (void)a;
  return d->target;
}

/* Traverse from @seed, filling r->region. Returns the region size. */
static size_t traverse(rewriter_t *rw, uint32_t generation, uint64_t seed,
                       uint64_t *new_seeds, size_t *n_new, size_t max_new) {
  uint64_t end = rw->text_va + (uint64_t)rw->count * 4;
  size_t n = 0;
  if (seed < rw->text_va || seed >= end || (seed & 3))
    return 0;
  uint32_t idx = (uint32_t)((seed - rw->text_va) / 4);
  uint32_t stack_cap = 4096, sp = 0;
  uint32_t *stack = malloc(stack_cap * sizeof(*stack));
  if (!stack)
    return 0;
  stack[sp++] = idx;
  while (sp) {
    uint32_t i = stack[--sp];
    for (;;) {
      if (i >= rw->count || rw->stamp[i] == generation)
        break;
      rw->stamp[i] = generation;
      rw->region[n++] = i;
      insn_t *d = get_insn(rw, i);
      uint64_t a = rw->text_va + (uint64_t)i * 4;
      uint32_t next = i + (d->size ? d->size / 4 : 1);
      if (d->kind == K_RET || d->kind == K_INDIRECT)
        break;
      if (d->kind == K_CALL) {
        int64_t tgt = branch_target(d, a);
        if (tgt >= (int64_t)rw->text_va && (uint64_t)tgt < end && ((uint64_t)tgt & 3) == 0 &&
            *n_new < max_new)
          new_seeds[(*n_new)++] = (uint64_t)tgt;
        i = next;
        continue;
      }
      if (d->kind == K_COND || d->kind == K_BRANCH) {
        int64_t tgt = branch_target(d, a);
        if (tgt >= (int64_t)rw->text_va && (uint64_t)tgt < end && ((uint64_t)tgt & 3) == 0) {
          uint32_t ti = (uint32_t)(((uint64_t)tgt - rw->text_va) / 4);
          if (rw->stamp[ti] != generation) {
            if (sp == stack_cap) {
              stack_cap *= 2;
              uint32_t *ns = realloc(stack, stack_cap * sizeof(*ns));
              if (!ns) { i = rw->count; break; }
              stack = ns;
            }
            stack[sp++] = ti;
          }
        }
        if (d->kind == K_BRANCH)
          break;
        i = next;
        continue;
      }
      i = next;
    }
  }
  free(stack);
  return n;
}

static int cmp_u32(const void *a, const void *b) {
  uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
  return x < y ? -1 : x > y;
}

static void liveness(rewriter_t *rw) {
  /* Iterate to a fixpoint over the region (sorted by address). */
  int changed = 1;
  while (changed) {
    changed = 0;
    for (size_t k = rw->nregion; k-- > 0;) {
      uint32_t i = rw->region[k];
      insn_t *d = &rw->ins[i];
      uint32_t out = 0;
      uint64_t a = rw->text_va + (uint64_t)i * 4;
      uint32_t next = i + (d->size ? d->size / 4 : 1);
      if (d->kind == K_NORMAL || d->kind == K_CALL || d->kind == K_COND) {
        if (next < rw->count)
          out |= rw->live_in[next];
      }
      if (d->kind == K_COND || d->kind == K_BRANCH) {
        int64_t tgt = branch_target(d, a);
        if (tgt >= (int64_t)rw->text_va &&
            (uint64_t)tgt < rw->text_va + (uint64_t)rw->count * 4) {
          uint32_t ti = (uint32_t)(((uint64_t)tgt - rw->text_va) / 4);
          out |= rw->live_in[ti];
        }
      }
      uint32_t in = (out & ~d->writes) | d->reads;
      if (rw->live_out[i] != out || rw->live_in[i] != in) {
        rw->live_out[i] = out;
        rw->live_in[i] = in;
        changed = 1;
      }
    }
  }
}

static int is_ident(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
         (c >= 'A' && c <= 'Z') || c == '_';
}

static unsigned count_x18_tokens(const char *s) {
  unsigned n = 0;
  for (const char *p = s; p[0]; p++) {
    if ((p[0] == 'x' || p[0] == 'w') && p[1] == '1' && p[2] == '8' &&
        !(p > s && is_ident(p[-1])) && !is_ident(p[3]))
      n++;
  }
  return n;
}

static void replace_x18_tokens(const char *in, char *out, size_t cap,
                               unsigned new_reg) {
  size_t o = 0;
  for (const char *p = in; *p && o + 8 < cap; p++) {
    if ((p[0] == 'x' || p[0] == 'w') && p[1] == '1' && p[2] == '8' &&
        !(p > in && is_ident(p[-1])) && !is_ident(p[3])) {
      o += (size_t)snprintf(out + o, cap - o, "%c%u", p[0], new_reg);
      p += 2;
    } else {
      out[o++] = *p;
    }
  }
  out[o] = 0;
}

static const unsigned char FIELDS[][2] = {{0, 5}, {5, 5}, {10, 5}, {12, 5}, {16, 5}};
#define NFIELDS (sizeof(FIELDS) / sizeof(FIELDS[0]))

/* Try to rewrite one instruction so that only x18/w18 becomes x/w@new_reg.
 * Returns 1 and stores the new word on success. */
static int patch_word(csh h, uint32_t word, unsigned new_reg, uint32_t *out) {
  cs_insn *o = NULL, *n = NULL;
  size_t no = cs_disasm(h, (const uint8_t *)&word, 4, 0, 1, &o);
  if (no != 1) {
    if (o) cs_free(o, no);
    return 0;
  }
  unsigned n18 = count_x18_tokens(o[0].op_str);
  if (!n18 || n18 > 2) {
    cs_free(o, no);
    return 0;
  }
  char expected[256];
  replace_x18_tokens(o[0].op_str, expected, sizeof(expected), new_reg);
  int ok = 0;
  for (size_t f1 = 0; f1 < NFIELDS && !ok; f1++) {
    uint32_t w1 = (word & ~(0x1fu << FIELDS[f1][0])) |
                  ((new_reg & 0x1f) << FIELDS[f1][0]);
    uint32_t cands[64];
    unsigned nc = 0;
    cands[nc++] = w1;
    if (n18 == 2) {
      for (size_t f2 = 0; f2 < NFIELDS; f2++) {
        if (f2 == f1)
          continue;
        cands[nc++] = (w1 & ~(0x1fu << FIELDS[f2][0])) |
                      ((new_reg & 0x1f) << FIELDS[f2][0]);
      }
    }
    for (unsigned c = 0; c < nc && !ok; c++) {
      size_t nn = cs_disasm(h, (const uint8_t *)&cands[c], 4, 0, 1, &n);
      if (nn == 1 && !strcmp(n[0].mnemonic, o[0].mnemonic) &&
          !strcmp(n[0].op_str, expected)) {
        *out = cands[c];
        ok = 1;
      }
      if (n && nn) cs_free(n, nn);
      n = NULL;
    }
  }
  cs_free(o, no);
  return ok;
}

static int saved_registers(rewriter_t *rw, uint32_t *stored, uint32_t *loaded) {
  *stored = *loaded = 0;
  for (size_t k = 0; k < rw->nregion; k++) {
    insn_t *d = get_insn(rw, rw->region[k]);
    uint32_t op0 = d->op0 < 31 ? 1u << d->op0 : 0;
    uint32_t op1 = d->op1 < 31 ? 1u << d->op1 : 0;
    if (d->rw_kind == 1)
      *stored |= op0 | op1;
    else if (d->rw_kind == 2)
      *loaded |= op0 | op1;
  }
  return (int)(*stored & *loaded);
}

#define X18_CACHE_MAGIC 0x314338314f4d4555ULL /* "EOMX18C1" */
typedef struct {
  uint64_t addr;
  uint32_t old_word, new_word;
} x18_cache_ent;

static uint64_t hash_image(const uint8_t *p, size_t n) {
  uint64_t h = 0xcbf29ce484222325ULL;
  for (size_t i = 0; i < n; i++) {
    h ^= p[i];
    h *= 0x100000001b3ULL;
  }
  return h;
}

static const char *cache_dir(void) {
  /* Fixed by default: parent and exec'd children can have different TMPDIR
   * values (the guest environment may not carry it), and a per-process path
   * turned every child into a full re-analysis. */
  const char *d = getenv("EOM_X18_CACHE_DIR");
  return d && *d ? d : "/tmp";
}

typedef struct {
  uint64_t magic;
  uint32_t version, count;
} x18_cache_hdr;

/* Apply a cached patch list to the image. Every entry is validated against
 * the current instruction word, so a stale or foreign cache can never patch
 * the wrong code. Returns the number of applied patches, or -1 on a miss. */
static int cache_apply(uint64_t key, uint8_t *text_host, uint64_t text_va,
                       size_t text_count) {
  char path[512];
  if (snprintf(path, sizeof(path), "%s/eom-x18-%016llx.cache", cache_dir(),
               (unsigned long long)key) >= (int)sizeof(path))
    return -1;
  int fd = open(path, O_RDONLY | O_NOFOLLOW);
  if (fd < 0)
    return -1;
  struct stat st;
  x18_cache_hdr hdr;
  int applied = -1;
  if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
      st.st_size >= (off_t)sizeof(hdr) &&
      pread(fd, &hdr, sizeof(hdr), 0) == (ssize_t)sizeof(hdr) &&
      hdr.magic == X18_CACHE_MAGIC && hdr.version == 1 &&
      hdr.count <= text_count &&
      st.st_size == (off_t)(sizeof(hdr) + (size_t)hdr.count * sizeof(x18_cache_ent))) {
    x18_cache_ent *ents = malloc((size_t)hdr.count * sizeof(*ents));
    if (ents &&
        pread(fd, ents, (size_t)hdr.count * sizeof(*ents), sizeof(hdr)) ==
            (ssize_t)((size_t)hdr.count * sizeof(*ents))) {
      int ok = 1;
      for (uint32_t i = 0; i < hdr.count; i++) {
        if (ents[i].addr < text_va ||
            ents[i].addr + 4 > text_va + text_count * 4 ||
            (ents[i].addr & 3) ||
            memcmp(text_host + (ents[i].addr - text_va), &ents[i].old_word,
                   sizeof(uint32_t))) {
          ok = 0;
          break;
        }
      }
      if (ok) {
        for (uint32_t i = 0; i < hdr.count; i++)
          memcpy(text_host + (ents[i].addr - text_va), &ents[i].new_word,
                 sizeof(uint32_t));
        applied = (int)hdr.count;
      }
    }
    free(ents);
  }
  close(fd);
  return applied;
}

static void cache_store(uint64_t key, const x18_cache_ent *ents, size_t count) {
  char path[512], tmpl[512];
  if (snprintf(path, sizeof(path), "%s/eom-x18-%016llx.cache", cache_dir(),
               (unsigned long long)key) >= (int)sizeof(path) ||
      snprintf(tmpl, sizeof(tmpl), "%s/eom-x18-XXXXXX", cache_dir()) >=
          (int)sizeof(tmpl))
    return;
  int fd = mkstemp(tmpl);
  if (fd < 0)
    return;
  x18_cache_hdr hdr = {X18_CACHE_MAGIC, 1, (uint32_t)count};
  int ok = write(fd, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr) &&
           (!count || write(fd, ents, count * sizeof(*ents)) ==
                            (ssize_t)(count * sizeof(*ents)));
  if (ok && rename(tmpl, path) == 0) {
    close(fd);
    return;
  }
  close(fd);
  unlink(tmpl);
}

typedef struct {
  dev_t dev;
  ino_t ino;
  uint8_t *buf;
  uint64_t lo, hi;
  int valid;
} rewritten_image;
static rewritten_image image_cache[4];

int eom_x18_rewrite_mapping(int fd, const Elf64_Ehdr *eh, uint8_t *mapped,
                           uint64_t file_off, size_t len) {
  if (!fd || !eh || !mapped || !len || eh->e_machine != EM_AARCH64 ||
      eh->e_ident[EI_CLASS] != ELFCLASS64)
    return -1;
  struct stat st;
  if (fstat(fd, &st) != 0)
    return -1;
  rewritten_image *slot = NULL, *victim = &image_cache[0];
  for (int i = 0; i < 4; i++) {
    rewritten_image *c = &image_cache[i];
    if (c->valid && c->dev == st.st_dev && c->ino == st.st_ino) {
      slot = c;
      break;
    }
    if (!c->valid)
      victim = c;
  }
  if (!slot) {
    Elf64_Phdr *ph = calloc(eh->e_phnum, sizeof(*ph));
    if (!ph)
      return -1;
    if (pread(fd, ph, (size_t)eh->e_phnum * sizeof(*ph), (off_t)eh->e_phoff) !=
        (ssize_t)((size_t)eh->e_phnum * sizeof(*ph))) {
      free(ph);
      return -1;
    }
    uint64_t lo = UINT64_MAX, hi = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
      if (ph[i].p_type != PT_LOAD || !ph[i].p_memsz)
        continue;
      if (ph[i].p_vaddr < lo)
        lo = ph[i].p_vaddr;
      if (ph[i].p_vaddr + ph[i].p_memsz > hi)
        hi = ph[i].p_vaddr + ph[i].p_memsz;
    }
    if (lo == UINT64_MAX || hi <= lo || hi - lo > (128ULL << 20)) {
      free(ph);
      return -1;
    }
    uint8_t *buf = calloc(1, (size_t)(hi - lo));
    if (!buf) {
      free(ph);
      return -1;
    }
    int ok = 1;
    for (int i = 0; i < eh->e_phnum && ok; i++) {
      if (ph[i].p_type != PT_LOAD || !ph[i].p_filesz)
        continue;
      if (pread(fd, buf + (ph[i].p_vaddr - lo), ph[i].p_filesz,
                (off_t)ph[i].p_offset) != (ssize_t)ph[i].p_filesz)
        ok = 0;
    }
    if (!ok) {
      free(ph);
      free(buf);
      return -1;
    }
    (void)eom_x18_rewrite_image(fd, eh, buf, lo, hi);
    free(victim->buf);
    *victim = (rewritten_image){st.st_dev, st.st_ino, buf, lo, hi, 1};
    slot = victim;
    free(ph);
  }
  Elf64_Phdr *ph = calloc(eh->e_phnum, sizeof(*ph));
  if (!ph)
    return -1;
  if (pread(fd, ph, (size_t)eh->e_phnum * sizeof(*ph), (off_t)eh->e_phoff) !=
      (ssize_t)((size_t)eh->e_phnum * sizeof(*ph))) {
    free(ph);
    return -1;
  }
  int patched = 0;
  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type != PT_LOAD)
      continue;
    if (file_off < ph[i].p_offset || file_off >= ph[i].p_offset + ph[i].p_filesz)
      continue;
    uint64_t v = ph[i].p_vaddr + (file_off - ph[i].p_offset);
    if (v < slot->lo)
      break;
    size_t n = len;
    if (v + n > slot->hi)
      n = (size_t)(slot->hi - v);
    /* Snapshot of the untouched file bytes: words the JIT already patched
     * (svc -> trampoline branch) must not be overwritten with file content. */
    uint8_t *orig = malloc(n);
    if (!orig)
      break;
    if (pread(fd, orig, n, (off_t)file_off) != (ssize_t)n) {
      free(orig);
      break;
    }
    for (size_t k = 0; k + 4 <= n; k += 4) {
      uint32_t want, have, was;
      memcpy(&want, slot->buf + (v - slot->lo) + k, 4);
      memcpy(&have, mapped + k, 4);
      memcpy(&was, orig + k, 4);
      if (want == was || have != was)
        continue;
      memcpy(mapped + k, &want, 4);
      patched++;
    }
    free(orig);
    break;
  }
  free(ph);
  return patched;
}

int eom_x18_rewrite_image(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                         uint64_t lo, uint64_t hi) {
  if (!eh->e_shoff || eh->e_shentsize != sizeof(Elf64_Shdr) || !eh->e_shnum)
    return -1;
  Elf64_Shdr *sh = calloc(eh->e_shnum, sizeof(*sh));
  if (!sh)
    return -1;
  if (pread(fd, sh, (size_t)eh->e_shnum * sizeof(*sh), (off_t)eh->e_shoff) !=
      (ssize_t)((size_t)eh->e_shnum * sizeof(*sh))) {
    free(sh);
    return -1;
  }
  const Elf64_Shdr *text = NULL;
  for (int i = 0; i < eh->e_shnum; i++)
    if ((sh[i].sh_flags & SHF_EXECINSTR) && sh[i].sh_type == SHT_PROGBITS &&
        sh[i].sh_size >= 16 &&
        (!text || sh[i].sh_size > text->sh_size))
      text = &sh[i];
  if (!text || text->sh_addr < lo || text->sh_addr + text->sh_size > hi) {
    free(sh);
    return -1;
  }
  rewriter_t rw;
  memset(&rw, 0, sizeof(rw));
  rw.magic = 0x58313852u; /* X18R */
  rw.text_va = text->sh_addr;
  rw.count = text->sh_size / 4;
  rw.ins = calloc(rw.count, sizeof(*rw.ins));
  rw.stamp = calloc(rw.count, sizeof(*rw.stamp));
  rw.live_in = calloc(rw.count, sizeof(*rw.live_in));
  rw.live_out = calloc(rw.count, sizeof(*rw.live_out));
  rw.region = calloc(rw.count, sizeof(*rw.region));
  if (!rw.ins || !rw.stamp || !rw.live_in || !rw.live_out || !rw.region) {
    free(sh);
    return -1;
  }

  uint8_t *text_host = base + (text->sh_addr - lo);
  struct timespec t0, t1, t2, t3;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  /* Patch-list cache keyed by the ELF file identity, not by the mapped
   * image: re-execs inherit trampoline bytes written into the image's
   * inter-section holes, which changed the image hash and forced a full
   * re-analysis every time. cache_apply validates every old instruction
   * word against the current image, so a stale key is still safe. */
  uint64_t cache_key;
  struct stat fst;
  if (fstat(fd, &fst) == 0) {
    cache_key = 0xcbf29ce484222325ULL;
    uint64_t id[5] = {(uint64_t)fst.st_dev, (uint64_t)fst.st_ino,
                     (uint64_t)fst.st_size, (uint64_t)fst.st_mtimespec.tv_sec,
                     (uint64_t)fst.st_mtimespec.tv_nsec};
    for (size_t k = 0; k < sizeof(id) / sizeof(id[0]); k++) {
      cache_key ^= id[k];
      cache_key *= 0x100000001b3ULL;
    }
  } else {
    cache_key = hash_image(base, (size_t)(hi - lo));
  }
  if (!getenv("EOM_X18_NO_CACHE")) {
    int cached = cache_apply(cache_key, text_host, text->sh_addr,
                             text->sh_size / 4);
    if (cached >= 0) {
      sys_icache_invalidate(text_host, text->sh_size);
      free(sh);
      return cached;
    }
  }
  csh h = 0;
  if (cs_open(CS_ARCH_ARM64, CS_MODE_ARM, &h) != CS_ERR_OK) {
    free(sh);
    return -1;
  }
  cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
  cs_option(h, CS_OPT_SKIPDATA, CS_OPT_ON);
  rw.code = text_host;
  rw.cap = h;
  rw.decoded = calloc(rw.count, 1);
  if (!rw.decoded) {
    cs_close(&h);
    free(sh);
    return -1;
  }

  clock_gettime(CLOCK_MONOTONIC, &t1);
  /* Seeds: ELF entry, dynsym functions, function pointers in data. */
  size_t seed_cap = 4096, nseeds = 0;
  uint64_t *seeds = malloc(seed_cap * sizeof(*seeds));
  uint8_t *is_seed = calloc(rw.count, 1);
  if (!seeds || !is_seed) {
    cs_close(&h);
    free(sh);
    return -1;
  }
#define ADD_SEED(v)                                                          \
  do {                                                                       \
    uint64_t sv = (v);                                                       \
    if (sv >= rw.text_va && sv < rw.text_va + (uint64_t)rw.count * 4 &&       \
        (sv & 3) == 0 && !is_seed[(sv - rw.text_va) / 4]) {                    \
      is_seed[(sv - rw.text_va) / 4] = 1;                                      \
      if (nseeds == seed_cap) {                                               \
        seed_cap *= 2;                                                       \
        uint64_t *ns = realloc(seeds, seed_cap * sizeof(*ns));                \
        if (!ns) break;                                                      \
        seeds = ns;                                                          \
      }                                                                      \
      seeds[nseeds++] = sv;                                                   \
    }                                                                        \
  } while (0)
  ADD_SEED(eh->e_entry);
  for (int i = 0; i < eh->e_shnum; i++) {
    if (sh[i].sh_type == SHT_DYNSYM && sh[i].sh_entsize == sizeof(Elf64_Sym) &&
        sh[i].sh_link < (unsigned)eh->e_shnum) {
      Elf64_Sym *syms = malloc(sh[i].sh_size);
      if (!syms)
        continue;
      if (pread(fd, syms, sh[i].sh_size, (off_t)sh[i].sh_offset) ==
          (ssize_t)sh[i].sh_size)
        for (size_t k = 0; k < sh[i].sh_size / sizeof(Elf64_Sym); k++)
          if (ELF64_ST_TYPE(syms[k].st_info) == STT_FUNC &&
              syms[k].st_shndx != SHN_UNDEF)
            ADD_SEED(syms[k].st_value);
      free(syms);
    }
    if ((sh[i].sh_flags & SHF_ALLOC) && !(sh[i].sh_flags & SHF_EXECINSTR) &&
        sh[i].sh_type == SHT_PROGBITS && sh[i].sh_size &&
        sh[i].sh_addr >= lo && sh[i].sh_addr + sh[i].sh_size <= hi) {
      const uint8_t *p = base + (sh[i].sh_addr - lo);
      for (uint64_t o = 0; o + 8 <= sh[i].sh_size; o += 8) {
        uint64_t v;
        memcpy(&v, p + o, sizeof(v));
        ADD_SEED(v);
      }
    }
  }

  /* Pass A: expand the seed set with call targets and record ownership so
   * shared code is never renamed for one entry only. */
  uint32_t *claim = calloc(rw.count, sizeof(*claim));
  if (!claim) { cs_close(&h); free(sh); return -1; }
  uint32_t generation = 0;
  uint64_t *new_seeds = malloc(seed_cap * sizeof(*new_seeds));
  if (!new_seeds) { free(claim); cs_close(&h); free(sh); return -1; }
  size_t n_new = 0;
  for (size_t si = 0; si < nseeds; si++) {
    uint32_t sidx = (uint32_t)((seeds[si] - rw.text_va) / 4);
    /* Already inside a single-owner region: this region would be a subset of
     * it, so claims cannot change. */
    if (claim[sidx] != 0 && claim[sidx] != 0xffffffffu)
      continue;
    new_seeds[0] = seeds[si];
    n_new = 1;
    generation++;
    size_t nr = traverse(&rw, generation, seeds[si], new_seeds, &n_new, seed_cap);
    for (size_t k = 0; k < nr; k++) {
      uint32_t i = rw.region[k];
      if (claim[i] == 0)
        claim[i] = (uint32_t)si + 1;
      else if (claim[i] != (uint32_t)si + 1)
        claim[i] = 0xffffffffu;
    }
    for (size_t n = 1; n < n_new; n++) {
      uint32_t sidx = (uint32_t)((new_seeds[n] - rw.text_va) / 4);
      if (is_seed[sidx])
        continue;
      is_seed[sidx] = 1;
      if (nseeds == seed_cap) {
        seed_cap *= 2;
        seeds = realloc(seeds, seed_cap * sizeof(*seeds));
        new_seeds = realloc(new_seeds, seed_cap * sizeof(*new_seeds));
        if (!seeds || !new_seeds) { free(claim); cs_close(&h); free(sh); return -1; }
      }
      seeds[nseeds++] = new_seeds[n];
    }
  }

  clock_gettime(CLOCK_MONOTONIC, &t2);
  /* Pass B: analyse each region and patch only code owned by it. */
  int patched = 0;
  x18_cache_ent *found = malloc(rw.count * sizeof(*found));
  size_t nfound = 0;
  for (size_t si = 0; si < nseeds; si++) {
    generation++;
    size_t nr = traverse(&rw, generation, seeds[si], new_seeds, &n_new, seed_cap);
    if (!nr)
      continue;
    rw.nregion = nr;
    qsort(rw.region, nr, sizeof(*rw.region), cmp_u32);
    int has_x18 = 0, has_indirect = 0;
    int first_is_read = 0, seen_first = 0;
    uint32_t span_first = 0xffffffffu, span_last = 0;
    for (size_t k = 0; k < nr; k++) {
      insn_t *d = get_insn(&rw, rw.region[k]);
      if (d->kind == K_INDIRECT)
        has_indirect = 1;
      if ((d->reads | d->writes) & (1u << 18)) {
        has_x18 = 1;
        if (!seen_first) {
          seen_first = 1;
          first_is_read = (d->reads & (1u << 18)) != 0;
        }
        if (span_first == 0xffffffffu)
          span_first = rw.region[k];
        span_last = rw.region[k];
      }
    }
    if (!has_x18 || has_indirect || first_is_read)
      continue; /* incomplete/unneeded: leave x18 alone */
    liveness(&rw);
    uint32_t live_at_start = rw.live_in[span_first];
    uint32_t stored, loaded;
    (void)saved_registers(&rw, &stored, &loaded);
    uint32_t preserved = stored & loaded;
    /* Caller-saved substitutes only: a callee-saved register may be live in
     * the caller (Darwin's sigtramp keeps its ucontext in x19/x20), and the
     * preservation heuristic is not strong enough to prove otherwise. */
    static const unsigned order[] = {16, 17, 15, 14, 13, 12, 11, 10, 9, 8, 7,
                                     6, 5, 4, 3, 2, 1, 0};
    int chosen = -1;
    for (size_t oi = 0; oi < sizeof(order) / sizeof(order[0]) && chosen < 0; oi++) {
      unsigned c = order[oi];
      if (c == 18 || (live_at_start & (1u << c)))
        continue;
      int conflict = 0, call_between = 0;
      for (size_t k = 0; k < nr; k++) {
        uint32_t i = rw.region[k];
        insn_t *d = &rw.ins[i];
        if (i >= span_first && i <= span_last && d->kind == K_CALL)
          call_between = 1;
        /* Any use anywhere in the analysed region disqualifies the
         * substitute. Checking only the x18 span once accepted a register
         * that a loop around the span kept live (Chromium's bitmap scan). */
        if ((d->reads | d->writes) & (1u << c))
          conflict = 1;
      }
      if (conflict)
        continue;
      if (c >= 19) {
        if (!(preserved & (1u << c)))
          continue;
      } else if (call_between) {
        continue;
      }
      chosen = (int)c;
    }
    if (chosen >= 0) {
      for (size_t k = 0; k < nr; k++) {
        uint32_t i = rw.region[k];
        insn_t *d = &rw.ins[i];
        if (claim[i] != (uint32_t)si + 1)
          continue;
        if (!((d->reads | d->writes) & (1u << 18)))
          continue;
        uint32_t nw;
        if (patch_word(h, d->word, (unsigned)chosen, &nw)) {
          if (getenv("EOM_X18_REWRITE_DEBUG"))
            fprintf(stderr,
                    "[X18PATCH] addr=%#llx fn=%#llx reg=x%d word=%#010x -> %#010x\n",
                    (unsigned long long)(rw.text_va + (uint64_t)i * 4),
                    (unsigned long long)seeds[si], chosen, d->word, nw);
          if (found && nfound < rw.count) {
            found[nfound].addr = rw.text_va + (uint64_t)i * 4;
            found[nfound].old_word = d->word;
            found[nfound].new_word = nw;
            nfound++;
          }
          memcpy(text_host + (size_t)i * 4, &nw, 4);
          d->word = nw; /* keep masks: analysis must see the original semantics */
          patched++;
        }
      }
    }
    for (size_t k = 0; k < nr; k++)
      rw.live_in[rw.region[k]] = rw.live_out[rw.region[k]] = 0;
  }
  free(claim);
  free(new_seeds);
  clock_gettime(CLOCK_MONOTONIC, &t3);
  if (getenv("EOM_X18_REWRITE_DEBUG"))
    fprintf(stderr,
            "[X18TIME] disasm=%.1fms seeds=%.1fms passA+rest=%.1fms\n",
            (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6,
            (t2.tv_sec - t1.tv_sec) * 1e3 + (t2.tv_nsec - t1.tv_nsec) / 1e6,
            (t3.tv_sec - t2.tv_sec) * 1e3 + (t3.tv_nsec - t2.tv_nsec) / 1e6);
#undef ADD_SEED
  if (!getenv("EOM_X18_NO_CACHE")) {
    if (found)
      cache_store(cache_key, found, nfound);
    else {
      /* Could not record patches: drop any stale cache for this image. */
      char path[512];
      if (snprintf(path, sizeof(path), "%s/eom-x18-%016llx.cache", cache_dir(),
                   (unsigned long long)cache_key) < (int)sizeof(path))
        unlink(path);
    }
  }
  free(found);
  sys_icache_invalidate(text_host, text->sh_size);
  free(seeds);
  free(is_seed);
  free(rw.decoded);
  cs_close(&h);
  free(rw.ins); free(rw.stamp); free(rw.live_in); free(rw.live_out);
  free(rw.region);
  free(sh);
  return patched;
}
