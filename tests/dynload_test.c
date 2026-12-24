/* Synthetic ELF fixture for the shim loader. No guest code is executed. */
#include "eom/elf.h"
#include "eom/core/elf/dynamic_loader.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define VA UINT64_C(0x10000)
enum {
  DYN = 0x200,
  SYM = 0x400,
  STR = 0x450,
  HASH = 0x480,
  RELA = 0x500,
  JMP = 0x540,
  SLOT = 0x600,
  DATA = 0x608,
  PLT = 0x610
};
static unsigned char bytes[2048];

#if defined(__arm64__) || defined(__aarch64__)
#define EOM_TEST_MACHINE EM_AARCH64
#define EOM_TEST_WRONG_MACHINE EM_X86_64
#define EOM_TEST_RELATIVE R_AARCH64_RELATIVE
#define EOM_TEST_JUMP_SLOT R_AARCH64_JUMP_SLOT
#define EOM_TEST_ABS64 R_AARCH64_ABS64
#define EOM_TEST_IRELATIVE R_AARCH64_IRELATIVE
#else
#define EOM_TEST_MACHINE EM_X86_64
#define EOM_TEST_WRONG_MACHINE EM_AARCH64
#define EOM_TEST_RELATIVE R_X86_64_RELATIVE
#define EOM_TEST_JUMP_SLOT R_X86_64_JUMP_SLOT
#define EOM_TEST_ABS64 R_X86_64_64
#define EOM_TEST_IRELATIVE R_X86_64_IRELATIVE
#endif

static int allow_exec, resolver_calls;
int arch_machine(void) { return EOM_TEST_MACHINE; }
void arch_patch_module(void *base, uint64_t lo, size_t size, int is_dyn) {
  (void)base;
  (void)lo;
  (void)size;
  (void)is_dyn;
  assert(allow_exec && "data-only test fixture must not be patched");
}
void arch_add_exec_range(uint64_t addr, size_t size) {
  (void)addr;
  (void)size;
}
void arch_reset_exec_ranges(void) {}
/* The loader rescans ISA lists of the interpreter on both architectures;
 * this data-only fixture must never reach that code. */
void arch_reset_isa_lists(void) {}
void eom_auto_instruction_lists(const char *path, uint64_t vmin, uint64_t vmax, int collect_imm) {
  (void)path;
  (void)vmin;
  (void)vmax;
  (void)collect_imm;
}

