# Experimental portable translation

Henge's VM backend in `core/` uses its existing ARM64-to-ARM64 translator. This cache applies to the VM backend. The Mac app loader under `tl/` has its own execution path.

## Translation lifecycle

1. `core/dispatch.c` checks pending requests and interrupts. `hv_mmu_fetch` resolves instruction fetches through the current vCPU's software MMU and returns the physical address and contiguous instruction window.
2. The dispatcher checks its per-vCPU front cache and the machine's block hash using the guest VA, PA, execution flags, and physical page generation. On a miss it protects the page from untracked writes before reading the instructions. In the experimental modes, it checks the imported and persistent caches before calling the stock JIT.
3. `core/translate.c` uses the existing instruction, register operand and memory decoders. It emits hot instructions, cold paths, and a literal pool. The stock JIT can specialize against live RAM and branch-slot addresses. The portable configuration uses guest addresses and symbolic helper references. Both use the same JIT region and placement allocator.
4. `host/enter.S` loads guest registers and enters native code using Henge's private register ABI. Its thunks restore the host calling convention before calling C. Software MMU fast paths and memory helpers handle guest memory access, and the dispatcher and system helpers service exceptions and interrupts.
5. The stock JIT links eligible exits and fills the indirect branch caches. An imported block can be a normal lookup or chaining target. Its own exits return to the dispatcher. Code writes and DMA bump page generations and retire affected destinations. TLB invalidation and address-space changes retire mappings and cached branch targets. A full region flush parks the vCPUs before reclaiming executable addresses.

## Portable blocks and trust

The portable configuration supports ordinary ALU and SIMD operations, PC-relative instructions, regular branches, guest PAC lowering, and decoded ordinary loads and stores. Memory accesses use Henge's existing software MMU helper. System instructions, barriers, waits, ordered loads and stores, exclusives, and atomics run through the stock JIT. This avoids changing their native lowering and memory ordering.

The block records an exact guest VA and execution flags for EL, FP enable, SPSel and PAN. Live fetch permissions and exact instruction words must match before Henge installs a block. A guest ASLR slide therefore misses the cache. The same VA and instructions can match after a physical remap because generated code resolves guest data addresses at runtime. Host ASLR is handled by resolving helper references to fields of the current `HvCpu` and applying relative hot/cold displacements at final placement. The installation path uses the app's existing executable-memory grant and instruction-cache synchronization. The current app uses an arm64 process ABI. Native arm64e process builds decline the cache pending verification of the signed thunk ABI.

Cache format 2 has a 40-byte little-endian header. It contains the `HENGEAOT` magic, 32-bit format, translator ABI, target, configuration, count and reserved fields, and a 64-bit build fingerprint derived from the CPU engine and entry ABI sources. Each entry has a 64-bit guest VA and instruction fingerprint, followed by 32-bit flags, guest instruction count, hot and cold word counts, and relocation count. The payload contains guest words, native words and 12-byte relocation records. Each relocation encodes a word index, a type and a word target or a zero reserved field for a runtime symbol. It contains no reusable host pointers.

The file ends with a 64-bit FNV-1a checksum. A compressed file starts with `HENGEZ01`, an uncompressed length, and a zlib stream enclosing the complete cache. Readers cap both sizes before allocation. The checksum detects storage corruption. When the app stages an external file, it regenerates and compares every translation and relocation before moving the validated file into its private directory. Local persistence writes to a separate private file. Subsequent boots check file compatibility and integrity, then compare live guest instructions before installation. Imported native code is never accepted from a public storage path on the private-cache fast path.

## Profiling and persistence

Henge records the first 512 dispatcher entries per vCPU and samples every 64th entry after that into a bounded table. A profile contains the observed guest VA and PA, block flags, instruction words, terminal direct branch target when present, and a frequency estimate. It omits guest files, process names, and translation tables. Chained blocks that bypass the dispatcher are underrepresented. The compiler ranks early samples first, then EL1 blocks, then observed frequency. Kernel and bootloader prioritization is approximate. App and system service coverage depends on the training workload.

The shutdown worker serializes a bounded, deduplicated cache after the guest stops. It creates a new cache from the latest session's samples and retains higher-ranked blocks under the disk limit. It writes a temporary file, flushes it, and replaces the previous cache by rename. A damaged or incompatible file falls back to JIT and the persistent cache can be rebuilt on the next stop. The disk limit applies to saved caches. The active code uses the existing shared executable region and its flush policy.

## Measurements and device procedure

On the ARM64 Termux host, five measured runs after one warmup compiled 8,192 synthetic 32-instruction blocks. The cache was byte-identical across worker counts and occupied 3,932,208 bytes.

| Workers | Median | Range |
| ---: | ---: | ---: |
| 1 | 39.5 ms | 37.9–40.9 ms |
| 8 | 37.0 ms | 35.5–38.1 ms |

These are offline compile, parse and serialization timings. Measure your own host with `python3 tools/aot/benchmark.py offline`. Device timings for macOS boot, Finder, application launch and sustained workloads remain unmeasured.

Use the same guest image, RAM, vCPU count, display settings, executable budget and thermal conditions across trials. Disable Instant Resume and enable **Display translation statistics** so boot and CPU counters are available.

| Scenario | Preparation |
| --- | --- |
| `jit-cold` | Standard JIT, first trial after starting Henge and before running the guest. |
| `jit-warm` | Standard JIT, stop the guest and run it again in the same Henge launch. |
| `persistent` | Complete one training boot and clean stop in Persistent JIT Cache mode, then measure the subsequent boot. |
| `hybrid` | Import an externally compiled profile cache and start with the same guest snapshot and workload. |

Henge's existing Autopilot accepts `bench SCENARIO TRIAL METRIC start` and `bench SCENARIO TRIAL METRIC end`. Send a boot start marker before `mac` and the end marker at the same observed desktop-ready milestone each time. For Finder and application launches, place markers around identical launch and readiness events. For a sustained workload, mark the start and completion of a fixed amount of guest work. The marker logs include native time to first guest EL0 execution and cumulative translation counters. Collect the logs and summarize them with:

~~~sh
python3 tools/aot/benchmark.py device trial-one.log trial-two.log
~~~

## Coverage and next measurements

Termux testing exercises the real dispatcher and entry assembly with synthetic guest code. It covers AOT and stock JIT results, taken and untaken branches, a software MMU remap, a region flush, changed instructions, corrupt and forged caches, multiple vCPUs, persistent reload, and guest PAC. The portable compiler test checks parallel determinism, format validation, compression, deduplication, and eviction. The CI matrix uses the same deterministic fixture on Linux x86-64, Linux ARM64 and macOS ARM64. The existing manual macOS workflow retains IPA packaging and adds the translation tests before it builds the app.

The cache installs blocks on demand and uses an address filter to avoid index searches for most misses. App-owned raw files are mapped read-only, while compressed files are expanded into bounded memory. Both scan the checksum and metadata at session start. Outgoing AOT chaining, inline portable memory fast paths, instruction elimination and register allocation changes need measurements and additional equivalence coverage. The 2 GB executable option depends on the normal JIT allocator finding a suitable contiguous mapping. Its success and the performance of the 10 GB guest plus 1.5 GB executable region are unverified on the target iPad.

[Termux setup and profile transfer](../tools/aot/README.md)
