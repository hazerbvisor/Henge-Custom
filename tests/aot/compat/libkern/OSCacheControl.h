#include <stddef.h>

static inline void sys_icache_invalidate(void *start, size_t len) {
    __builtin___clear_cache(start, (char *)start + len);
}
