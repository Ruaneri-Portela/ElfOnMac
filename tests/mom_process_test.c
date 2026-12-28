#include "mom/macho.h"
#include "mom/process.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    assert(argc > 0 && argv[0]);
    mom_macho_t *image = NULL;
    assert(mom_macho_open(argv[0], &image) == MRC_OK);
    mom_process_options_t options = {.apply_protections = 1};
    mom_process_t *process = NULL;
    assert(mom_process_create(image, &options, &process) == MRC_OK);
    assert(process != NULL);
    assert(mom_process_base(process) != 0);
    assert(mom_process_entry(process) != 0);
    assert(strcmp(mom_process_engine(process), "native") == 0);

    uint64_t stack_top = mom_process_user_stack_top(process);
    uint64_t stack_pointer = mom_process_stack_top(process);
    assert(stack_top > stack_pointer);
    assert(stack_top - stack_pointer == 64);

    uint32_t instruction = 0;
    assert(mom_process_read(process, mom_process_entry(process), &instruction,
                            sizeof(instruction)) == MRC_OK);
    assert(instruction != 0);
    assert(mom_process_read(process, 0, &instruction, sizeof(instruction)) ==
           MRC_ERR_NOT_FOUND);

    assert(mom_process_add_aux_range(process, UINT64_MAX - 7, 16,
                                     MRC_PROT_READ) == MRC_ERR_RANGE);
    for (int i = 0; i < 100; i++) {
        uint64_t base = UINT64_C(0x200000000) + (uint64_t)i * 0x1000;
        assert(mom_process_add_aux_range(process, base, 0x100, MRC_PROT_READ) ==
               MRC_OK);
    }
    for (int i = 0; i < 100; i++) {
        uint64_t base = UINT64_C(0x200000000) + (uint64_t)i * 0x1000;
        assert(mom_process_check_range(process, base, 0x100, 0) == 1);
        assert(mom_process_check_range(process, base, 0x100, 1) == 0);
    }
    mom_process_remove_aux_range(process, UINT64_C(0x200000000), 0x100);
    assert(mom_process_check_range(process, UINT64_C(0x200000000), 0x100, 0) ==
           0);

    mom_process_destroy(process);
    mom_macho_close(image);
    printf("mom_process: ok\n");
    return 0;
}
