/* Unicorn executes i386 on either native host architecture, optionally under
 * Rosetta. The loader, address space and Darwin services stay in MOM. */
#include "mom/fex_backend.h"
#include "mom/i386_syscall.h"
#include "mom/process.h"
#include "mrc/initial_stack.h"
#include <stdio.h>
#include <string.h>
#include <unicorn/unicorn.h>

typedef struct {
    const mom_fex_config_t *config;
    int exited;
    int initialized;
    int failed;
    uint64_t pending;
} i386_cpu_t;

static bool map_page(uc_engine *uc, uc_mem_type type, uint64_t addr, int size,
                     int64_t value, void *opaque) {
    (void)type;
    (void)size;
    (void)value;
    const mom_fex_config_t *c = ((i386_cpu_t *)opaque)->config;
    uint64_t page = addr & ~UINT64_C(4095);
    /* A Unicorn map operation rebuilds the memory dispatch table. Map each
     * uniform Mach-O segment or heap once instead of once per 4 KiB page. */
    uint64_t start, length, bytes = 4096;
    if (mom_process_aux_range_at(c->exec_context, page, &start, &length) &&
        !((start | length) & 4095) && length <= UINT64_C(0x100000000) - start) {
        page = start;
        bytes = length;
    }
    if (page > UINT32_MAX || !mom_process_check_range(c->exec_context, page, bytes, 0))
        return false;
    unsigned prot = UC_PROT_READ;
    if (mom_process_check_range(c->exec_context, page, bytes, 1)) prot |= UC_PROT_WRITE;
    uint64_t base, span;
    uint64_t stub = c->return_stub - c->rebase;
    if (c->exec_range(c->exec_context, page, &base, &span) ||
        (page >= stub && page - stub < mom_process_return_stub_size(c->exec_context)))
        prot |= UC_PROT_EXEC;
    return uc_mem_map_ptr(uc, page, bytes, prot, (void *)(uintptr_t)(c->rebase + page)) ==
           UC_ERR_OK;
}

static void interrupt(uc_engine *uc, uint32_t vector, void *opaque) {
    i386_cpu_t *cpu = opaque;
    const mom_fex_host_t *host = cpu->config->host;
    uint32_t number = 0;
    if(uc_reg_read(uc, UC_X86_REG_EAX, &number))goto fail;
    if (vector != 0x80 || number == 0x7fff0001) {
        cpu->initialized = vector == 0x80;
        if(vector!=0x80)cpu->failed=1;
        uc_emu_stop(uc);
        return;
    }
    const int regs[] = {UC_X86_REG_EBX, UC_X86_REG_ECX, UC_X86_REG_EDX,
                        UC_X86_REG_ESI, UC_X86_REG_EDI, UC_X86_REG_EBP};
    uint64_t args[8] = {0};
    for (unsigned i = 0; i < 6; ++i) {
        uint32_t word = 0;
        if(uc_reg_read(uc, regs[i], &word))goto fail;
        args[i] = word;
    }
    mom_fex_syscall_result_t result = {0};
    int raw=mom_i386_raw_bsd(number);
    if(raw){
        uint32_t sp=0;
        if(uc_reg_read(uc,UC_X86_REG_ESP,&sp))goto fail;
        result.error=mom_i386_decode_bsd(host->read_memory,host->context,sp,&number,args);
    }
    if(!result.error)host->dispatch_syscall(host->context, number, args, &result);
    uint32_t eax = result.error ? (uint32_t)result.error : (uint32_t)result.value;
    if(uc_reg_write(uc, UC_X86_REG_EAX, &eax))goto fail;
    if(raw&&number==199&&!result.error){uint32_t edx=(uint32_t)(result.value>>32);if(uc_reg_write(uc,UC_X86_REG_EDX,&edx))goto fail;}
    if (number < 0x7fff0000 && !result.is_mach) {
        uint32_t flags;
        if(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags))goto fail;
        flags = (flags & ~1u) | !!result.error;
        if(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags))goto fail;
    }
    if (result.exited) {
        if(cpu->config->exit_status)*cpu->config->exit_status = result.exit_code;
        cpu->exited = 1;
        uc_emu_stop(uc);
    } else if (number == MOM_FEX_SYSCALL_DLOPEN && host->next_initializer &&
               host->next_initializer(host->context, &cpu->pending)) {
        uc_emu_stop(uc);
    }
    return;
