#include "aot_profile.h"
#include "classify.h"

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PROFILE_VERSION 1u
#define PROFILE_WAYS 4u
#define EARLY_SAMPLES 512u

struct HvProfile {
    pthread_mutex_t lock;
    uint64_t samples;
    HvProfileRecord table[HV_PROFILE_CAPACITY];
};

static FILE *temporary_file(const char *path, char **name) {
    size_t length = strlen(path) + sizeof ".tmp.XXXXXX";
    *name = malloc(length);
    if (!*name) return NULL;
    snprintf(*name, length, "%s.tmp.XXXXXX", path);
    int fd = mkstemp(*name);
    if (fd < 0) {
        free(*name);
        return NULL;
    }
    FILE *f = fdopen(fd, "w+b");
    if (!f) {
        close(fd);
        unlink(*name);
        free(*name);
    }
    return f;
}

static int replace_file(FILE *f, char *temp, const char *path, int failed) {
    if (!failed && (fflush(f) != 0 || fsync(fileno(f)) != 0)) failed = 1;
    if (fclose(f) != 0) failed = 1;
    if (!failed && rename(temp, path) != 0) failed = 1;
    if (failed) unlink(temp);
    free(temp);
    return failed ? -1 : 0;
}

HvProfile *hv_profile_create(void) {
    HvProfile *p = calloc(1, sizeof *p);
    if (p && pthread_mutex_init(&p->lock, NULL) != 0) {
        free(p);
        return NULL;
    }
    return p;
}

void hv_profile_destroy(HvProfile *p) {
    if (!p) return;
    pthread_mutex_destroy(&p->lock);
    free(p);
}

static uint64_t branch_target(uint64_t pc, uint32_t insn) {
    if (hv_classify(insn) != HV_INSN_BRANCH) return 0;
    uint32_t bits = 19, imm = insn >> 5;
    if ((insn & 0x7c000000) == 0x14000000) bits = 26, imm = insn;
    else if ((insn & 0x7e000000) == 0x36000000) bits = 14;
    uint32_t sign = 1u << (bits - 1);
    int64_t delta = (int64_t)(((imm & (sign * 2 - 1)) ^ sign)) - sign;
    return pc + (uint64_t)(delta * 4);
}

void hv_profile_record(HvProfile *p, uint64_t va, uint64_t pa, uint32_t flags,
                       const uint32_t *code, uint32_t ninsns) {
    if (!ninsns || ninsns > HV_MAX_BLOCK_INSNS) return;
    uint64_t key = hv_aot_guest_fingerprint(code, ninsns) ^ va ^ (uint64_t)flags << 44;
    uint32_t set = (uint32_t)(key * UINT64_C(0x9e3779b97f4a7c15) >> 53);
    HvProfileRecord *slot = &p->table[set * PROFILE_WAYS];
    pthread_mutex_lock(&p->lock);
    p->samples++;
    HvProfileRecord *victim = NULL;
    for (uint32_t i = 0; i < PROFILE_WAYS; i++, slot++) {
        if (slot->ninsns == ninsns && slot->va == va && slot->flags == flags &&
            memcmp(slot->words, code, ninsns * sizeof *code) == 0) {
            slot->nseen++;
            slot->pa = pa;
            pthread_mutex_unlock(&p->lock);
            return;
        }
        if (!slot->ninsns || (slot->first > EARLY_SAMPLES && (!victim || slot->nseen < victim->nseen)))
            victim = slot;
    }
    if (victim) {
        uint64_t count = victim->nseen + 1;
        *victim = (HvProfileRecord){
            .va = va, .pa = pa, .flags = flags, .ninsns = ninsns,
            .first = p->samples, .nseen = count,
            .target = branch_target(va + 4ull * (ninsns - 1), code[ninsns - 1]),
        };
        memcpy(victim->words, code, ninsns * sizeof *code);
    }
    pthread_mutex_unlock(&p->lock);
}

HvProfileRecord *hv_profile_snapshot(HvProfile *p, uint32_t *count) {
    *count = 0;
    if (!p) return NULL;
    HvProfileRecord *copy = malloc(sizeof p->table);
    if (!copy) return NULL;
    pthread_mutex_lock(&p->lock);
    for (uint32_t i = 0; i < HV_PROFILE_CAPACITY; i++)
        if (p->table[i].ninsns) copy[(*count)++] = p->table[i];
    pthread_mutex_unlock(&p->lock);
    return copy;
}