static void fixture(int bad, int modern) {
  memset(bytes, 0, sizeof(bytes));
  Elf64_Ehdr eh = {0};
  memcpy(eh.e_ident, ELFMAG, SELFMAG);
  eh.e_ident[EI_CLASS] = ELFCLASS64;
  eh.e_ident[EI_DATA] = ELFDATA2LSB;
  eh.e_ident[EI_VERSION] = EV_CURRENT;
  eh.e_version = EV_CURRENT;
  eh.e_type = ET_DYN;
  eh.e_machine = bad == 1 ? EOM_TEST_WRONG_MACHINE : EOM_TEST_MACHINE;
  eh.e_ehsize = sizeof(eh);
  eh.e_phoff = sizeof(eh);
  eh.e_phentsize = sizeof(Elf64_Phdr);
  eh.e_phnum = 2;
  memcpy(bytes, &eh, sizeof(eh));
  Elf64_Dyn dyn[] = {
      {.d_tag = DT_SYMTAB, .d_un.d_ptr = VA + SYM},
      {.d_tag = DT_STRTAB, .d_un.d_ptr = VA + STR},
      {.d_tag = DT_STRSZ, .d_un.d_val = 15},
      {.d_tag = DT_SYMENT, .d_un.d_val = sizeof(Elf64_Sym)},
      {.d_tag = modern ? DT_GNU_HASH : DT_HASH, .d_un.d_ptr = VA + HASH},
      {.d_tag = DT_RELA, .d_un.d_ptr = VA + RELA},
      {.d_tag = DT_RELASZ, .d_un.d_val = sizeof(Elf64_Rela)},
      {.d_tag = DT_RELAENT, .d_un.d_val = bad == 2 ? 0 : sizeof(Elf64_Rela)},
      {.d_tag = DT_JMPREL, .d_un.d_ptr = VA + JMP},
      {.d_tag = DT_PLTRELSZ, .d_un.d_val = sizeof(Elf64_Rela)},
      {.d_tag = DT_PLTREL, .d_un.d_val = DT_RELA},
      {.d_tag = bad == 8 ? DT_NEEDED : modern ? DT_RELR : DT_DEBUG, .d_un.d_ptr = VA + 0x580},
      {.d_tag = modern ? DT_RELRSZ : DT_DEBUG, .d_un.d_val = modern ? 8 : 0},
      {.d_tag = modern ? DT_RELRENT : DT_DEBUG, .d_un.d_val = 8},
      {.d_tag = bad == 3 ? DT_DEBUG : DT_NULL},
  };
  Elf64_Phdr ph[] = {
      {.p_type = PT_LOAD,
       .p_flags = PF_R | PF_W,
       .p_vaddr = VA,
       .p_filesz = sizeof(bytes),
       .p_memsz = bad == 4 ? 1 : sizeof(bytes)},
      {.p_type = PT_DYNAMIC,
       .p_flags = PF_R | PF_W,
       .p_offset = DYN,
       .p_vaddr = VA + DYN,
       .p_filesz = sizeof(dyn),
       .p_memsz = sizeof(dyn)},
  };
  memcpy(bytes + eh.e_phoff, ph, sizeof(ph));
  memcpy(bytes + DYN, dyn, sizeof(dyn));
  Elf64_Sym symbols[] = {
      {0},
      {.st_name = bad == 5 ? 999 : 1,
       .st_info = ELF64_ST_INFO(STB_GLOBAL, STT_OBJECT),
       .st_shndx = 1,
       .st_value = VA + SLOT,
       .st_size = 8},
      {.st_name = 6,
       .st_info = ELF64_ST_INFO(STB_GLOBAL, STT_OBJECT),
       .st_shndx = 1,
       .st_value = VA + DATA,
       .st_size = 8},
  };
  memcpy(bytes + SYM, symbols, sizeof(symbols));
  memcpy(bytes + STR, modern ? "\0next\0more\0plt\0" : "\0slot\0data\0plt\0", 15);
  uint32_t hash[] = {1, 3, 1, 0, 2, 0};
  if (modern) {
    uint32_t gnu[] = {1, 1, 1, 5, 0, 0, 1, 0x100, 0x101};
    memcpy(bytes + HASH, gnu, sizeof(gnu));
    uint64_t relr = VA + 0x618, addend = VA + DATA;
    memcpy(bytes + 0x580, &relr, 8);
    memcpy(bytes + 0x618, &addend, 8);
  } else
    memcpy(bytes + HASH, hash, sizeof(hash));
  Elf64_Rela relative = {
      .r_offset = bad == 6 ? VA + 0x100000 : VA + SLOT,
      .r_info = ELF64_R_INFO(0, EOM_TEST_RELATIVE),
      .r_addend = VA + DATA,
  };
  Elf64_Rela jump = {
      .r_offset = VA + PLT,
      .r_info = ELF64_R_INFO(bad == 7 ? 99 : 2, EOM_TEST_JUMP_SLOT),
  };
  memcpy(bytes + RELA, &relative, sizeof(relative));
  memcpy(bytes + JMP, &jump, sizeof(jump));
  uint64_t data = 0x12345678;
  memcpy(bytes + DATA, &data, sizeof(data));
}

