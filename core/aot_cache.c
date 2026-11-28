#include "aot_cache.h"

#include <stdlib.h>
#include <string.h>

#define FORMAT_VERSION 1u
#define HEADER_BYTES 32u
#define ENTRY_BYTES 36u
#define RELOC_BYTES 12u
#define CHECKSUM_BYTES 8u
#define FNV_OFFSET UINT64_C(14695981039346656037)
#define FNV_PRIME UINT64_C(1099511628211)

static const uint8_t magic[8] = {'H', 'E', 'N', 'G', 'E', 'A', 'O', 'T'};

typedef struct {
    uint64_t va, fingerprint;
    uint32_t flags, ninsns, nhot, ncold, nrelocs;
    const uint8_t *words;
} Entry;

struct HvAotFile {
    uint8_t *bytes;
    Entry *entries;
    uint32_t count;
};

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p) {
    return get32(p) | (uint64_t)get32(p + 4) << 32;
}

static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (i * 8));
}

static void put64(uint8_t *p, uint64_t v) {
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

static uint64_t hash_bytes(uint64_t hash, const uint8_t *bytes, size_t len) {
    for (size_t i = 0; i < len; i++) hash = (hash ^ bytes[i]) * FNV_PRIME;
    return hash;
}

uint64_t hv_aot_guest_fingerprint(const uint32_t *words, uint32_t count) {
    uint64_t hash = FNV_OFFSET;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t le[4];
        put32(le, words[i]);
        hash = hash_bytes(hash, le, sizeof le);
    }
    return hash;
}

static int write_bytes(HvAotWriter *w, const uint8_t *bytes, size_t size) {
    w->checksum = hash_bytes(w->checksum, bytes, size);
    return fwrite(bytes, 1, size, w->stream) == size ? 0 : -1;
}

int hv_aot_write_begin(HvAotWriter *w, FILE *stream, uint32_t count) {
    *w = (HvAotWriter){.stream = stream, .checksum = FNV_OFFSET, .remaining = count};
    uint8_t header[HEADER_BYTES] = {0};
    memcpy(header, magic, sizeof magic);
    put32(header + 8, FORMAT_VERSION);
    put32(header + 12, HV_PORTABLE_ABI);
    put32(header + 16, HV_PORTABLE_TARGET_APPLE_ARM64);
    put32(header + 20, HV_PORTABLE_CONFIG);
    put32(header + 24, count);
    return write_bytes(w, header, sizeof header);
}

static int valid_shape(const Entry *e) {
    uint32_t page_offset = e->va & ((1u << 14) - 1);
    return !(e->flags & ~15u) && !(e->va & 3) &&
           e->ninsns && e->ninsns <= HV_MAX_BLOCK_INSNS && page_offset + e->ninsns * 4 <= (1u << 14) &&
           e->nhot && !(e->nhot & 1) && !(e->ncold & 1) &&
           e->nhot <= HV_PORTABLE_MAX_WORDS && e->ncold <= HV_PORTABLE_MAX_WORDS - e->nhot &&
           e->nrelocs <= HV_PORTABLE_MAX_RELOCS;
}

int hv_aot_write_entry(HvAotWriter *w, uint64_t va, uint32_t flags, const uint32_t *guest,
                       const HvPortableBlock *image) {
    Entry e = {.va = va, .flags = flags, .ninsns = image->ninsns,
               .nhot = image->nhot, .ncold = image->ncold, .nrelocs = image->nrelocs};
    if (!w->remaining || !valid_shape(&e)) return -1;
    uint8_t header[ENTRY_BYTES];
    put64(header, va);
    put64(header + 8, hv_aot_guest_fingerprint(guest, e.ninsns));
    put32(header + 16, flags);
    put32(header + 20, e.ninsns);
    put32(header + 24, e.nhot);
    put32(header + 28, e.ncold);
    put32(header + 32, e.nrelocs);
    if (write_bytes(w, header, sizeof header) != 0) return -1;
    for (uint32_t i = 0; i < e.nhot + e.ncold; i++) {
        uint8_t word[4];
        put32(word, image->words[i]);
        if (write_bytes(w, word, sizeof word) != 0) return -1;
    }
    for (uint32_t i = 0; i < e.nrelocs; i++) {
        uint8_t reloc[RELOC_BYTES];
        put32(reloc, image->relocs[i].at);
        put32(reloc + 4, image->relocs[i].kind);
        put32(reloc + 8, image->relocs[i].target);
        if (write_bytes(w, reloc, sizeof reloc) != 0) return -1;
    }
    w->remaining--;
    return 0;
}

int hv_aot_write_end(HvAotWriter *w) {
    uint8_t checksum[CHECKSUM_BYTES];
    put64(checksum, w->checksum);
    if (w->remaining) return -1;
    return fwrite(checksum, 1, sizeof checksum, w->stream) == sizeof checksum ? 0 : -1;
}

