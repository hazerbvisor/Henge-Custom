#include "aot_profile.h"
#include "dispatch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(__APPLE__)
#include <sys/mman.h>
#endif

#define GUEST_BASE UINT64_C(0x10000)
#define RAM_BYTES (1u << 14)
#define JIT_BYTES (4u << 20)
#define TABLE_BASE UINT64_C(0x20000)
#define ALIAS_BASE UINT64_C(0x30000)

static HvMachine machine;
static HvCpu cpu, secondary;

#define CHECK(test) do { \
    if (!(test)) { \
        fprintf(stderr, "line %d: %s\n", __LINE__, #test); \
        exit(1); \
    } \
} while (0)

static void boot_cpu(HvCpu *c, unsigned index, int taken, int remap) {
    hv_cpu_reset_index(c, &machine, index);
    c->pc = GUEST_BASE;
    c->sp = GUEST_BASE + RAM_BYTES;
    c->x[3] = (uint64_t)taken;
    if (remap) {
        c->ttbr0_el1 = TABLE_BASE;
        c->tcr_el1 = 32 | 1ull << 23 | 5ull << 32;
        c->mair_el1 = 0xff;
        c->sctlr_el1 |= 1;
    }
}

static uint64_t execute(HvCpu *c, uint64_t value) {
    CHECK(hv_run(c) == HV_EXIT_HALT);
    CHECK(c->pc == machine.stop_pc);
    CHECK(c->x[1] == GUEST_BASE + 0x40);
    CHECK(c->x[2] == value);
    return c->x[0];
}

static void run(uint64_t expected, uint64_t hits, uint64_t rejections, int taken) {
    boot_cpu(&cpu, 0, taken, 0);
    CHECK(execute(&cpu, 37) == expected);
    CHECK(machine.aot_hits == hits);
    CHECK(machine.aot_rejections == rejections);
}

static void *run_secondary(void *unused) {
    (void)unused;
    CHECK(execute(&secondary, 37) == 45);
    return NULL;
}

static void *guest_ram(void) {
    void *ram;
    CHECK(posix_memalign(&ram, RAM_BYTES, RAM_BYTES) == 0);
    memset(ram, 0, RAM_BYTES);
    return ram;
}

