#include "mom/commpage.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    assert(argc > 0 && argv[0]);
    mom_commpage_t *commpage = NULL;
    assert(mom_commpage_create_at(UINT64_C(0x700000000000), &commpage) == MRC_OK);
    assert(commpage != NULL);
    assert(mom_commpage_base(commpage) == UINT64_C(0x700000000000));
    assert(mom_commpage_size(commpage) >= MOM_COMMPAGE_DATA_SIZE);

    const uint8_t *data = (const uint8_t *)(uintptr_t)mom_commpage_base(commpage);
    assert(memcmp(data, "commpage 64-bit", 16) == 0);
    uint16_t version = 0;
    memcpy(&version, data + 0x01e, sizeof(version));
    assert(version == MOM_COMMPAGE_VERSION);
    assert(data[0x04e] == 12); /* 4 KiB guest page */
    assert(data[0x022] > 0);   /* CPUs */

    mom_macho_t *image = NULL;
    assert(mom_macho_open(argv[0], &image) == MRC_OK);
    mom_process_options_t options = {.apply_protections = 1};
    mom_process_t *process = NULL;
    assert(mom_process_create(image, &options, &process) == MRC_OK);
    mom_macho_close(image);
    assert(mom_commpage_register(commpage, process) == MRC_OK);
    assert(mom_process_check_range(process, mom_commpage_base(commpage), 16, 0) ==
           1);
    assert(mom_process_check_range(process, mom_commpage_base(commpage), 16, 1) ==
           0);
    mom_process_destroy(process);
    mom_commpage_destroy(commpage);
    printf("mom_commpage: ok\n");
    return 0;
}