static int compare(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    if (x->va != y->va) return x->va < y->va ? -1 : 1;
    if (x->flags != y->flags) return x->flags < y->flags ? -1 : 1;
    return 0;
}

static int parse(HvAotFile *file, size_t length) {
    const uint8_t *p = file->bytes, *end = p + length - CHECKSUM_BYTES;
    if (memcmp(p, magic, sizeof magic) || get32(p + 8) != FORMAT_VERSION ||
        get32(p + 12) != HV_PORTABLE_ABI || get32(p + 16) != HV_PORTABLE_TARGET_APPLE_ARM64 ||
        get32(p + 20) != HV_PORTABLE_CONFIG || get32(p + 28) ||
        get64(end) != hash_bytes(FNV_OFFSET, p, (size_t)(end - p)))
        return -1;
    file->count = get32(p + 24);
    p += HEADER_BYTES;
    if (file->count > (size_t)(end - p) / (ENTRY_BYTES + 8)) return -1;
    if (!file->count) return p == end ? 0 : -1;
    file->entries = calloc(file->count, sizeof *file->entries);
    if (!file->entries) return -1;
    for (uint32_t i = 0; i < file->count; i++) {
        if ((size_t)(end - p) < ENTRY_BYTES) return -1;
        Entry *e = &file->entries[i];
        *e = (Entry){
            .va = get64(p), .fingerprint = get64(p + 8), .flags = get32(p + 16),
            .ninsns = get32(p + 20), .nhot = get32(p + 24), .ncold = get32(p + 28),
            .nrelocs = get32(p + 32), .words = p + ENTRY_BYTES,
        };
        p += ENTRY_BYTES;
        if (!valid_shape(e)) return -1;
        size_t body = (e->nhot + e->ncold) * 4 + e->nrelocs * RELOC_BYTES;
        if (body > (size_t)(end - p)) return -1;
        p += body;
    }
    if (p != end) return -1;
    qsort(file->entries, file->count, sizeof *file->entries, compare);
    return 0;
}

HvAotFile *hv_aot_open(const char *path, size_t limit) {
    FILE *stream = fopen(path, "rb");
    if (!stream) return NULL;
    long size = fseek(stream, 0, SEEK_END) == 0 ? ftell(stream) : -1;
    HvAotFile *file = NULL;
    if (size >= (long)(HEADER_BYTES + CHECKSUM_BYTES) && (size_t)size <= limit &&
        fseek(stream, 0, SEEK_SET) == 0) {
        file = calloc(1, sizeof *file);
        if (file) {
            file->bytes = malloc((size_t)size);
            if (!file->bytes || fread(file->bytes, 1, (size_t)size, stream) != (size_t)size ||
                parse(file, (size_t)size) != 0) {
                hv_aot_close(file);
                file = NULL;
            }
        }
    }
    fclose(stream);
    return file;
}

void hv_aot_close(HvAotFile *file) {
    if (!file) return;
    free(file->entries);
    free(file->bytes);
    free(file);
}

static int verify(const Entry *e, const uint32_t *guest, HvPortableBlock *image) {
    HvPortableBlock expected;
    if (hv_translate_portable(e->va, e->flags, guest, e->ninsns, &expected) != 0 ||
        expected.ninsns != e->ninsns || expected.nhot != e->nhot ||
        expected.ncold != e->ncold || expected.nrelocs != e->nrelocs)
        return -1;
    const uint8_t *p = e->words;
    for (uint32_t i = 0; i < e->nhot + e->ncold; i++, p += 4) {
        image->words[i] = get32(p);
        if (image->words[i] != expected.words[i]) return -1;
    }
    for (uint32_t i = 0; i < e->nrelocs; i++, p += RELOC_BYTES) {
        HvPortableReloc r = {get32(p), get32(p + 4), get32(p + 8)};
        HvPortableReloc want = expected.relocs[i];
        if (r.at != want.at || r.kind != want.kind || r.target != want.target) return -1;
        image->relocs[i] = r;
    }
    image->ninsns = e->ninsns;
    image->nhot = e->nhot;
    image->ncold = e->ncold;
    image->nrelocs = e->nrelocs;
    return 1;
}

int hv_aot_lookup(const HvAotFile *file, uint64_t va, uint32_t flags, const uint32_t *guest,
                  uint32_t avail, HvPortableBlock *image) {
    Entry key = {.va = va, .flags = flags};
    uint32_t lo = 0, hi = file->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (compare(&file->entries[mid], &key) < 0) lo = mid + 1;
        else hi = mid;
    }
    int verdict = 0;
    for (uint32_t i = lo; i < file->count && compare(&file->entries[i], &key) == 0; i++) {
        const Entry *e = &file->entries[i];
        verdict = -1;
        if (e->ninsns > avail) continue;
        uint32_t words[HV_MAX_BLOCK_INSNS];
        memcpy(words, guest, e->ninsns * 4);
        if (hv_aot_guest_fingerprint(words, e->ninsns) == e->fingerprint &&
            verify(e, words, image) == 1)
            return 1;
    }
    return verdict;
}
