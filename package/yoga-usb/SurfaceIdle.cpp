// SPDX-License-Identifier: MIT
// Idle cores in the firmware's retention state (switch surface-idle=N, or idle:N in surface-on; 0 and unnamed: off).
//
// macOS on this board left every idle core in WFI, which stops the core's clock and nothing more; six cores that are never put
// any lower are a good part of the tablet's heat and battery drain at rest. The chip has one lower state for a single core,
// reached through PSCI CPU_SUSPEND. Linux's description of the chip family (arch/arm64/boot/dts/qcom/glymur.dtsi, cpu_c4 "ret")
// gives its parameter and its cost, repeated in surface_idle.h. It is a retention state: the core keeps its registers and comes
// back at the next instruction when an interrupt is pending, so it stands exactly where the WFI stood and needs no way back
// through the reset vector (the framework's own idle power-down, armcpu-psci-idle, is that other kind and is not used here).
//
// The kernel's idle loop asks this file's hook (patches/xnu/surface-idle-rest.patch) with the time to the core's own next timer.
// The state is taken when that is far enough away, and left alone for a while after four rests in a row that ended too soon:
// build 3773fda showed cores woken thousands of times a second, and a state that takes half a millisecond to enter and leave
// only costs then. 1: the cores other than the boot core. 2: the boot core too. Eight refusals by the firmware on one core end it
// for all. The figures (surface_idle_row) are printed by the idle look of SurfacePerf.cpp, which also switches the modes on one
// after the other in a single start. Written 2026-12-27; not on the device yet, so in no entry but that look.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "SurfaceSwitch.h"
#include "YogaUsbTransport.h"
#include "surface_idle.h"

extern "C" boolean_t (*surface_idle_rest_hook)(uint64_t ticks_to_pop, boolean_t boot_cpu);
extern "C" int cpu_number(void);
extern "C" vm_offset_t ml_static_vtop(vm_offset_t);
extern "C" char LowResetVectorBase[];

namespace {
constexpr uint32_t kCpuSuspend = 0xc4000001u;        // PSCI CPU_SUSPEND, SMC64
constexpr unsigned kCores = 8;

surface_idle_core gCore[kCores];
uint64_t gNeed, gWorth, gEntry;
volatile uint32_t gMode, gEnded;

int32_t suspend(uint32_t state, uint64_t entry)
{
    register uint64_t x0 asm("x0") = kCpuSuspend;
    register uint64_t x1 asm("x1") = state;
    register uint64_t x2 asm("x2") = entry;
    register uint64_t x3 asm("x3") = 0;
    asm volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
                 "x13", "x14", "x15", "x16", "x17");
    return static_cast<int32_t>(x0);
}

// Called by the kernel's idle loop on the idling core, interrupts masked. Nothing here may block or log.
boolean_t rest(uint64_t ticksToPop, boolean_t bootCore)
{
    const uint32_t mode = __atomic_load_n(&gMode, __ATOMIC_RELAXED);
    if (!mode || __atomic_load_n(&gEnded, __ATOMIC_RELAXED)) return FALSE;
    const int number = cpu_number();
    if (number < 0 || unsigned(number) >= kCores) return FALSE;
    surface_idle_core &core = gCore[number];
    if (!surface_idle_take(&core, mode, bootCore ? 1 : 0, ticksToPop, gNeed)) return FALSE;
    const uint64_t before = mach_absolute_time();
    // The entry address is for states that power the core down; this one does not, and the firmware ignores it. It is the
    // kernel's reset vector all the same, a real address, in case the firmware checks it.
    const int32_t result = suspend(SURFACE_IDLE_STATE, gEntry);
    if (result) {
        if (surface_idle_refused(&core, result)) __atomic_store_n(&gEnded, 1u, __ATOMIC_RELAXED);
        return FALSE;                                // the WFI takes this idle period
    }
    surface_idle_done(&core, mach_absolute_time() - before, gWorth);
    return TRUE;
}
}

