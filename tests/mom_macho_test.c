#include "mom/macho.h"

#include <assert.h>
#include <errno.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put32be(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static void test_fat(const char *path, uint32_t cpu_type) {
    FILE *file = fopen(path, "rb");
    assert(file);
    assert(fseek(file, 0, SEEK_END) == 0);
    long thin_size = ftell(file);
    assert(thin_size > 0);
    rewind(file);
    uint8_t *thin = malloc((size_t)thin_size);
    assert(thin);
    assert(fread(thin, 1, (size_t)thin_size, file) == (size_t)thin_size);
    fclose(file);

    mom_macho_options_t wrong_thin = {
        .required_cpu_type = cpu_type ^ 0x01000000u,
    };
    mom_macho_t *image = NULL;
    assert(mom_macho_parse(thin, (size_t)thin_size, &wrong_thin, &image) ==
           MRC_ERR_NOT_FOUND);
    assert(image == NULL);

    enum { SLICE_OFFSET = 4096 };
    size_t total = SLICE_OFFSET + (size_t)thin_size;
    uint8_t *fat = calloc(1, total);
    assert(fat);
    put32be(fat, 0xcafebabe); /* FAT_MAGIC */
    put32be(fat + 4, 1);      /* nfat_arch */
    put32be(fat + 8, cpu_type);
    put32be(fat + 12, 0);
    put32be(fat + 16, SLICE_OFFSET);
    put32be(fat + 20, (uint32_t)thin_size);
    put32be(fat + 24, 12);
    memcpy(fat + SLICE_OFFSET, thin, (size_t)thin_size);
    free(thin);

    assert(mom_macho_parse(fat, total, NULL, &image) == MRC_OK);
    assert(mom_macho_is_fat(image));
    assert(mom_macho_cpu_type(image) == cpu_type);
    assert(mom_macho_segment_count(image) > 0);
    uint64_t entry = 0;
    assert(mom_macho_entry_address(image, 0, &entry) == MRC_OK);
    mom_macho_close(image);

    mom_macho_options_t required = {.required_cpu_type = cpu_type ^ 0x01000000u};
    image = NULL;
    assert(mom_macho_parse(fat, total, &required, &image) == MRC_ERR_NOT_FOUND);
    assert(image == NULL);

    mom_macho_options_t wanted = {.required_cpu_type = cpu_type};
    assert(mom_macho_parse(fat, total, &wanted, &image) == MRC_OK);
    mom_macho_close(image);
    free(fat);
}

int main(int argc, char **argv) {
    assert(argc > 0 && argv[0]);
    mom_macho_t *image = NULL;
    assert(mom_macho_open(argv[0], &image) == MRC_OK);
    assert(image != NULL);
    assert(mom_macho_cpu_type(image) != 0);
    assert(mom_macho_file_type(image) == 2); /* MH_EXECUTE */
    assert(mom_macho_segment_count(image) > 0);
    assert(mom_macho_segment_named(image, "__TEXT") != NULL);
    assert(mom_macho_segment_named(image, "__LINKEDIT") != NULL);
    assert(mom_macho_segment_named(image, "__PAGEZERO") != NULL);
    assert(mom_macho_dylib_count(image) > 0);
    assert(mom_macho_dylib_at(image, 0) != NULL);
    assert(mom_macho_dylinker(image) != NULL);
    uint32_t self_cpu = mom_macho_cpu_type(image);
    uint64_t entry = 0;
    assert(mom_macho_entry_address(image, 0, &entry) == MRC_OK);
    assert(entry != 0);
    assert(mom_macho_entry_address(image, UINT64_MAX, &entry) == MRC_ERR_RANGE);
    uint32_t magic = 0;
    assert(mom_macho_read(image, 0, &magic, sizeof(magic)) == MRC_OK);
    assert(magic == 0xfeedfacfu || magic == 0xfeedfaceu);
    assert(mom_macho_read(image, 0, &magic, 4) == MRC_OK);
    mom_macho_close(image);

    /* Truncated and garbage inputs must fail cleanly. */
    uint8_t garbage[64];
    memset(garbage, 0xa5, sizeof(garbage));
    image = NULL;
    assert(mom_macho_parse(garbage, sizeof(garbage), NULL, &image) != MRC_OK);
    assert(image == NULL);
    const uint8_t magic_only[8] = {0xcf, 0xfa, 0xed, 0xfe, 0, 0, 0, 0};
    assert(mom_macho_parse(magic_only, sizeof(magic_only), NULL, &image) != MRC_OK);
    assert(image == NULL);

    char empty[] = "/tmp/mom-empty-XXXXXX";
    int fd = mkstemp(empty);
    assert(fd >= 0);
    assert(close(fd) == 0);
    errno = 0;
    assert(mom_macho_open(empty, &image) == MRC_ERR_INVALID);
    assert(image == NULL);
    assert(unlink(empty) == 0);
    assert(mom_macho_open("/tmp", &image) == MRC_ERR_INVALID);
    assert(image == NULL);

    test_fat(argv[0], self_cpu);
    printf("mom_macho: ok\n");
    return 0;
}
