#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# surface-video-kernel.sh UNIXNU_SHENG_CHECKOUT (the revision build-local.sh pins as wifi-reference)
# Build and run tests/surface-video-kernel.cpp: SurfaceVideo.cpp itself on the model of tests/surface-video.cpp.
set -eu
sheng=$(cd "$1/package" && pwd)
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
usb="$root/package/yoga-usb"
crypto=$(pkg-config --cflags --libs libcrypto 2>/dev/null || echo -lcrypto)
sed -e '/^#include </d' -e 's/__asm__ volatile("dsb sy" ::: "memory");//' "$usb/SurfaceVideo.cpp" > "$work/surface-video-under-test.h"
${CC:-cc} -std=gnu11 -g -Wall -Wextra -c "$sheng/QcomMdt.c" -o "$work/mdt.o"
${CXX:-c++} -std=c++17 -g -O1 -DSURFACE_VIDEO_TEST -fsanitize=undefined,address -Wall -Wextra -Wno-format -Wno-deprecated-declarations -Wno-class-memaccess \
    -I "$work" -I "$root/tests" -I "$root/package/video" -I "$usb" -I "$sheng" "$root/tests/surface-video-kernel.cpp" "$work/mdt.o" $crypto -o "$work/test"
if command -v ffmpeg >/dev/null 2>&1; then                  # level 5's pictures, see tests/surface-video.sh
    mkdir "$work/pictures"
    python3 "$root/tools/gen-surface-video-samples.py" --check --pictures "$work/pictures"
    export SURFACE_VIDEO_PICTURES="$work/pictures"
fi
ASAN_OPTIONS=detect_leaks=0 "$work/test"
# As the kernel's build has it: no C++ library at all, warnings as errors, no large frames (a thread's stack is 16 KiB). Its declarations made up here.
if command -v clang++ >/dev/null 2>&1; then
    mkdir "$work/k"
    cat > "$work/k/kernel.h" <<'STUB'
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
typedef int kern_return_t, wait_result_t, boolean_t;
typedef unsigned int ppnum_t, IOOptionBits;
typedef unsigned long long IOByteCount;
typedef struct thread *thread_t;
typedef struct { uint32_t h[8]; uint64_t n; uint8_t b[64]; } SHA256_CTX;
enum { KERN_SUCCESS = 0, kIOReturnSuccess = 0, kIOMapAnywhere = 1, kIOMapInhibitCache = 0x100, kIOMapWriteCombineCache = 0x400, kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10,
       kIOMemoryMapperNone = 0x800 };
extern struct task *kernel_task;
extern "C" { void IOLog(const char *, ...) __attribute__((format(printf, 1, 2))); void IOSleep(unsigned); void IODelay(unsigned); uint64_t mach_absolute_time(void);
int vsnprintf(char *, size_t, const char *, va_list); void *memcpy(void *, const void *, size_t); int memcmp(const void *, const void *, size_t); void bzero(void *, size_t);
void *memset(void *, int, size_t); void *IOMallocZero(size_t); void *IOMallocData(size_t); void IOFree(void *, size_t); void IOFreeData(void *, size_t);
void SHA256_Init(SHA256_CTX *); void SHA256_Update(SHA256_CTX *, const void *, size_t); void SHA256_Final(void *, SHA256_CTX *);
void absolutetime_to_nanoseconds(uint64_t, uint64_t *); void thread_deallocate(thread_t); thread_t current_thread(void); kern_return_t thread_terminate(thread_t);
kern_return_t kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *); }
struct IOMemoryMap { uint64_t getVirtualAddress(); void release(); };
struct IODeviceMemory { static IODeviceMemory *withRange(uint64_t, uint64_t); IOMemoryMap *map(IOOptionBits); void release(); };
struct IOBufferMemoryDescriptor { static IOBufferMemoryDescriptor *inTaskWithOptions(struct task *, IOOptionBits, size_t, size_t); int prepare(); void complete(); void release();
void *getBytesNoCopy(); IOByteCount getLength(); uint64_t getPhysicalSegment(IOByteCount, IOByteCount *, IOOptionBits); };
STUB
    echo '#include "kernel.h"' > "$work/k/string.h"
    { echo '#include "kernel.h"'; sed -e '/^#include </d' "$usb/SurfaceVideo.cpp"; } > "$work/k/kernel.cpp"
    clang++ -target arm64-apple-macos14 -O2 -S -o "$work/k/kernel.s" -ffreestanding -nostdinc++ -fno-exceptions -fno-rtti -std=c++17 -Wall -Wextra -Werror -Wno-unused-parameter \
        -Wframe-larger-than=3000 -I "$work/k" -I "$root/package/video" -I "$usb" -idirafter "$sheng" "$work/k/kernel.cpp"
    echo "PASS: and it compiles the kernel's way, without a C++ library"
fi