int main(int argc, char **argv) {
    CHECK(argc == 7);
#if defined(__APPLE__)
    CHECK(hv_machine_init(&machine, JIT_BYTES) == 0);
#else
    void *jit = mmap(NULL, JIT_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(jit != MAP_FAILED);
    CHECK(hv_machine_init_jit(&machine, jit, jit, JIT_BYTES) == 0);
#endif
    uint32_t *guest = guest_ram();
    const uint32_t program[] = {
        0x10000201, /* adr x1, +0x40 */
        0xf9400022, /* ldr x2, [x1] */
        0x91001440, /* add x0, x2, #5 */
        0xb4000063, /* cbz x3, +12 */
        0x91000800, /* add x0, x0, #2 */
        0xd503201f, /* nop */
        0x91000400, /* add x0, x0, #1 */
    };
    memcpy(guest, program, sizeof program);
    guest[0x40 / 4] = 37;
    CHECK(hv_machine_add_ram(&machine, GUEST_BASE, RAM_BYTES, guest, 0) == 0);
    machine.stop_pc = GUEST_BASE + 0x1c;
    machine.translation_diagnostics = 1;
    machine.translation_profile = hv_profile_create();
    CHECK(machine.translation_profile);

    run(43, 0, 0, 0);
    uint32_t count;
    HvProfileRecord *records = hv_profile_snapshot(machine.translation_profile, &count);
    CHECK(records && count >= 2);
    CHECK(hv_profile_export(records, count, argv[4]) == 0);
    CHECK(hv_aot_compile_profile(records, count, argv[5], 1 << 20, 2, 1) > 0);
    free(records);

    HvAotFile *checkout = hv_aot_open(argv[3], 1 << 20);
    CHECK(checkout && hv_aot_verify_file(checkout) == -1);
    hv_aot_close(checkout);
    checkout = hv_aot_open(argv[1], 1 << 20);
    CHECK(checkout && hv_aot_verify_file(checkout) == 0);
    hv_aot_close(checkout);

    hv_flush_blocks(&machine);
    CHECK(hv_machine_load_aot(&machine, argv[2], 1 << 20) == -1);
    CHECK(hv_machine_load_aot(&machine, argv[3], 1 << 20) == 0);
    run(43, 0, 1, 0); /* forged executable word, with a matching file checksum */
    hv_flush_blocks(&machine);
    CHECK(hv_machine_load_verified_aot(&machine, argv[1], 1 << 20) == 0);
    run(43, 1, 1, 0);
    run(45, 1, 1, 1);
    CHECK(machine.translation_stats.resident_aot_hits > 0);

    /* Force the same guest VA through a 4 KB software-MMU mapping to a new PA. */
    uint64_t *tables = guest_ram();
    uint32_t *alias = guest_ram();
    memcpy(alias, guest, RAM_BYTES);
    alias[0x40 / 4] = 50;
    tables[0] = (TABLE_BASE + 0x1000) | 3;
    tables[0x1000 / 8] = (TABLE_BASE + 0x2000) | 3;
    tables[0x2000 / 8 + (GUEST_BASE >> 12)] = ALIAS_BASE | 3 | (1u << 10);
    CHECK(hv_machine_add_ram(&machine, TABLE_BASE, RAM_BYTES, tables, 0) == 0);
    CHECK(hv_machine_add_ram(&machine, ALIAS_BASE, RAM_BYTES, alias, 0) == 0);
    boot_cpu(&cpu, 0, 0, 1);
    CHECK(execute(&cpu, 50) == 56);
    CHECK(machine.aot_hits == 2);

    hv_flush_blocks(&machine);
    run(43, 3, 1, 0);
    const uint32_t replacement = 0x91001840; /* add x0, x2, #6 */
    CHECK(hv_phys_write(&machine, GUEST_BASE + 8, &replacement, 4) == 0);
    run(44, 3, 2, 0);
    CHECK(hv_phys_write(&machine, GUEST_BASE + 8, &program[2], 4) == 0);
    run(43, 4, 2, 0);

    hv_flush_blocks(&machine);
    boot_cpu(&cpu, 0, 0, 0);
    boot_cpu(&secondary, 1, 1, 0);
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, run_secondary, NULL) == 0);
    CHECK(execute(&cpu, 37) == 43);
    CHECK(pthread_join(thread, NULL) == 0);
    CHECK(machine.aot_hits == 5);

    /* Reload a cache built from runtime samples and take the imported path. */
    hv_flush_blocks(&machine);
    hv_aot_close(machine.aot);
    machine.aot = NULL;
    CHECK(hv_machine_load_persistent(&machine, argv[5], 1 << 20) == 0);
    uint64_t before = machine.aot_hits;
    boot_cpu(&cpu, 0, 0, 0);
    CHECK(execute(&cpu, 37) == 43);
    CHECK(machine.aot_hits > before);

    /* XPACI operates on guest registers using the existing PAC lowering. */
    const uint32_t pac[] = {0xdac143e4, 0x14000001}; /* xpaci x4; b +4 */
    CHECK(hv_phys_write(&machine, GUEST_BASE + 0x100, pac, sizeof pac) == 0);
    CHECK(hv_machine_load_aot(&machine, argv[6], 1 << 20) == 0);
    boot_cpu(&cpu, 0, 0, 0);
    machine.stop_pc = GUEST_BASE + 0x108;
    cpu.pc = GUEST_BASE + 0x100;
    cpu.x[4] = UINT64_C(0x007f000000012345);
    before = machine.aot_hits;
    CHECK(hv_run(&cpu) == HV_EXIT_HALT);
    CHECK(cpu.x[4] == 0x12345 && machine.aot_hits == before + 1);

    hv_machine_free(&machine);
    free(guest);
    free(alias);
    free(tables);
#if !defined(__APPLE__)
    CHECK(munmap(jit, JIT_BYTES) == 0);
#endif
    puts("ARM64 runtime passed branch, MMU remap, invalidation, fallback, vCPU concurrency, persistence and guest PAC checks.");
    return 0;
}
