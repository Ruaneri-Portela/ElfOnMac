#include "mom/darwin.h"
#include "mom/engine.h"
#include "mom/macho.h"
#include "mom/process.h"

#include <assert.h>
#include <mach-o/nlist.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t find_symbol(mom_macho_t *image, const char *name) {
    for (size_t i = 0; i < mom_macho_symbol_count(image); i++) {
        mom_symbol_t symbol;
        if (mom_macho_symbol_at(image, i, &symbol) != MRC_OK) continue;
        if (!strcmp(symbol.name, name) && (symbol.type & N_TYPE) == N_SECT)
            return symbol.value;
    }
    return UINT64_MAX;
}

int main(int argc, char **argv) {
    assert(argc > 2);
    assert(setenv("MOM_FEXCORE_PATH", argv[2], 1) == 0);

    mom_macho_t *image = NULL;
    assert(mom_macho_open(argv[1], &image) == MRC_OK);
    mom_process_options_t options = {.apply_protections = 1};
    mom_process_t *process = NULL;
    assert(mom_process_create(image, &options, &process) == MRC_OK);
    uint64_t slide = mom_process_slide(process);
    uint64_t one = find_symbol(image, "_init_one");
    uint64_t two = find_symbol(image, "_init_two");
    uint64_t counter = find_symbol(image, "_counter");
    assert(one != UINT64_MAX && two != UINT64_MAX && counter != UINT64_MAX);
    mom_macho_close(image);

    mom_personality_config_t personality_config = {
        .guest_cpu_type = MOM_CPU_TYPE_X86_64,
        .install_stdio = 1,
        .virtual_pid = 1,
        .check_range = mom_process_check_range,
        .range_context = process,
    };
    mom_personality_t *personality = NULL;
    assert(mom_personality_create(&personality_config, &personality) == MRC_OK);

    mrc_execution_engine_t *engine =
        mom_engine_create(MOM_CPU_TYPE_X86_64, process);
    assert(engine != NULL);
    assert(engine->ops->kind == MRC_ENGINE_FEX);
    uint64_t entries[2] = {one + slide, two + slide};
    mom_engine_set_initializers(engine, entries, 2);

    mrc_guest_thread_t *thread = mom_guest_thread_create(personality);
    assert(thread != NULL);
    assert(engine->ops->initialize(engine->context) == MRC_OK);
    assert(engine->ops->create_thread(engine->context, thread) == MRC_OK);
    assert(engine->ops->run(engine->context, thread) == MRC_OK);

    uint32_t value = 0;
    assert(mom_process_read(process, counter + slide, &value, sizeof(value)) ==
           MRC_OK);
    assert(value == 2);

    mom_guest_thread_destroy(thread);
    mom_engine_destroy(engine);
    mom_personality_destroy(personality);
    mom_process_destroy(process);
    printf("mom_initializers: ok (counter=%u)\n", value);
    return 0;
}
