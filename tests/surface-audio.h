// SPDX-License-Identifier: BSD-2-Clause-Patent
// The few kernel names SurfaceAudio.cpp uses, for tests/surface-audio.cpp.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
typedef uint32_t IOOptionBits;
typedef uint64_t IOByteCount;
typedef int wait_result_t, boolean_t;
typedef uint32_t ppnum_t;
typedef struct thread *thread_t;
typedef void (*thread_continue_t)(void *, wait_result_t);
enum { kIOMapAnywhere = 1, kIOMapInhibitCache = 0x100, kIOMapWriteCombineCache = 0x400, kIOMapReadOnly = 0x1000, kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10,
       kIOMemoryMapperNone = 0x800, kIOMemoryKernelUserShared = 0x10000, kIOReturnSuccess = 0, KERN_SUCCESS = 0, kOSReturnSuccess = 0 };
struct mach_timebase_info_data_t { uint32_t numer, denom; };
struct kmod_info_t { const char *name; };
extern kmod_info_t g_kernel_kmod_info;
struct OSMetaClass { static void *preModLoad(const char *); static int postModLoad(void *); };
extern void *const kernel_task;
extern "C" {
void IOLog(const char *, ...);                             // uint64_t is another type here than on the Mac: formats are checked in the build
void IOSleep(unsigned);
void IODelay(unsigned);
void *IOMallocZero(size_t);
void *IOMallocData(size_t);
void IOFree(void *, size_t);
void IOFreeData(void *, size_t);
void bzero(void *, size_t);
bool PE_parse_boot_argn(const char *, void *, int);
bool PE_parse_boot_arg_str(const char *, char *, int);
uint64_t mach_absolute_time(void);
void clock_timebase_info(mach_timebase_info_data_t *);
void absolutetime_to_nanoseconds(uint64_t, uint64_t *);
int kernel_thread_start(thread_continue_t, void *, thread_t *);
void thread_deallocate(thread_t);
void thread_terminate(thread_t);
thread_t current_thread(void);
extern uint64_t max_mem;
}
struct IOMemoryMap { uint8_t *at; uint64_t getVirtualAddress() const { return reinterpret_cast<uint64_t>(at); } void release() { delete this; } };
struct IODeviceMemory {
    uint64_t at, bytes;
    static IODeviceMemory *withRange(uint64_t at, uint64_t bytes) { return new IODeviceMemory{at, bytes}; }
    IOMemoryMap *map(IOOptionBits);
    void release() { delete this; }
};
struct IOBufferMemoryDescriptor {
    uint8_t *bytes;
    uint64_t at;
    static IOBufferMemoryDescriptor *inTaskWithOptions(void *, IOOptionBits, uint64_t, uint64_t);
    int prepare() { return 0; }
    void retain() { ++retains; }
    unsigned retains = 0;
    void *getBytesNoCopy() { return bytes; }
    uint64_t getPhysicalSegment(uint64_t, IOByteCount *, IOOptionBits);
    uint64_t size;
};
void surface_audio_test_secure(uint64_t *x0, uint64_t *x1, uint64_t *x2, uint64_t x3, uint64_t x4, uint64_t x5);
