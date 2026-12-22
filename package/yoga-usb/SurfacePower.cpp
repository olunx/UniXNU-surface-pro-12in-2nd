// SPDX-License-Identifier: MIT
// Power off and restart. After the file systems are unmounted the kernel calls PE_halt_restart, which a board has to provide; without
// it macOS waits 30 seconds and panics ("Halt/Restart Timed Out", boot 34). The firmware does both through PSCI, which already starts
// this board's other cores the same way (SMC). As UniXNU-sheng's BootReset.c, except that a panic does not restart the machine: its
// text on the panel is the only record when the disk's log cannot be written.
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <pexpert/pexpert.h>
#include "YogaUsbTransport.h"

namespace {
constexpr uint32_t kSystemOff = 0x84000008u, kSystemReset = 0x84000009u;

int64_t firmware(uint32_t function)
{
    register uint64_t x0 asm("x0") = function;
    register uint64_t x1 asm("x1") = 0;
    register uint64_t x2 asm("x2") = 0;
    register uint64_t x3 asm("x3") = 0;
    asm volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
                 "x13", "x14", "x15", "x16", "x17");
    return static_cast<int32_t>(x0);
}

int haltRestart(unsigned type)
{
    const bool off = type == kPEHaltCPU || type == kPEUPSDelayHaltCPU;
    if (!off && type != kPERestartCPU) return -1;
    yogaUsbBeforePowerOff();
    const int64_t result = firmware(off ? kSystemOff : kSystemReset);
    // Reached only if the firmware refused.
    IOLog("Surface power: %s refused, %lld\n", off ? "off" : "restart", static_cast<long long>(result));
    return -1;
}
}

void surfacePowerInstall()
{
    int (*expected)(unsigned) = nullptr;
    const bool installed = __atomic_compare_exchange_n(&PE_halt_restart, &expected, haltRestart, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    IOLog("Surface power: handler %s\n", installed ? "installed" : "already there, kept");
}