// 0: off (the hook stays and answers no). 1, 2: see above. Takes effect at each core's next idle period.
extern "C" void surface_idle_set(unsigned mode)
{
    __atomic_store_n(&gMode, mode > 2 ? 2u : mode, __ATOMIC_RELAXED);
}

// One text row for a core that has idled since the start; 0 when there is none at `index` or after it.
extern "C" unsigned surface_idle_row(unsigned index, char *row, unsigned size)
{
    for (; index < kCores; ++index) {
        const surface_idle_core &core = gCore[index];
        if (!core.rests && !core.timer_near && !core.backed_off && !core.refused) continue;
        uint64_t nanoseconds = 0;
        absolutetime_to_nanoseconds(core.rested, &nanoseconds);
        snprintf(row, size, "core %u: %llu rests, %llu ms in them, %llu short; left to WFI: %llu timer near, %llu after short ones; refused %u (last %d)%s",
                 index, (unsigned long long)core.rests, (unsigned long long)(nanoseconds / 1000000ull), (unsigned long long)core.short_rests,
                 (unsigned long long)core.timer_near, (unsigned long long)core.backed_off, core.refused, core.last_refusal,
                 __atomic_load_n(&gEnded, __ATOMIC_RELAXED) ? "; ended" : "");
        return index + 1;
    }
    return 0;
}

// One wait of the last core in a sleep of the system (SurfaceSave.cpp), interrupts masked: until something is pending. The firmware's answer; 1
// when the entry address is not known (the hook below was never set up).
extern "C" int surface_idle_wait(uint32_t state);
extern "C" int surface_idle_wait(uint32_t state) { return gEntry ? suspend(state, gEntry) : 1; }

extern "C" void surface_wifi_rest_set(unsigned on);        // SurfaceWifiStack.cpp
void surfaceIdleInstall()
{
    // The Wi-Fi thread's longer rest by itself (switch rest): until 2026-12-27 only the look switched it on, for its last minutes.
    // Both are the default since build 9acee5b ran them on the device for a session (boot 39: six minutes with a video and two short
    // sleeps; before that the look of boot 36), in the entries with Wi-Fi, which are the everyday ones; the ways back have neither.
    // surface-idle=0 and surface-rest=0 switch them off.
    const bool everyday = surfaceSwitch("wifi") != 0u;
    if (surfaceSwitch("rest", everyday ? 1u : 0u) == 1u) surface_wifi_rest_set(1);
    const unsigned wanted = surfaceSwitch("idle", everyday ? 2u : 0u);
    // The idle look (perf:4) switches the modes on itself, so the hook is there for it with the mode at 0.
    if (!wanted && surfaceSwitch("perf") != 4u) return;
    nanoseconds_to_absolutetime(uint64_t(SURFACE_IDLE_ENTER_US + SURFACE_IDLE_LEAVE_US + SURFACE_IDLE_WORTH_US) * 1000ull, &gNeed);
    nanoseconds_to_absolutetime(uint64_t(SURFACE_IDLE_WORTH_US) * 1000ull, &gWorth);
    gEntry = static_cast<uint64_t>(ml_static_vtop(reinterpret_cast<vm_offset_t>(LowResetVectorBase)));
    boolean_t (*expected)(uint64_t, boolean_t) = nullptr;
    if (!gNeed || !gWorth || !gEntry ||
        !__atomic_compare_exchange_n(&surface_idle_rest_hook, &expected, &rest, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        IOLog("Surface idle: not installed (need %llu ticks, entry 0x%llx)\n", (unsigned long long)gNeed, (unsigned long long)gEntry);
        return;
    }
    surface_idle_set(wanted);
    IOLog("Surface idle: retention state 0x%x for idle cores, mode %u (0 off, 1 the other cores, 2 the boot core too); taken with the next timer %llu us away or more\n",
          SURFACE_IDLE_STATE, wanted, (unsigned long long)(SURFACE_IDLE_ENTER_US + SURFACE_IDLE_LEAVE_US + SURFACE_IDLE_WORTH_US));
}
