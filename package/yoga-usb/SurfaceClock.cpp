// SPDX-License-Identifier: BSD-2-Clause-Patent
// The calendar at boot. This kernel has no driver for the machine's clock chip and starts in 1970, which every secure web page refuses. The boot program
// asks the firmware for the time (tools/patch-darwinboot-el2.py: rtc=, the time at which the processor's counter stood at 0) and this sets the
// calendar from it, once, unless something has set it already. The network's time corrects it later. The chip itself is not written.
#include "SurfaceSwitch.h"
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>

namespace {
constexpr clock_sec_t kPast = 1767225600;                   // 1 January 2026

uint64_t running()
{
    uint64_t count, rate;
    __asm__ volatile("isb\n mrs %0, cntvct_el0\n mrs %1, cntfrq_el0" : "=r"(count), "=r"(rate));
    return rate ? count / rate : 0;
}
void body(void *parameter, wait_result_t)
{
    const uint64_t zero = reinterpret_cast<uintptr_t>(parameter);
    /* The system puts its own idea of the time in place while it starts; two minutes are watched, so the order does not matter. */
    for (unsigned n = 0; n < 240; ++n) {
        clock_sec_t seconds = 0;
        clock_usec_t micro = 0;
        clock_get_calendar_microtime(&seconds, &micro);
        if (seconds < kPast) {
            const uint64_t now = zero + running();
            clock_set_calendar_microtime(static_cast<clock_sec_t>(now), 0);
            IOLog("Surface clock: %llu -> %llu, from the firmware\n", static_cast<uint64_t>(seconds), now);
        }
        IOSleep(500);
    }
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void surface_clock_probe(void)
{
    uint64_t zero = 0;
    if (!PE_parse_boot_argn("rtc", &zero, sizeof(zero)) || zero < static_cast<uint64_t>(kPast) - 86400 * 365 || !surfaceSwitch("clock", 1)) {
        IOLog("Surface clock: the firmware gave no time\n");
        return;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(body, reinterpret_cast<void *>(uintptr_t(zero)), &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
