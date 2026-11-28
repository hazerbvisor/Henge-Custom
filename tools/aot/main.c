#include "aot_cache.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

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

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "block") == 0) {
        int rc = compile_block(argc, argv);
        if (rc >= 0) return rc;
    }
    fprintf(stderr, "Usage: henge-aot block OUTPUT GUEST_VA FLAGS INSTRUCTION [INSTRUCTION ...]\n");
    return 2;
}
