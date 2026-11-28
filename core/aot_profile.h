#ifndef HENGEVM_AOT_PROFILE_H
#define HENGEVM_AOT_PROFILE_H

#include "aot_cache.h"

#define HV_PROFILE_CAPACITY HV_AOT_MAX_ENTRIES

typedef struct HvProfile HvProfile;

typedef struct {
    uint64_t va, pa, target, nseen, first;
    uint32_t flags, ninsns;
    uint32_t words[HV_MAX_BLOCK_INSNS];
} HvProfileRecord;

HvProfile *hv_profile_create(void);
void hv_profile_destroy(HvProfile *profile);
void hv_profile_record(HvProfile *profile, uint64_t va, uint64_t pa, uint32_t flags,
                       const uint32_t *code, uint32_t ninsns);
HvProfileRecord *hv_profile_snapshot(HvProfile *profile, uint32_t *count);
int hv_profile_export(const HvProfileRecord *records, uint32_t count, const char *path);
HvProfileRecord *hv_profile_read(const char *path, uint32_t *count);

/* Input records may be reordered. Results have deterministic order and fit
   the byte budget. Returns the number written or -1 on an I/O error. */
int hv_aot_compile_profile(HvProfileRecord *records, uint32_t count, const char *path,
                           size_t budget, unsigned jobs, int compress);

#endif