static int fake_ifunc(uintptr_t resolver,uint64_t *result) {
  resolver_calls++;
  *result=resolver+8; /* the fixture marks both addresses executable */
  return 0;
}
static void test_ifunc(void) {
  size_t page=(size_t)sysconf(_SC_PAGESIZE);
  assert(page>=4096&&page<=VA);
  fixture(0,0);
  memcpy(bytes+STR,"\0pick\0func\0plt\0",15);
  Elf64_Ehdr eh;memcpy(&eh,bytes,sizeof(eh));eh.e_phnum=3;
  memcpy(bytes,&eh,sizeof(eh));
  Elf64_Phdr exec={.p_type=PT_LOAD,.p_flags=PF_R|PF_X,.p_offset=page,
                  .p_vaddr=VA+page,.p_filesz=16,.p_memsz=16,.p_align=page};
  memcpy(bytes+eh.e_phoff+2*sizeof(exec),&exec,sizeof(exec));
  Elf64_Sym sym;memcpy(&sym,bytes+SYM+2*sizeof(sym),sizeof(sym));
  sym.st_info=ELF64_ST_INFO(STB_GLOBAL,STT_GNU_IFUNC);
  sym.st_value=VA+page;sym.st_size=8;
  memcpy(bytes+SYM+2*sizeof(sym),&sym,sizeof(sym));
  Elf64_Rela rel={.r_offset=VA+SLOT,.r_info=ELF64_R_INFO(0,EOM_TEST_IRELATIVE),
                  .r_addend=VA+page};
  memcpy(bytes+RELA,&rel,sizeof(rel));
  char path[]="/tmp/elfonmac-ifunc-shim-XXXXXX";
  int fd=mkstemp(path);assert(fd>=0);
  assert(write(fd,bytes,sizeof(bytes))==sizeof(bytes));
  assert(!ftruncate(fd,(off_t)page+16));
  close(fd);
  assert(elf_dyn_load(path)==-1); /* no invoker installed */
  allow_exec=1;
  elf_dyn_ifunc_invoke=fake_ifunc;
  assert(!elf_dyn_load(path)&&resolver_calls==0);
  assert(!elf_dyn_resolve("func"));
  assert(!elf_dyn_finalize_ifunc()&&resolver_calls==1);
  uint64_t pick=elf_dyn_resolve("pick"),fn=elf_dyn_resolve("func"),actual;
  assert(pick&&fn);
  memcpy(&actual,(void *)(uintptr_t)pick,8);assert(actual==fn);
  memcpy(&actual,(void *)(uintptr_t)(pick+PLT-SLOT),8);assert(actual==fn);
  assert(!elf_dyn_finalize_ifunc()&&resolver_calls==1);
  elf_dyn_ifunc_invoke=NULL;
  allow_exec=0;
  unlink(path);
}
int main(void) {
  char path[] = "/tmp/elfonmac-shim-test-XXXXXX";
  int fd = mkstemp(path);
  assert(fd >= 0);
  FILE *f = fdopen(fd, "wb");
  assert(f);
  for (int bad = 1; bad <= 8; bad++) {
    fixture(bad, 0);
    rewind(f);
    assert(fwrite(bytes, 1, sizeof(bytes), f) == sizeof(bytes));
    assert(fflush(f) == 0);
    assert(elf_dyn_load(path) == -1);
  }
  fixture(0, 0);
  rewind(f);
  assert(fwrite(bytes, 1, sizeof(bytes), f) == sizeof(bytes));
  assert(fclose(f) == 0);
  assert(elf_dyn_load(path) == 0);
  uint64_t slot = elf_dyn_resolve("slot"), data = elf_dyn_resolve("data");
  assert(slot && data);
  uint64_t actual;
  memcpy(&actual, (void *)(uintptr_t)slot, sizeof(actual));
  assert(actual == data);
  memcpy(&actual, (void *)(uintptr_t)data, sizeof(actual));
  assert(actual == 0x12345678);
  memcpy(&actual, (void *)(uintptr_t)(data + (PLT - DATA)), sizeof(actual));
  assert(actual == data);
  assert(elf_dyn_load(path) == 0);
  assert(elf_dyn_resolve("slot") == slot);
  assert(elf_dyn_resolve("missing") == 0);
  unlink(path);
  char modern[] = "/tmp/elfonmac-modern-shim-XXXXXX";
  fd = mkstemp(modern);
  assert(fd >= 0);
  fixture(0, 1);
  assert(write(fd, bytes, sizeof(bytes)) == sizeof(bytes));
  close(fd);
  assert(elf_dyn_load(modern) == 0);
  uint64_t next = elf_dyn_resolve("next"), more = elf_dyn_resolve("more");
  assert(next && more);
  memcpy(&actual, (void *)(uintptr_t)next, 8);
  assert(actual == more);
  memcpy(&actual, (void *)(uintptr_t)(more + 0x10), 8);
  assert(actual == more);
  unlink(modern);
  /* A relocation against a not-yet-loaded object must retain its addend
   * through the pending queue, not silently become a plain symbol value. */
  char waiting[] = "/tmp/elfonmac-waiting-shim-XXXXXX";
  char provider[] = "/tmp/elfonmac-provider-shim-XXXXXX";
  fd = mkstemp(waiting);
  assert(fd >= 0);
  fixture(0, 0);
  memcpy(bytes + STR, "\0wait\0late\0plt\0", 15);
  Elf64_Sym imported;
  memcpy(&imported, bytes + SYM + 2 * sizeof(imported), sizeof(imported));
  imported.st_shndx = SHN_UNDEF;
  imported.st_value = 0;
  memcpy(bytes + SYM + 2 * sizeof(imported), &imported, sizeof(imported));
  Elf64_Rela deferred = {.r_offset = VA + PLT,
                         .r_info = ELF64_R_INFO(2, EOM_TEST_ABS64),
                         .r_addend = 7};
  memcpy(bytes + JMP, &deferred, sizeof(deferred));
  assert(write(fd, bytes, sizeof(bytes)) == sizeof(bytes));
  close(fd);
  assert(elf_dyn_load(waiting) == 0);
  uint64_t wait_slot = elf_dyn_resolve("wait");
  assert(wait_slot && !elf_dyn_resolve("late"));
  fd = mkstemp(provider);
  assert(fd >= 0);
  fixture(0, 0);
  memcpy(bytes + STR, "\0give\0late\0plt\0", 15);
  assert(write(fd, bytes, sizeof(bytes)) == sizeof(bytes));
  close(fd);
  assert(elf_dyn_load(provider) == 0);
  uint64_t late = elf_dyn_resolve("late");
  assert(late);
  memcpy(&actual, (void *)(uintptr_t)(wait_slot + PLT - SLOT), 8);
  assert(actual == late + 7);
  unlink(waiting);
  unlink(provider);
  test_ifunc();
  puts("shim loader regression tests passed");
  return 0;
}
