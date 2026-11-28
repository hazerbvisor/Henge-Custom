#ifndef HENGEVM_AOT_CACHE_H
#define HENGEVM_AOT_CACHE_H

#include "portable_block.h"

#include <stddef.h>
#include <stdio.h>

typedef struct HvAotFile HvAotFile;

typedef struct HvAotWriter {
    FILE *stream;
    uint64_t checksum;
    uint32_t remaining;
} HvAotWriter;

uint64_t hv_aot_guest_fingerprint(const uint32_t *words, uint32_t count);
int hv_aot_write_begin(HvAotWriter *writer, FILE *stream, uint32_t count);
int hv_aot_write_entry(HvAotWriter *writer, uint64_t va, uint32_t flags,
                       const uint32_t *guest, const HvPortableBlock *image);
int hv_aot_write_end(HvAotWriter *writer);

HvAotFile *hv_aot_open(const char *path, size_t limit);
void hv_aot_close(HvAotFile *file);

/* Verify the external bytes against local emission before they can enter JIT memory.
   Returns 1 for a verified image, 0 for a miss, and -1 for a failed verification. */
int hv_aot_lookup(const HvAotFile *file, uint64_t va, uint32_t flags, const uint32_t *guest,
                  uint32_t avail, HvPortableBlock *image);

#endif
