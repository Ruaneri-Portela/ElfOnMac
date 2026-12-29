/* Adapted from JacksonDam/32Silicon src/fixes/source_shaders.c at 71eb56bd.
 * Copyright (c) 2026 Jackson Dam. MIT: docs/licenses/32Silicon.md. */
static const struct source_variant {
    const char *name;
    uint16_t old_count, new_count, stride, fog_states;
} source_variants[] = {
    {"cable_ps20b", 4, 6, 1, 2},
    {"compositor_ps20b", 1, 2, 1, 2},
    {"decalmodulate_ps20b", 2, 3, 1, 2},
    {"decalmodulate_ps30", 2, 3, 1, 2},
    {"eye_refract_ps20b", 10, 30, 10, 1},
    {"eye_refract_ps30", 10, 30, 10, 1},
    {"eyes_flashlight_ps20b", 4, 6, 1, 2},
    {"eyes_flashlight_ps30", 4, 6, 1, 2},
    {"eyes_ps20b", 4, 6, 2, 2},
    {"eyes_ps30", 4, 6, 2, 2},
    {"lightmappedgeneric_decal_ps20b", 2, 3, 1, 2},
    {"lightmappedgeneric_ps20b", 96, 288, 8, 2},
    {"refract_ps20b", 4, 6, 1, 2},
    {"skin_ps20b", 160, 240, 2, 2},
    {"skin_ps30", 160, 240, 2, 2},
    {"sprite_ps20b", 4, 6, 2, 2},
    {"teeth_bump_ps20b", 40, 60, 1, 2},
    {"teeth_bump_ps30", 40, 60, 1, 2},
    {"teeth_flashlight_ps20b", 4, 6, 1, 2},
    {"teeth_flashlight_ps30", 4, 6, 1, 2},
    {"teeth_ps20b", 4, 6, 1, 2},
    {"teeth_ps30", 4, 6, 1, 2},
    {"vertexlit_and_unlit_generic_bump_ps20b", 20, 60, 1, 1},
    {"vertexlit_and_unlit_generic_bump_ps30", 20, 60, 1, 1},
    {"vertexlit_and_unlit_generic_ps20b", 24, 72, 1, 1},
    {"vertexlit_and_unlit_generic_ps30", 24, 72, 1, 1},
    {"water_ps20b", 4, 6, 1, 2},
    {"watercheap_ps20b", 4, 6, 2, 2},
    {"windowimposter_ps20b", 2, 3, 1, 2},
};

/* Before loading, convert the static index. After loading, restore that index
 * and place the legacy dynamic variants first, retaining every allocation. */
static int source_shader_call(mom_process_t *process, const uint64_t args[8]) {
    uint32_t *lookup = bridge_pointer(process, args[0], 24, 1);
    if (!lookup || (args[0] & 3)) return 0;
    size_t count = sizeof(source_variants) / sizeof(source_variants[0]);
    if (!args[2]) {
        char *name = guest_string_copy(process, args[1], NULL);
        if (!name) return 0;
        size_t i = 0;
        while (i < count && strcasecmp(name, source_variants[i].name)) ++i;
        free(name);
        if (i == count) return 0;
        const struct source_variant *v = &source_variants[i];
        uint64_t index = lookup[1] / v->old_count;
        if (lookup[1] % v->old_count || index * v->new_count > UINT32_MAX) return 0;
        lookup[1] = index * v->new_count;
        return (int)i + 1;
    }
    if (args[2] > count) return 0;
    const struct source_variant *v = &source_variants[args[2] - 1];
    lookup[1] = args[1];
    if (lookup[2] != v->new_count) {
        memset(lookup + 2, 0, 16);
        return 1; /* Retry the guest loader with the original index. */
    }
    uint16_t order[288];
    bool used[288] = {0};
    unsigned group = v->stride * v->fog_states;
    unsigned n = 0;
    for (; n < v->old_count; ++n) {
        order[n] = n % group + (n / group) * 3 * v->stride;
        used[order[n]] = true;
    }
    for (unsigned i = 0; i < v->new_count; ++i)
        if (!used[i]) order[n++] = i;
    for (unsigned field = 3; field <= 4; ++field) {
        if (!lookup[field]) continue;
        size_t stride = field == 3 ? 4 : 28;
        uint8_t *data = bridge_pointer(process, lookup[field], n * stride, 1);
        if (!data) continue;
        uint8_t copy[288 * 28];
        memcpy(copy, data, n * stride);
        for (unsigned i = 0; i < n; ++i)
            memcpy(data + i * stride, copy + order[i] * stride, stride);
    }
    return 0;
}
