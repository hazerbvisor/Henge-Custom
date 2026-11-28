#ifndef HENGEVM_PORTABLE_BLOCK_H
#define HENGEVM_PORTABLE_BLOCK_H

#include <stdint.h>

/* The Apple arm64 VM block ABI. Change this when the emitter, guest-state
   layout, available CPU features or helper contracts change incompatibly. */
#define HV_PORTABLE_ABI 1u
#define HV_PORTABLE_TARGET_APPLE_ARM64 1u
#define HV_PORTABLE_CONFIG 1u /* split code, dispatcher exits, helper-based memory */
#define HV_PORTABLE_MAX_WORDS 4096u
#define HV_PORTABLE_MAX_RELOCS 512u
#define HV_MAX_BLOCK_INSNS 128u

enum {
    HV_RELOC_PCREL = 1,
    HV_RELOC_EXIT,
    HV_RELOC_HELPER,
};

typedef struct HvPortableReloc {
    uint32_t at;      /* word index in the combined hot/cold image */
    uint32_t kind;
    uint32_t target;  /* word index for PCREL, zero for a runtime symbol */
} HvPortableReloc;

typedef struct HvPortableBlock {
    uint32_t ninsns, nhot, ncold, nrelocs;
    uint32_t words[HV_PORTABLE_MAX_WORDS]; /* hot, cold, then cold literal pool */
    HvPortableReloc relocs[HV_PORTABLE_MAX_RELOCS];
} HvPortableBlock;

/* Emit using Henge's normal instruction translator with the portable configuration.
   Returns -1 if the first instruction or context is outside that configuration. */
int hv_translate_portable(uint64_t va, uint32_t flags, const uint32_t *code,
                          uint32_t avail, HvPortableBlock *out);

#endif
