/* PowerPC32 big-endian Unicorn engine. Darwin BSD calls use r0 and r3-r10;
 * successful calls skip the cerror instruction following sc (XNU PPC ABI).
 * No PPC dylib, Mach message or guest struct translation is implied. */
#include "mom/fex_backend.h"
#include "mom/process.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include <unicorn/ppc.h>

typedef struct {
    const mom_fex_config_t *c;
    uint32_t next_pc;
    int pending, exited, failed;
} ppc_cpu_t;

static bool map_page(uc_engine *uc, uc_mem_type type, uint64_t addr, int size,
                     int64_t value, void *opaque) {
    (void)type; (void)size; (void)value;
    const mom_fex_config_t *c = ((ppc_cpu_t *)opaque)->c;
    uint64_t page = addr & ~UINT64_C(4095), base, span;
    if (page > UINT32_MAX ||
        !mom_process_check_range(c->exec_context, page, 4096, 0))
        return false;
    unsigned prot = UC_PROT_READ;
    if (mom_process_check_range(c->exec_context, page, 4096, 1)) prot |= UC_PROT_WRITE;
    if (c->exec_range(c->exec_context, page, &base, &span)) prot |= UC_PROT_EXEC;
    return uc_mem_map_ptr(uc, page, 4096, prot,
                          (void *)(uintptr_t)(c->rebase + page)) == UC_ERR_OK;
}

static void store_be32(uint8_t *out, uint32_t v) {
    out[0] = v >> 24; out[1] = v >> 16; out[2] = v >> 8; out[3] = v;
}

/* The common dispatcher currently expects native-endian structures. Only
 * audited scalar and byte-buffer calls are forwarded; everything else fails. */
static int supported(uint32_t n) {
    switch (n) {
    case 1: case 3: case 4: case 5: case 6: case 10: case 12:
    case 20: case 24: case 25: case 33: case 39: case 136: case 137:
        return 1;
    default: return 0;
    }
}

static void code(uc_engine *uc, uint64_t addr, uint32_t size, void *opaque) {
    ppc_cpu_t *cpu = opaque;
    uint8_t bytes[4];
    if (size != 4 || uc_mem_read(uc, addr, bytes, sizeof(bytes)) != UC_ERR_OK) {
        cpu->failed = 1; uc_emu_stop(uc); return;
    }
    if (memcmp(bytes, "\x44\x00\x00\x02", 4)) return; /* sc */
    uint32_t n = 0, word = 0;
    uint64_t args[8] = {0};
    if (uc_reg_read(uc, UC_PPC_REG_0, &n)) goto fail;
    for (int i = 0; i < 8; i++) {
        if (uc_reg_read(uc, UC_PPC_REG_3 + i, &word)) goto fail;
        args[i] = word;
    }
    if (!n) { /* indirect BSD syscall */
        n = (uint32_t)args[0];
        for (int i = 0; i < 7; i++) args[i] = args[i + 1];
        args[7] = 0;
    }
    mom_fex_syscall_result_t result = {0};
    if (supported(n)) cpu->c->host->dispatch_syscall(cpu->c->host->context, n, args, &result);
    else if ((int32_t)n < 0) { result.value = 46; result.is_mach = 1; } /* KERN_NOT_SUPPORTED */
    else result.error = ENOSYS;
    word = result.error ? (uint32_t)result.error : (uint32_t)result.value;
    if (uc_reg_write(uc, UC_PPC_REG_3, &word)) goto fail;
    if (!result.error && !result.is_mach) {
        word = 0;
        if (uc_reg_write(uc, UC_PPC_REG_4, &word)) goto fail;
    }
    if (result.exited) {
        *cpu->c->exit_status = result.exit_code;
        cpu->exited = 1;
    } else {
        cpu->next_pc = (uint32_t)addr + (result.error || result.is_mach ? 4 : 8);
        cpu->pending = 1;
    }
    uc_emu_stop(uc);
    return;
fail:
    cpu->failed = 1; uc_emu_stop(uc);
}

int mom_unicorn_ppc_run(const mom_fex_config_t *c) {
    if (!c || !c->needs_rebase || !c->entry || c->entry > UINT32_MAX ||
        (c->entry & 3) || c->guest_argc < 1 || c->guest_argc > 256 ||
        c->main_entry || c->initializer_count) return -1;
    uint32_t sp = (uint32_t)c->stack_pointer, words[260] = {0};
    uint8_t frame[sizeof(words)];
    words[0] = (uint32_t)c->guest_argc;
    for (int i = 0; i < c->guest_argc; i++) {
        size_t n = strlen(c->guest_argv[i]) + 1;
        if (n > sp) return -1;
        sp -= (uint32_t)n;
        if (mom_process_write(c->exec_context, sp, c->guest_argv[i], n) != MRC_OK)
            return -1;
        words[i + 1] = sp;
    }
    size_t count = (size_t)c->guest_argc + 4; /* argc argv NULL envp NULL apple NULL */
    size_t size = count * 4;
    if (sp < size) return -1;
    sp = (sp - (uint32_t)size) & ~15u;
    for (size_t i = 0; i < count; i++) store_be32(frame + i * 4, words[i]);
    if (mom_process_write(c->exec_context, sp, frame, size) != MRC_OK) return -1;
    uc_engine *uc = NULL;
    uc_err rc = uc_open(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, &uc);
    if (rc) { fprintf(stderr, "mom: PPC Unicorn: %s\n", uc_strerror(rc)); return -1; }
    ppc_cpu_t cpu = {.c = c, .next_pc = (uint32_t)c->entry};
    uc_hook mem, insn;
    cpu.failed = uc_hook_add(uc, &mem, UC_HOOK_MEM_UNMAPPED, map_page, &cpu, 1, 0) ||
                 uc_hook_add(uc, &insn, UC_HOOK_CODE, code, &cpu, 1, 0) ||
                 uc_reg_write(uc, UC_PPC_REG_1, &sp);
    while (!cpu.failed && !cpu.exited) {
        cpu.pending = 0;
        rc = uc_emu_start(uc, cpu.next_pc, UINT64_MAX, 0, 0);
        if (rc || (!cpu.pending && !cpu.exited)) {
            fprintf(stderr, "mom: PPC stopped: %s\n", uc_strerror(rc));
            cpu.failed = 1;
        }
    }
    uc_close(uc);
    return cpu.failed || !cpu.exited;
}
