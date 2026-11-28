# Experimental portable translation

Henge's VM backend in `core/` uses a native ARM64-to-ARM64 translator. The separate Mac app loader under `tl/` does not use this cache.

## Translation lifecycle

1. `core/dispatch.c` checks pending requests and interrupts. `hv_mmu_fetch` resolves and checks instruction fetches through the current vCPU's software MMU and reports the physical address and the available instruction window.
2. The dispatcher looks in its per-vCPU front cache and the machine's block hash. Both depend on the guest virtual address, physical address, execution flags, and the code page generation. On a miss, Henge protects the physical page from untracked writes before decoding it.
3. `core/translate.c` uses the existing classifiers and operand and memory decoders. It emits hot instructions, cold paths, and a literal pool. The normal JIT can specialize against live RAM and branch-slot addresses. `hv_translate_place` allocates space and fixes up the split layout in the existing executable region.
4. `host/enter.S` loads guest registers and enters the native code using Henge's private register ABI. Runtime thunks restore the host calling convention before calling C. Software MMU fast paths and the C memory helper preserve the guest's address translation and memory access semantics. The dispatcher and sysreg and exception helpers handle state transitions and interrupts.
5. The dispatcher links eligible exits and fills per-vCPU indirect branch caches. `hv_invalidate_code` increments physical page generations and drops affected destinations on executable-page writes and DMA. Mapping changes retire TLB and indirect cache entries. A full region flush parks the vCPUs before reclaiming executable addresses.

## Portable blocks

The offline compiler calls the same emitter with a fixed configuration. The first version accepts arithmetic and SIMD, PC-relative instructions, regular branches, guest PAC operations, and loads and stores. It uses the existing memory helper and returns to the dispatcher at branch exits. System instructions, barriers and waits start a separate JIT block. Guest PC-relative values are tied to the recorded virtual address, so a guest slide is a cache miss. The live instruction fetch and page generation still govern physical identity and invalidation.

The cache carries relocations between hot and cold code and symbolic references to the exit and helper thunks. Placement resolves the latter into loads from the current `HvCpu` and patches relative displacements for the final JIT addresses. Neither host nor guest authentication keys are serialized. The iPadOS arm64 build uses the existing supported JIT mapping. The importer declines arm64e process builds pending verification of the signed thunk ABI.

Cache version 1 uses little-endian integers. Its 32-byte header contains the `HENGEAOT` magic and six 32-bit fields for format, translator ABI, target, configuration, entry count and reserved space. Each entry contains its 64-bit guest VA and instruction fingerprint, 32-bit CPU flags, guest instruction count, hot and cold word counts and relocation count, followed by the code words and 12-byte relocation records. A 64-bit FNV-1a checksum covers the file before its trailer. On install Henge re-emits the live guest instructions locally and checks every native word and relocation before using the imported code. The checksum detects accidental corruption. Local verification is what makes the external executable bytes safe to consume, and incurs runtime translation work.

## First correctness milestone

The ARM64 Termux test runs the actual dispatcher, translator and entry assembly. Its fixture covers PC-relative addressing, an MMU helper call, both conditional branch outcomes, JIT coexistence, a region flush and reinstall, changed guest instructions, and bad file integrity. The Linux test harness substitutes Mach timing and VM setup. The app continues to use its Apple executable mapping and instruction-cache maintenance.