int hv_profile_export(const HvProfileRecord *records, uint32_t count, const char *path) {
    if (!records) return -1;
    char *temp;
    FILE *f = temporary_file(path, &temp);
    if (!f) return -1;
    fprintf(f, "HENGEPROFILE %u %u %u %u\n", PROFILE_VERSION, HV_PORTABLE_ABI,
            HV_PORTABLE_TARGET_APPLE_ARM64, HV_PORTABLE_CONFIG);
    for (uint32_t i = 0; i < count; i++) {
        const HvProfileRecord *r = &records[i];
        fprintf(f, "%016" PRIx64 " %016" PRIx64 " %016" PRIx64 " %" PRIu64 " %" PRIu64 " %u %u",
                r->va, r->pa, r->target, r->nseen, r->first, r->flags, r->ninsns);
        for (uint32_t j = 0; j < r->ninsns; j++) fprintf(f, " %08" PRIx32, r->words[j]);
        fputc('\n', f);
    }
    return replace_file(f, temp, path, ferror(f));
}

static int read_number(char **line, int base, uint64_t max, uint64_t *value) {
    if ((**line < '0' || **line > '9') && (base != 16 ||
        ((**line < 'a' || **line > 'f') && (**line < 'A' || **line > 'F')))) return -1;
    char *end;
    errno = 0;
    uintmax_t n = strtoumax(*line, &end, base);
    if (errno || end == *line || n > max || (*end != ' ' && *end != '\n')) return -1;
    *value = (uint64_t)n;
    *line = *end == ' ' ? end + 1 : end;
    return 0;
}

static int parse_record(char *line, HvProfileRecord *r) {
    uint64_t flags, count;
    if (read_number(&line, 16, UINT64_MAX, &r->va) ||
        read_number(&line, 16, UINT64_MAX, &r->pa) ||
        read_number(&line, 16, UINT64_MAX, &r->target) ||
        read_number(&line, 10, UINT64_MAX, &r->nseen) ||
        read_number(&line, 10, UINT64_MAX, &r->first) ||
        read_number(&line, 10, 15, &flags) ||
        read_number(&line, 10, HV_MAX_BLOCK_INSNS, &count) ||
        !count || (r->va & 3))
        return -1;
    r->flags = (uint32_t)flags;
    r->ninsns = (uint32_t)count;
    for (uint32_t i = 0; i < r->ninsns; i++) {
        uint64_t word;
        if (read_number(&line, 16, UINT32_MAX, &word)) return -1;
        r->words[i] = (uint32_t)word;
    }
    return strcmp(line, "\n") == 0 ? 0 : -1;
}

HvProfileRecord *hv_profile_read(const char *path, uint32_t *count) {
    *count = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    HvProfileRecord *records = calloc(HV_PROFILE_CAPACITY, sizeof *records);
    char line[256 + HV_MAX_BLOCK_INSNS * 9];
    char header[64];
    snprintf(header, sizeof header, "HENGEPROFILE %u %u %u %u\n", PROFILE_VERSION, HV_PORTABLE_ABI,
             HV_PORTABLE_TARGET_APPLE_ARM64, HV_PORTABLE_CONFIG);
    int failed = !records || !fgets(line, sizeof line, f) || strcmp(line, header) != 0;
    while (!failed && fgets(line, sizeof line, f)) {
        if (*count == HV_PROFILE_CAPACITY || parse_record(line, &records[*count]) != 0) failed = 1;
        else (*count)++;
    }
    if (ferror(f)) failed = 1;
    fclose(f);
    if (!failed) return records;
    free(records);
    return NULL;
}

static int priority(const void *a, const void *b) {
    const HvProfileRecord *x = a, *y = b;
    int early_x = x->first <= EARLY_SAMPLES, early_y = y->first <= EARLY_SAMPLES;
    if (early_x != early_y) return early_y - early_x;
    if ((x->flags & 1u) != (y->flags & 1u)) return (y->flags & 1u) ? 1 : -1;
    if (x->nseen != y->nseen) return x->nseen > y->nseen ? -1 : 1;
    if (x->first != y->first) return x->first < y->first ? -1 : 1;
    if (x->va != y->va) return x->va < y->va ? -1 : 1;
    if (x->flags != y->flags) return x->flags < y->flags ? -1 : 1;
    if (x->ninsns != y->ninsns) return x->ninsns < y->ninsns ? -1 : 1;
    for (uint32_t i = 0; i < x->ninsns; i++)
        if (x->words[i] != y->words[i]) return x->words[i] < y->words[i] ? -1 : 1;
    return 0;
}

typedef struct {
    uint8_t *bytes;
    size_t size;
    uint64_t key;
} Compiled;

