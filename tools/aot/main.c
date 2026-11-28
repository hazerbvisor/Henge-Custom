#include "aot_profile.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int number(const char *s, uint64_t max, uint64_t *value) {
    if (!*s || *s == '-') return -1;
    char *end;
    errno = 0;
    uintmax_t n = strtoumax(s, &end, 0);
    if (errno || *end || n > max) return -1;
    *value = n;
    return 0;
}

static int compile_block(int argc, char **argv) {
    uint64_t va, flags;
    if (argc < 6 || argc - 5 > (int)HV_MAX_BLOCK_INSNS ||
        number(argv[3], UINT64_MAX, &va) || number(argv[4], 15, &flags))
        return -1;
    uint32_t code[HV_MAX_BLOCK_INSNS];
    for (int i = 5; i < argc; i++) {
        uint64_t word;
        if (number(argv[i], UINT32_MAX, &word)) return -1;
        code[i - 5] = (uint32_t)word;
    }
    HvPortableBlock image;
    if (hv_translate_portable(va, (uint32_t)flags, code, (uint32_t)(argc - 5), &image) != 0) {
        fprintf(stderr, "henge-aot: unsupported instruction or block context\n");
        return 1;
    }

    FILE *out = fopen(argv[2], "wb");
    if (!out) {
        perror(argv[2]);
        return 1;
    }
    HvAotWriter writer;
    int failed = hv_aot_write_begin(&writer, out, 1) ||
                 hv_aot_write_entry(&writer, va, (uint32_t)flags, code, &image) ||
                 hv_aot_write_end(&writer);
    if (fclose(out) != 0) failed = 1;
    if (failed) {
        fprintf(stderr, "henge-aot: could not write %s\n", argv[2]);
        return 1;
    }
    printf("Translated %u guest instructions into %u ARM64 words with %u relocations\n",
           image.ninsns, image.nhot + image.ncold, image.nrelocs);
    return 0;
}

static int compile_profile(int argc, char **argv) {
    if (argc < 4) return -1;
    long online = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned jobs = online < 1 ? 1 : online > 64 ? 64 : (unsigned)online;
    size_t budget = HV_AOT_DISK_DEFAULT;
    int compress = 0;
    for (int i = 4; i < argc; i++) {
        uint64_t value;
        if (strcmp(argv[i], "--compress") == 0) compress = 1;
        else if (strcmp(argv[i], "--jobs") == 0 && i + 1 < argc &&
                 number(argv[++i], 64, &value) == 0 && value) jobs = (unsigned)value;
        else if (strcmp(argv[i], "--max-mib") == 0 && i + 1 < argc &&
                 number(argv[++i], HV_AOT_DISK_MAX >> 20, &value) == 0 && value) budget = (size_t)value << 20;
        else return -1;
    }
    uint32_t count;
    HvProfileRecord *records = hv_profile_read(argv[2], &count);
    if (!records) {
        fprintf(stderr, "henge-aot: invalid or incompatible profile: %s\n", argv[2]);
        return 1;
    }
    int written = hv_aot_compile_profile(records, count, argv[3], budget, jobs, compress);
    free(records);
    if (written < 0) {
        fprintf(stderr, "henge-aot: could not write %s\n", argv[3]);
        return 1;
    }
    if (!written) {
        fprintf(stderr, "henge-aot: no eligible blocks fit the cache budget\n");
        return 1;
    }
    printf("Wrote %d portable blocks from %" PRIu32 " profile records\n", written, count);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "block") == 0) {
        int rc = compile_block(argc, argv);
        if (rc >= 0) return rc;
    }
    if (argc > 1 && strcmp(argv[1], "profile") == 0) {
        int rc = compile_profile(argc, argv);
        if (rc >= 0) return rc;
    }
    fprintf(stderr, "Usage: henge-aot block OUTPUT GUEST_VA FLAGS INSTRUCTION [INSTRUCTION ...]\n"
                    "       henge-aot profile INPUT OUTPUT [--jobs N] [--max-mib N] [--compress]\n");
    return 2;
}
