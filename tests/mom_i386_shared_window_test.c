#include "mom/dyld.h"
#include "mom/macho.h"
#include "mom/process.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    assert(argc == 4);
    mom_macho_t *main_image = NULL;
    mom_macho_t *aux_image = NULL;
    assert(mom_macho_open(argv[1], &main_image) == MRC_OK);
    assert(mom_macho_open(argv[2], &aux_image) == MRC_OK);

    mom_process_options_t main_options = {
        .apply_protections = 1,
        .use_window = 1,
    };
    mom_process_t *main_process = NULL;
    assert(mom_process_create(main_image, &main_options, &main_process) ==
           MRC_OK);
    uint64_t window = mom_process_window_base(main_process);
    assert(window != 0);
    assert(!mom_process_check_range(main_process, 1, 1, 0));
    assert(!mom_process_check_range(main_process, 4095, 2, 1));
    assert(!mom_process_range_available(main_process, 0x2000, 1));

    mom_dyld_t *dyld = NULL;
    assert(mom_dyld_link(main_process, main_image, argv[2], &dyld) == MRC_OK);
    assert(dyld != NULL);
    assert(mom_process_window_base(main_process) == window);

    uint64_t aux_base = mom_dyld_shim_base(dyld);
    assert(aux_base != 0);
    assert(!mom_process_range_available(main_process, aux_base, 1));
    assert(!mom_process_range_available(main_process,
                                        mom_process_entry(main_process), 1));
    assert(mom_process_check_range(main_process, aux_base, 1, 0));
    assert(!mom_process_check_range(main_process, aux_base, 1, 1));

    uint8_t main_byte = 0;
    assert(mom_process_read(main_process, aux_base, &main_byte, 1) == MRC_OK);

    const mom_section_t *data = NULL;
    const mom_section_t *symbol_pointer = NULL;
    for (size_t i = 0; i < mom_macho_section_count(aux_image); i++) {
        const mom_section_t *section = mom_macho_section_at(aux_image, i);
        if (strcmp(section->name, "__data") == 0) data = section;
        if (strcmp(section->name, "__nl_symbol_ptr") == 0)
            symbol_pointer = section;
    }
    assert(data != NULL && symbol_pointer != NULL);
    uint64_t original_entry = 0;
    assert(mom_macho_entry_address(aux_image, 0, &original_entry) == MRC_OK);
    uint64_t entry_offset =
        original_entry - mom_macho_preferred_base(aux_image);
    uint64_t data_offset = data->address - mom_macho_preferred_base(aux_image);
    uint32_t rebased_pointer = 0;
    assert(mom_process_read(main_process, aux_base + data_offset,
                            &rebased_pointer, sizeof(rebased_pointer)) ==
           MRC_OK);
    assert(rebased_pointer == (uint32_t)(aux_base + entry_offset));

    uint32_t bound_pointer = 0;
    assert(mom_process_read(main_process, symbol_pointer->address,
                            &bound_pointer, sizeof(bound_pointer)) == MRC_OK);
    mom_symbol_t exported = {0};
    int found_export = 0;
    for (size_t i = 0; i < mom_macho_symbol_count(aux_image); i++) {
        mom_symbol_t candidate = {0};
        assert(mom_macho_symbol_at(aux_image, i, &candidate) == MRC_OK);
        if (strcmp(candidate.name, "_shim_value") == 0 &&
            (candidate.type & 0x0e) == 0x0e) {
            exported = candidate;
            found_export = 1;
            break;
        }
    }
    assert(found_export);
    uint64_t shim_slide = aux_base - mom_macho_preferred_base(aux_image);
    assert(bound_pointer == (uint32_t)(exported.value + shim_slide));
    assert(mom_dyld_bound_symbols(dyld) >= 1);

    uint64_t range_base = 0;
    uint64_t range_size = 0;
    assert(mom_process_executable_range(main_process, aux_base, &range_base,
                                        &range_size));
    assert(range_base == aux_base);
    assert(range_size != 0);
    uint64_t segment_base, segment_size;
    assert(mom_process_aux_range_at(main_process, aux_base + entry_offset,
                                    &segment_base, &segment_size));
    assert(segment_base == aux_base && segment_size <= data_offset);
    assert(!mom_process_check_range(main_process, segment_base, segment_size, 1));
    assert(mom_process_aux_range_at(main_process, aux_base + data_offset,
                                    &segment_base, &segment_size));
    assert(mom_process_check_range(main_process, segment_base, segment_size, 1));

    uint64_t dynamic_handle = 0;
    assert(mom_dyld_dlopen(dyld, argv[3], 0, &dynamic_handle) == MRC_OK);
    assert(dynamic_handle != 0 && dynamic_handle != aux_base);
    uint64_t dynamic_symbol = 0;
    assert(mom_dyld_dlsym(dyld, dynamic_handle, "dynamic_marker",
                          &dynamic_symbol) == MRC_OK);
    assert(dynamic_symbol != 0);
    uint64_t legacy_symbol = 0;
    assert(mom_dyld_dlsym(dyld, UINT64_MAX - 1, "fwrite$UNIX2003",
                          &legacy_symbol) == MRC_OK);
    uint64_t expected_fwrite = 0;
    for (size_t i = 0; i < mom_macho_symbol_count(aux_image); i++) {
        mom_symbol_t candidate = {0};
        assert(mom_macho_symbol_at(aux_image, i, &candidate) == MRC_OK);
        if (strcmp(candidate.name, "_fwrite") == 0 &&
            (candidate.type & 0x0e) == 0x0e) {
            expected_fwrite = candidate.value + shim_slide;
            break;
        }
    }
    assert(expected_fwrite != 0 && legacy_symbol == expected_fwrite);
    assert(mom_process_executable_range(main_process, dynamic_symbol,
                                        &range_base, &range_size));
    assert(range_base <= dynamic_symbol);
    assert(dynamic_symbol < range_base + range_size);

    uint64_t again = 0;
    assert(mom_dyld_dlopen(dyld, argv[3], 0, &again) == MRC_OK);
    assert(again == dynamic_handle);
    uint32_t dso = 1;
    assert(mom_dyld_close_guest(dyld, again, &dso) == MRC_OK && dso == 0);
    assert(mom_dyld_close_guest(dyld, dynamic_handle, &dso) == MRC_OK);
    assert(dso == dynamic_handle);
    assert(mom_dyld_close_guest(dyld, dynamic_handle, &dso) == MRC_ERR_NOT_FOUND);
    assert(!dso);

    mom_dyld_destroy(dyld);
    assert(!mom_process_aux_range_at(main_process, aux_base, &segment_base, &segment_size));
    assert(!mom_process_check_range(main_process, aux_base, 1, 0));
    mom_process_destroy(main_process);
    mom_macho_close(aux_image);
    mom_macho_close(main_image);
    puts("mom_i386_shared_window: ok");
    return 0;
}