fail:
    cpu->failed=1;uc_emu_stop(uc);
}

static int execute(uc_engine *uc, i386_cpu_t *cpu, uint32_t pc, uint32_t sp,
                   unsigned depth) {
    const mom_fex_config_t *c = cpu->config;
    if (depth > 32 || uc_reg_write(uc, UC_X86_REG_ESP, &sp)) return -1;
    for (;;) {
        cpu->initialized = 0;
        uc_err rc = uc_emu_start(uc, pc, UINT64_MAX, 0, 0);
        if(uc_reg_read(uc, UC_X86_REG_EIP, &pc)||cpu->failed)return -1;
        if (rc) {
            fprintf(stderr, "mom: i386 pc=%#x: %s\n", pc, uc_strerror(rc));
            return -1;
        }
        if (cpu->exited || (depth && cpu->initialized)) return 0;
        if (!cpu->pending) return -1;
        uc_context *saved = NULL;
        if (uc_context_alloc(uc, &saved)) return -1;
        int failed = uc_context_save(uc, saved);
        uc_reg_read(uc, UC_X86_REG_ESP, &sp);
        uint32_t frame = (sp & ~15u) - 36;
        uint32_t ret = c->initializer_stub;
        while (!failed && !cpu->exited && cpu->pending) {
            uint32_t entry = cpu->pending;
            cpu->pending = 0;
            failed = mom_process_write(c->exec_context, frame, &ret, 4) != MRC_OK ||
                     execute(uc, cpu, entry, frame, depth + 1);
            if (!failed && !cpu->exited)
                c->host->next_initializer(c->host->context, &cpu->pending);
        }
        if (!failed) failed = uc_context_restore(uc, saved);
        uc_context_free(saved);
        if (failed || cpu->exited) return failed;
    }
}

static int stack_write(void *context,uint64_t addr,const void *buf,size_t len) {
    return mom_process_write(context,addr,buf,len)!=MRC_OK;
}

int mom_rosetta_i386_run(const mom_fex_config_t *c) {
    if (!c || !c->needs_rebase || c->guest_argc < 1 || c->guest_argc > 256) return -1;
    uint64_t low=mom_process_user_stack_top(c->exec_context)-mom_process_stack_size(c->exec_context);
    uint64_t wide_sp=0, apple[]={0};
    mrc_initial_stack_t stack={.low=low,.top=c->stack_pointer,.word_size=4,
        .argc=(size_t)c->guest_argc,.argv=(const char *const *)c->guest_argv,
        .tail_count=1,.tail=apple,.write=stack_write,.context=c->exec_context};
    if(mrc_initial_stack_build(&stack,&wide_sp))return -1;
    uint32_t sp=(uint32_t)wide_sp, argv=sp+4, envp=argv+(c->guest_argc+1)*4;
    uint32_t frame[]={c->return_stub-c->rebase,(uint32_t)c->guest_argc,argv,envp,envp+4};
    if (c->main_entry && !c->kernel_entry) {
        sp -= sizeof(frame);
        if (mom_process_write(c->exec_context, sp, frame, sizeof(frame)) != MRC_OK)
            return -1;
    }
    uc_engine *uc = NULL;
    if (uc_open(UC_ARCH_X86, UC_MODE_32, &uc)) return -1;
    i386_cpu_t cpu = {.config = c};
    uc_hook mem, intr;
    int failed = uc_hook_add(uc, &mem, UC_HOOK_MEM_UNMAPPED, map_page, &cpu, 1, 0) ||
                 uc_hook_add(uc, &intr, UC_HOOK_INTR, interrupt, &cpu, 1, 0);
    frame[0] = c->initializer_stub;
    uint32_t init_sp = (sp & ~15u) - sizeof(frame);
    for (size_t i = 0; i < c->initializer_count && !failed && !cpu.exited; i++) {
        failed = mom_process_write(c->exec_context, init_sp, frame, sizeof(frame)) != MRC_OK ||
                 execute(uc, &cpu, c->initializers[i], init_sp, 1);
    }
    if (!failed && !cpu.exited) failed = execute(uc, &cpu, c->entry, sp, 0);
    uc_close(uc);
    return failed || !cpu.exited;
}
