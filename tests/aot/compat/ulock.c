#include <stdint.h>
#include <time.h>

/* The test uses normal Henge request handling. A timed wait can wake early. */
int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout_us) {
    (void)operation;
    (void)addr;
    (void)value;
    struct timespec duration = {timeout_us / 1000000, (long)(timeout_us % 1000000) * 1000};
    return nanosleep(&duration, 0);
}

int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value) {
    (void)operation;
    (void)addr;
    (void)wake_value;
    return 0;
}
