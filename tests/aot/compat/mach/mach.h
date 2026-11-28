#ifndef HENGE_TEST_MACH_H
#define HENGE_TEST_MACH_H

#include <stddef.h>
#include <stdint.h>

/* The Android test enters the real dispatcher and assembly. Mach thread
   accounting and VM alias creation are outside this harness. */
typedef unsigned mach_port_t;
typedef unsigned mach_msg_type_number_t;
typedef int *thread_info_t;
typedef uintptr_t vm_address_t;
typedef int vm_prot_t;
typedef struct {
    struct { int seconds, microseconds; } user_time, system_time;
    int run_state;
} thread_basic_info_data_t;

#define THREAD_BASIC_INFO_COUNT 0
#define THREAD_BASIC_INFO 0
#define TH_STATE_RUNNING 1
#define KERN_SUCCESS 0
#define VM_FLAGS_ANYWHERE 1
#define VM_INHERIT_NONE 2
#define FALSE 0

static inline mach_port_t mach_thread_self(void) { return 0; }
static inline mach_port_t mach_task_self(void) { return 0; }
#define mach_port_deallocate(...) ((void)0)
#define thread_info(thread, flavor, info, count) ((void)(thread), (void)(flavor), (void)(info), (void)(count), -1)
#define vm_remap(task, addr, size, mask, flags, src_task, src, copy, cur, max, inherit) \
    ((void)(addr), (void)(cur), (void)(max), -1)

#endif
