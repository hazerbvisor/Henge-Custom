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

static HvMachine machine;
static HvCpu cpu;

#define CHECK(test) do { \
    if (!(test)) { \
        fprintf(stderr, "line %d: %s\n", __LINE__, #test); \
        exit(1); \
    } \
} while (0)

static void run(uint64_t expected, uint64_t hits, uint64_t rejections, uint64_t taken) {
    hv_cpu_reset(&cpu, &machine);
    cpu.pc = GUEST_BASE;
    cpu.sp = GUEST_BASE + RAM_BYTES;
    cpu.x[3] = taken;
    machine.stop_pc = GUEST_BASE + 0x1c;
    CHECK(hv_run(&cpu) == HV_EXIT_HALT);
    CHECK(cpu.pc == machine.stop_pc);
    CHECK(cpu.x[0] == expected);
    CHECK(cpu.x[1] == GUEST_BASE + 0x40);
    CHECK(cpu.x[2] == 37);
    CHECK(machine.aot_hits == hits);
    CHECK(machine.aot_rejections == rejections);
}

int main(int argc, char **argv) {
    CHECK(argc == 3);
#if defined(__APPLE__)
    CHECK(hv_machine_init(&machine, JIT_BYTES) == 0);
#else
    void *jit = mmap(NULL, JIT_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(jit != MAP_FAILED);
    CHECK(hv_machine_init_jit(&machine, jit, jit, JIT_BYTES) == 0);
#endif
    void *ram;
    CHECK(posix_memalign(&ram, RAM_BYTES, RAM_BYTES) == 0);
    uint32_t *guest = ram;
    memset(guest, 0, RAM_BYTES);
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

    run(43, 0, 0, 0);
    hv_flush_blocks(&machine);
    CHECK(hv_machine_load_aot(&machine, argv[2], 1 << 20) == -1);
    CHECK(hv_machine_load_aot(&machine, argv[1], 1 << 20) == 0);
    run(43, 1, 0, 0);
    run(45, 1, 0, 1);

    hv_flush_blocks(&machine);
    run(43, 2, 0, 0);
    const uint32_t replacement = 0x91001840; /* add x0, x2, #6 */
    CHECK(hv_phys_write(&machine, GUEST_BASE + 8, &replacement, 4) == 0);
    run(44, 2, 1, 0);
    CHECK(hv_phys_write(&machine, GUEST_BASE + 8, &program[2], 4) == 0);
    run(43, 3, 1, 0);

    hv_machine_free(&machine);
    free(guest);
#if !defined(__APPLE__)
    CHECK(munmap(jit, JIT_BYTES) == 0);
#endif
    puts("Dispatcher ran offline ARM64 code with both branch outcomes, a software MMU helper, invalidation and JIT fallback.");
    return 0;
}
