#include "aot_cache.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <zlib.h>

#ifndef HV_TRANSLATOR_BUILD
#define HV_TRANSLATOR_BUILD 0ull
#endif

#define FORMAT_VERSION 2u
#define HEADER_BYTES 40u
#define ENTRY_BYTES 36u
#define RELOC_BYTES 12u
#define CHECKSUM_BYTES 8u
#define ADDRESS_BITS 17u
#define ADDRESS_MASK ((1u << ADDRESS_BITS) - 1)
#define FNV_OFFSET UINT64_C(14695981039346656037)
#define FNV_PRIME UINT64_C(1099511628211)

static const uint8_t compressed_magic[8] = {'H', 'E', 'N', 'G', 'E', 'Z', '0', '1'};
static const uint8_t magic[8] = {'H', 'E', 'N', 'G', 'E', 'A', 'O', 'T'};

typedef struct {
    uint64_t va, fingerprint;
    uint32_t flags, ninsns, nhot, ncold, nrelocs;
    const uint8_t *guest, *words;
    uint8_t verified;
} Entry;

struct HvAotFile {
    uint8_t *bytes;
    size_t mapped_bytes;
    Entry *entries;
    uint32_t count;
    uint64_t addresses[(1u << ADDRESS_BITS) / 64u];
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
    put64(header + 32, HV_TRANSLATOR_BUILD);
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

size_t hv_aot_encode_entry(uint8_t *p, uint64_t va, uint32_t flags,
                           const uint32_t *guest, const HvPortableBlock *image) {
    Entry e = {.va = va, .flags = flags, .ninsns = image->ninsns,
               .nhot = image->nhot, .ncold = image->ncold, .nrelocs = image->nrelocs};
    if (!valid_shape(&e)) return 0;
    uint8_t *start = p;
    put64(p, va);
    put64(p + 8, hv_aot_guest_fingerprint(guest, e.ninsns));
    put32(p + 16, flags);
    put32(p + 20, e.ninsns);
    put32(p + 24, e.nhot);
    put32(p + 28, e.ncold);
    put32(p + 32, e.nrelocs);
    p += ENTRY_BYTES;
    for (uint32_t i = 0; i < e.ninsns; i++, p += 4)
        put32(p, guest[i]);
    for (uint32_t i = 0; i < e.nhot + e.ncold; i++, p += 4)
        put32(p, image->words[i]);
    for (uint32_t i = 0; i < e.nrelocs; i++, p += RELOC_BYTES) {
        put32(p, image->relocs[i].at);
        put32(p + 4, image->relocs[i].kind);
        put32(p + 8, image->relocs[i].target);
    }
    return (size_t)(p - start);
}

int hv_aot_write_encoded(HvAotWriter *w, const uint8_t *bytes, size_t size) {
    if (!w->remaining || !size || write_bytes(w, bytes, size) != 0) return -1;
    w->remaining--;
    return 0;
}

int hv_aot_write_entry(HvAotWriter *w, uint64_t va, uint32_t flags, const uint32_t *guest,
                       const HvPortableBlock *image) {
    uint8_t bytes[HV_AOT_MAX_ENTRY_BYTES];
    size_t size = hv_aot_encode_entry(bytes, va, flags, guest, image);
    return hv_aot_write_encoded(w, bytes, size);
}

int hv_aot_write_end(HvAotWriter *w) {
    uint8_t checksum[CHECKSUM_BYTES];
    put64(checksum, w->checksum);
    if (w->remaining) return -1;
    return fwrite(checksum, 1, sizeof checksum, w->stream) == sizeof checksum ? 0 : -1;
}

static int compare_address(const Entry *x, const Entry *y) {
    if (x->va != y->va) return x->va < y->va ? -1 : 1;
    if (x->flags != y->flags) return x->flags < y->flags ? -1 : 1;
    return 0;
}

static int compare(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    int order = compare_address(x, y);
    if (order) return order;
    if (x->ninsns != y->ninsns) return x->ninsns < y->ninsns ? -1 : 1;
    if (x->fingerprint != y->fingerprint) return x->fingerprint < y->fingerprint ? -1 : 1;
    return 0;
}

/* Most first-seen PCs have no disk entry. Two bits avoid searching the
   sorted index on those misses. Exact key and guest checks still follow. */
static uint64_t address_hash(uint64_t va, uint32_t flags) {
    uint64_t key = va ^ va >> 29 ^ (uint64_t)flags << 20;
    return key * UINT64_C(0x9e3779b97f4a7c15);
}

static void add_address(HvAotFile *file, const Entry *entry) {
    uint64_t hash = address_hash(entry->va, entry->flags);
    uint32_t a = (uint32_t)(hash >> (64 - ADDRESS_BITS));
    uint32_t b = (uint32_t)(hash >> 23) & ADDRESS_MASK;
    file->addresses[a >> 6] |= UINT64_C(1) << (a & 63);
    file->addresses[b >> 6] |= UINT64_C(1) << (b & 63);
}

static int maybe_has_address(const HvAotFile *file, uint64_t va, uint32_t flags) {
    uint64_t hash = address_hash(va, flags);
    uint32_t a = (uint32_t)(hash >> (64 - ADDRESS_BITS));
    uint32_t b = (uint32_t)(hash >> 23) & ADDRESS_MASK;
    return (file->addresses[a >> 6] >> (a & 63) & 1u) &&
           (file->addresses[b >> 6] >> (b & 63) & 1u);
}

static int parse(HvAotFile *file, size_t length, int local) {
    if (length < HV_AOT_OVERHEAD) return -1;
    const uint8_t *p = file->bytes, *end = p + length - CHECKSUM_BYTES;
    if (memcmp(p, magic, sizeof magic) || get32(p + 8) != FORMAT_VERSION ||
        get32(p + 12) != HV_PORTABLE_ABI || get32(p + 16) != HV_PORTABLE_TARGET_APPLE_ARM64 ||
        get32(p + 20) != HV_PORTABLE_CONFIG || get32(p + 28) ||
        get64(p + 32) != HV_TRANSLATOR_BUILD ||
        get64(end) != hash_bytes(FNV_OFFSET, p, (size_t)(end - p)))
        return -1;
    file->count = get32(p + 24);
    p += HEADER_BYTES;
    if (file->count > HV_AOT_MAX_ENTRIES || file->count > (size_t)(end - p) / (ENTRY_BYTES + 12)) return -1;
    if (!file->count) return p == end ? 0 : -1;
    file->entries = calloc(file->count, sizeof *file->entries);
    if (!file->entries) return -1;
    for (uint32_t i = 0; i < file->count; i++) {
        if ((size_t)(end - p) < ENTRY_BYTES) return -1;
        Entry *e = &file->entries[i];
        *e = (Entry){
            .va = get64(p), .fingerprint = get64(p + 8), .flags = get32(p + 16),
            .ninsns = get32(p + 20), .nhot = get32(p + 24), .ncold = get32(p + 28),
            .nrelocs = get32(p + 32), .guest = p + ENTRY_BYTES,
            .verified = local && HV_TRANSLATOR_BUILD != 0,
        };
        p += ENTRY_BYTES;
        if (!valid_shape(e)) return -1;
        uint32_t words = e->nhot + e->ncold;
        size_t guest_bytes = e->ninsns * 4u;
        size_t body = guest_bytes + words * 4u + e->nrelocs * RELOC_BYTES;
        if (body > (size_t)(end - p)) return -1;
        if (e->fingerprint != hash_bytes(FNV_OFFSET, p, guest_bytes)) return -1;
        e->words = p + guest_bytes;
        const uint8_t *r = e->words + words * 4;
        for (uint32_t j = 0; j < e->nrelocs; j++, r += RELOC_BYTES) {
            uint32_t kind = get32(r + 4), target = get32(r + 8);
            if (get32(r) >= words || kind < HV_RELOC_PCREL || kind > HV_RELOC_HELPER ||
                (kind == HV_RELOC_PCREL ? target >= words : target != 0))
                return -1;
        }
        add_address(file, e);
        p += body;
    }
    if (p != end) return -1;
    qsort(file->entries, file->count, sizeof *file->entries, compare);
    for (uint32_t i = 1; i < file->count; i++)
        if (compare(&file->entries[i - 1], &file->entries[i]) == 0) return -1;
    return 0;
}

int hv_aot_compress(FILE *source, FILE *destination) {
    long length = ftell(source);
    if (length < (long)HV_AOT_OVERHEAD || length > HV_AOT_DISK_MAX ||
        fseek(source, 0, SEEK_SET) != 0)
        return -1;
    uint8_t header[16];
    memcpy(header, compressed_magic, 8);
    put64(header + 8, (uint64_t)length);
    if (fwrite(header, 1, sizeof header, destination) != sizeof header) return -1;

    z_stream z = {0};
    if (deflateInit(&z, Z_BEST_SPEED) != Z_OK) return -1;
    uint8_t input[16384], output[16384];
    int status = Z_OK;
    int failed = 0;
    while (status != Z_STREAM_END && !failed) {
        z.next_in = input;
        z.avail_in = (uInt)fread(input, 1, sizeof input, source);
        if (ferror(source)) { failed = 1; break; }
        int mode = feof(source) ? Z_FINISH : Z_NO_FLUSH;
        do {
            z.next_out = output;
            z.avail_out = sizeof output;
            status = deflate(&z, mode);
            size_t have = sizeof output - z.avail_out;
            if ((status != Z_OK && status != Z_STREAM_END) ||
                fwrite(output, 1, have, destination) != have) {
                failed = 1;
                break;
            }
        } while (z.avail_in || (mode == Z_FINISH && status != Z_STREAM_END));
    }
    deflateEnd(&z);
    return failed ? -1 : 0;
}

static void release_bytes(HvAotFile *file) {
    if (file->mapped_bytes) munmap(file->bytes, file->mapped_bytes);
    else free(file->bytes);
    file->mapped_bytes = 0;
}

static int unpack(HvAotFile *file, size_t *size) {
    if (memcmp(file->bytes, compressed_magic, 8) != 0) return 0;
    uint64_t length = get64(file->bytes + 8);
    if (length < HV_AOT_OVERHEAD || length > HV_AOT_DISK_MAX) return -1;
    uint8_t *decoded = malloc((size_t)length);
    if (!decoded) return -1;
    uLongf want = (uLongf)length;
    uLong encoded = (uLong)(*size - 16);
    int result = uncompress2(decoded, &want, file->bytes + 16, &encoded);
    if (result != Z_OK || want != length || encoded != *size - 16) {
        free(decoded);
        return -1;
    }
    release_bytes(file);
    file->bytes = decoded;
    *size = (size_t)length;
    return 0;
}

static HvAotFile *open_cache(const char *path, size_t limit, int local) {
    FILE *stream = fopen(path, "rb");
    if (!stream) return NULL;
    long size = fseek(stream, 0, SEEK_END) == 0 ? ftell(stream) : -1;
    HvAotFile *file = NULL;
    if (size >= 16 && (size_t)size <= limit && (size_t)size <= HV_AOT_DISK_MAX &&
        fseek(stream, 0, SEEK_SET) == 0) {
        file = calloc(1, sizeof *file);
        if (file) {
            size_t decoded = (size_t)size;
            if (local) {
                /* The app atomically replaces or unlinks private files. Neither
                   operation can truncate the inode backing this mapping. */
                void *mapped = mmap(NULL, decoded, PROT_READ, MAP_PRIVATE, fileno(stream), 0);
                if (mapped != MAP_FAILED) {
                    file->bytes = mapped;
                    file->mapped_bytes = decoded;
                }
            }
            if (!file->bytes) {
                file->bytes = malloc(decoded);
                if (file->bytes && fread(file->bytes, 1, decoded, stream) != decoded) {
                    free(file->bytes);
                    file->bytes = NULL;
                }
            }
            if (!file->bytes || unpack(file, &decoded) != 0 || parse(file, decoded, local) != 0) {
                hv_aot_close(file);
                file = NULL;
            }
        }
    }
    fclose(stream);
    return file;
}

HvAotFile *hv_aot_open(const char *path, size_t limit) {
    return open_cache(path, limit, 0);
}

HvAotFile *hv_aot_open_private(const char *path, size_t limit) {
    return open_cache(path, limit, 1);
}

void hv_aot_close(HvAotFile *file) {
    if (!file) return;
    free(file->entries);
    release_bytes(file);
    free(file);
}

static void decode(const Entry *e, HvPortableBlock *image) {
    const uint8_t *p = e->words;
    for (uint32_t i = 0; i < e->nhot + e->ncold; i++, p += 4)
        image->words[i] = get32(p);
    for (uint32_t i = 0; i < e->nrelocs; i++, p += RELOC_BYTES)
        image->relocs[i] = (HvPortableReloc){get32(p), get32(p + 4), get32(p + 8)};
    image->ninsns = e->ninsns;
    image->nhot = e->nhot;
    image->ncold = e->ncold;
    image->nrelocs = e->nrelocs;
}

static int verify(const Entry *e, const uint32_t *guest, const HvPortableBlock *image) {
    HvPortableBlock expected;
    if (hv_translate_portable(e->va, e->flags, guest, e->ninsns, &expected) != 0 ||
        expected.ninsns != e->ninsns || expected.nhot != e->nhot ||
        expected.ncold != e->ncold || expected.nrelocs != e->nrelocs ||
        memcmp(image->words, expected.words, (e->nhot + e->ncold) * 4u) != 0)
        return -1;
    for (uint32_t i = 0; i < e->nrelocs; i++) {
        HvPortableReloc r = image->relocs[i], want = expected.relocs[i];
        if (r.at != want.at || r.kind != want.kind || r.target != want.target) return -1;
    }
    return 0;
}

/* Validate a staged external file before placing it in app-private storage. */
int hv_aot_verify_file(HvAotFile *file) {
    uint32_t guest[HV_MAX_BLOCK_INSNS];
    HvPortableBlock image;
    for (uint32_t i = 0; i < file->count; i++) {
        Entry *e = &file->entries[i];
        for (uint32_t j = 0; j < e->ninsns; j++) guest[j] = get32(e->guest + j * 4u);
        decode(e, &image);
        if (verify(e, guest, &image) != 0) return -1;
    }
    return 0;
}

int hv_aot_lookup(const HvAotFile *file, uint64_t va, uint32_t flags, const uint32_t *guest,
                  uint32_t avail, HvPortableBlock *image) {
    if (!maybe_has_address(file, va, flags)) return 0;
    Entry key = {.va = va, .flags = flags};
    uint32_t lo = 0, hi = file->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (compare_address(&file->entries[mid], &key) < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo == file->count || compare_address(&file->entries[lo], &key) != 0) return 0;
    uint32_t words[HV_MAX_BLOCK_INSNS];
    uint64_t prefixes[HV_MAX_BLOCK_INSNS + 1];
    uint32_t copied = 0;
    prefixes[0] = FNV_OFFSET;
    for (uint32_t i = lo; i < file->count && compare_address(&file->entries[i], &key) == 0; i++) {
        Entry *e = &file->entries[i];
        if (e->ninsns > avail) break; /* same address entries are ordered by instruction count */
        while (copied < e->ninsns) {
            uint8_t le[4];
            memcpy(&words[copied], guest + copied, 4);
            put32(le, words[copied]);
            prefixes[copied + 1] = hash_bytes(prefixes[copied], le, sizeof le);
            copied++;
        }
        if (prefixes[e->ninsns] != e->fingerprint) continue;
        uint32_t j = 0;
        while (j < e->ninsns && words[j] == get32(e->guest + j * 4u)) j++;
        if (j != e->ninsns) continue;
        decode(e, image);
        if (__atomic_load_n(&e->verified, __ATOMIC_RELAXED)) return 1;
        if (verify(e, words, image) == 0) {
            __atomic_store_n(&e->verified, 1, __ATOMIC_RELAXED);
            return 1;
        }
    }
    return -1;
}
