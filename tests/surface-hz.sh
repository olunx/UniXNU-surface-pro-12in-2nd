#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-hz.cpp: SurfaceHz.cpp itself (kern.surface_hz) against a model of the display's clocks, timing and link.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
usb="$root/package/yoga-usb"
sed -e '/^#include </d' -e 's/__asm__ volatile("dsb sy" ::: "memory");//' "$usb/SurfaceHz.cpp" > "$work/hz.h"
! grep -n '__asm__' "$work/hz.h"
${CC:-cc} -std=gnu11 -g -Wall -Wextra -c "$usb/surface_dp_aux.c" -o "$work/aux.o"
${CXX:-c++} -std=c++17 -g -fsanitize=undefined,address -Wall -Wextra -Wno-format -I "$work" -I "$usb" "$root/tests/surface-hz.cpp" "$work"/*.o -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
# As the kernel's build has it: no C++ library at all (the build of 2026-12-29 stopped at a list in braces, which needs one), warnings as errors.
# The few declarations of the kernel it uses are made up here.
if command -v clang++ >/dev/null 2>&1; then
    cat > "$work/kernel.h" <<'STUB'
#include <stdint.h>
#include <stddef.h>
typedef int kern_return_t, wait_result_t;
typedef struct thread *thread_t;
enum { KERN_SUCCESS = 0, kIOMapAnywhere = 1, kIOMapInhibitCache = 2 };
extern "C" { void IOLog(const char *, ...) __attribute__((format(printf, 1, 2))); void IOSleep(unsigned); void IODelay(unsigned); uint64_t mach_absolute_time(void);
void absolutetime_to_nanoseconds(uint64_t, uint64_t *); void thread_deallocate(thread_t); thread_t current_thread(void); kern_return_t thread_terminate(thread_t);
kern_return_t kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *); int snprintf(char *, size_t, const char *, ...) __attribute__((format(printf, 3, 4))); }
struct IOMemoryMap { uint64_t getVirtualAddress(); void release(); };
struct IODeviceMemory { static IODeviceMemory *withRange(uint64_t, uint64_t); IOMemoryMap *map(unsigned); void release(); };
STUB
    { echo '#include "kernel.h"'; sed -e '/^#include </d' "$usb/SurfaceHz.cpp"; } > "$work/kernel.cpp"
    clang++ -target arm64-apple-macos14 -fsyntax-only -ffreestanding -nostdinc++ -fno-exceptions -fno-rtti -std=c++17 -Wall -Wextra -Werror -Wno-unused-parameter \
        -I "$work" -I "$usb" "$work/kernel.cpp"
    echo "PASS: and it compiles the kernel's way, without a C++ library"
fi