typedef struct {
    const HvProfileRecord *records;
    Compiled *compiled;
    uint32_t count, next;
    int failed;
} Compiler;

static void *compile_records(void *opaque) {
    Compiler *c = opaque;
    HvPortableBlock image;
    uint8_t encoded[HV_AOT_MAX_ENTRY_BYTES];
    for (;;) {
        uint32_t i = __atomic_fetch_add(&c->next, 1, __ATOMIC_RELAXED);
        if (i >= c->count || __atomic_load_n(&c->failed, __ATOMIC_RELAXED)) break;
        const HvProfileRecord *r = &c->records[i];
        if (hv_translate_portable(r->va, r->flags, r->words, r->ninsns, &image) != 0) continue;
        size_t size = hv_aot_encode_entry(encoded, r->va, r->flags, r->words, &image);
        if (!size) continue;
        Compiled *out = &c->compiled[i];
        out->bytes = malloc(size);
        if (!out->bytes) {
            __atomic_store_n(&c->failed, 1, __ATOMIC_RELAXED);
            break;
        }
        memcpy(out->bytes, encoded, size);
        out->size = size;
        out->key = (r->va ^ hv_aot_guest_fingerprint(r->words, image.ninsns) ^ (uint64_t)r->flags << 48);
    }
    return NULL;
}

static int select_entries(Compiled *images, uint32_t count, size_t budget) {
    /* At most 8192 records. An open-addressed index avoids writing multiple
       copies of the same block when profiling sees multiple physical mappings. */
    Compiled *seen[HV_PROFILE_CAPACITY * 2] = {0};
    size_t used = HV_AOT_OVERHEAD;
    int selected = 0;
    for (uint32_t i = 0; i < count; i++) {
        Compiled *out = &images[i];
        if (!out->size) continue;
        uint32_t at = (uint32_t)(out->key * UINT64_C(0x9e3779b97f4a7c15) >> 50);
        while (seen[at] && (seen[at]->key != out->key || seen[at]->size != out->size ||
                           memcmp(seen[at]->bytes, out->bytes, out->size) != 0))
            at = (at + 1) % (HV_PROFILE_CAPACITY * 2);
        if (seen[at] || out->size > budget - used) {
            out->size = 0;
            continue;
        }
        seen[at] = out;
        used += out->size;
        selected++;
    }
    return selected;
}

int hv_aot_compile_profile(HvProfileRecord *records, uint32_t count, const char *path,
                           size_t budget, unsigned jobs, int compress) {
    if (count > HV_PROFILE_CAPACITY || budget < HV_AOT_OVERHEAD || budget > HV_AOT_DISK_MAX) return -1;
    qsort(records, count, sizeof *records, priority);
    Compiled *images = calloc(count ? count : 1, sizeof *images);
    if (!images) return -1;
    Compiler compiler = {.records = records, .compiled = images, .count = count};
    pthread_t threads[63];
    unsigned started = 0;
    while (started + 1 < jobs && started < sizeof threads / sizeof threads[0] && started + 1 < count) {
        if (pthread_create(&threads[started], NULL, compile_records, &compiler) != 0) break;
        started++;
    }
    compile_records(&compiler);
    for (unsigned i = 0; i < started; i++) pthread_join(threads[i], NULL);

    int selected = compiler.failed ? -1 : select_entries(images, count, budget);
    char *temp;
    FILE *f = selected > 0 ? temporary_file(path, &temp) : NULL;
    if (selected > 0 && !f) selected = -1;
    if (f) {
        HvAotWriter writer;
        int failed = hv_aot_write_begin(&writer, f, (uint32_t)selected);
        for (uint32_t i = 0; !failed && i < count; i++)
            if (images[i].size) failed = hv_aot_write_encoded(&writer, images[i].bytes, images[i].size);
        if (!failed) failed = hv_aot_write_end(&writer);
        if (!failed && compress) {
            char *packed_name;
            FILE *packed = temporary_file(path, &packed_name);
            if (packed) {
                long raw_length = ftell(f);
                if (hv_aot_compress(f, packed) == 0 && ftell(packed) < raw_length) {
                    fclose(f);
                    unlink(temp);
                    free(temp);
                    f = packed;
                    temp = packed_name;
                } else {
                    fclose(packed);
                    unlink(packed_name);
                    free(packed_name);
                }
            }
        }
        if (replace_file(f, temp, path, failed) != 0) selected = -1;
    }
    for (uint32_t i = 0; i < count; i++) free(images[i].bytes);
    free(images);
    return selected;
}
