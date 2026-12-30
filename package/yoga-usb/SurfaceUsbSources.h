// SPDX-License-Identifier: BSD-2-Clause-Patent
// The interrupt sources of the nub macOS's own xHCI driver stands on (SurfaceUsbApple.cpp), Surface Pro 12-inch 2nd Edition, 2026-12-30.
// Portable: tests/surface-usb-apple.cpp runs this very code.
//
// The driver sends the events of its transfers to the controller's interrupters 1 (control, bulk, interrupt) and 2 (isochronous) and
// keeps interrupter 0 for commands and ports; it has an interrupt handler for each. That is how yzddmr6/onepluspad-2pro-macos
// describes it (drivers/soc/usb/host/data/usb-xhci/README.md at 4c19514f, BSD-2-Clause-Patent), whose SoC wires interrupter 0 alone
// to the interrupt controller; that project changes the numbers in Apple's code to 0. This port changes nothing of Apple's: the nub
// offers three sources, as an Apple machine's controller has them, and calls each when its interrupter says an interrupt is pending
// (IMAN.IP, xHCI 1.2, 5.5.2.1) - from the one interrupt line this controller has, and from a look every millisecond for what the
// line does not carry. Whether the line carries the other two interrupters is not known for this SoC; the counts below tell.
//
// A source is what IOService's interrupt contract says (xnu, iokit/Kernel/IOInterruptEventSource.cpp and IOFilterInterruptEventSource.cpp):
// registering installs one handler and leaves the source off; enabling and disabling switch delivery; a level source is disabled by its
// own handler when there is work, and enabled again by the work loop when the work is done; unregistering waits for a delivery under way.
// The shape of one source follows that project's NubInterrupt.h (same licence), written anew for three.
#pragma once
#include <stdint.h>

namespace surfaceUsb {

constexpr unsigned kSources = 3;
constexpr uint32_t kStorm = 64;                 // entries of the line between two looks; more, and it is off until the next look

template <class Action, class Target, class Nub> struct Source {
    Action action = nullptr;
    Target *target = nullptr;
    void *context = nullptr;
    Nub *nub = nullptr;
    volatile uint32_t enabled = 0, busy = 0;
    uint64_t registered = 0, removed = 0, enables = 0, byLine = 0, byLook = 0, met = 0;

    bool there() const { return __atomic_load_n(&action, __ATOMIC_ACQUIRE) != nullptr; }
    bool on() const { return there() && __atomic_load_n(&enabled, __ATOMIC_SEQ_CST); }
    // False: a handler is there already.
    bool install(Target *t, Action a, void *c, Nub *n)
    {
        if (there() || !a) return false;
        __atomic_store_n(&enabled, 0u, __ATOMIC_SEQ_CST);
        target = t;
        context = c;
        nub = n;
        __atomic_store_n(&action, a, __ATOMIC_RELEASE);
        ++registered;
        return true;
    }
    // The handler goes in any case (the event source frees itself whatever is answered); false: a delivery was still under way.
    template <class Wait> bool remove(Wait waitMs, unsigned budgetMs)
    {
        __atomic_store_n(&enabled, 0u, __ATOMIC_SEQ_CST);
        unsigned waited = 0;
        while (__atomic_load_n(&busy, __ATOMIC_SEQ_CST) && waited++ < budgetMs) waitMs(1);
        const bool idle = !__atomic_load_n(&busy, __ATOMIC_SEQ_CST);
        __atomic_store_n(&action, Action(nullptr), __ATOMIC_RELEASE);
        target = nullptr;
        context = nullptr;
        ++removed;
        return idle;
    }
    void enable() { ++enables; __atomic_store_n(&enabled, 1u, __ATOMIC_SEQ_CST); }
    void disable() { __atomic_store_n(&enabled, 0u, __ATOMIC_SEQ_CST); }
    // One delivery, with interrupts off. Never two of one source at a time: the line's handler and the look may meet.
    bool deliver(int index)
    {
        if (__atomic_exchange_n(&busy, 1u, __ATOMIC_SEQ_CST)) {
            ++met;
            return false;
        }
        const Action a = on() ? __atomic_load_n(&action, __ATOMIC_ACQUIRE) : Action(nullptr);
        if (a) a(target, context, nub, index);
        __atomic_store_n(&busy, 0u, __ATOMIC_SEQ_CST);
        return a != nullptr;
    }
};

// The three, and who is called when. `pending`: bit n set = interrupter n has an interrupt pending; for bit 0 the controller's own
// error bit counts too (the caller reads them).
template <class Action, class Target, class Nub> struct Sources {
    Source<Action, Target, Nub> source[kSources];
    volatile uint32_t open = 0, masked = 0, burst = 0;
    uint64_t entries = 0, strays = 0, storms = 0, looks = 0;

    bool valid(int n) const { return n >= 0 && unsigned(n) < kSources; }
    // An interrupter asks, its source has a handler and is off: its work loop has not done the work yet. The line would come in again
    // at once and find nobody.
    bool waiting(uint32_t pending) const
    {
        for (unsigned n = 0; n < kSources; ++n)
            if ((pending >> n & 1u) && source[n].there() && !source[n].on()) return true;
        return false;
    }
    // The line's handler; `now()` reads `pending` from the controller. True: the line is to be masked now; enabling a source or the
    // next look takes the mask off. Masked when it came for nobody, when it came too often, and - as any level interrupt is kept off
    // while its work waits - when an interrupter still asks after its handler was called and left the work to its work loop.
    template <class Now> bool line(Now now)
    {
        ++entries;
        if (!__atomic_load_n(&open, __ATOMIC_SEQ_CST)) return true;
        if (__atomic_add_fetch(&burst, 1u, __ATOMIC_RELAXED) > kStorm) {
            ++storms;
            __atomic_store_n(&masked, 1u, __ATOMIC_SEQ_CST);
            return true;
        }
        const uint32_t pending = now();
        bool taken = false;
        for (unsigned n = 0; n < kSources; ++n)
            if ((pending >> n & 1u) && source[n].deliver(int(n))) {
                ++source[n].byLine;
                taken = true;
            }
        if (!taken) ++strays;
        else if (!waiting(now())) return false;
        __atomic_store_n(&masked, 1u, __ATOMIC_SEQ_CST);
        return true;
    }
    // The look, every millisecond, with interrupts off: whatever asks and was not served by the line. True: the line's mask comes off
    // (it was masked, and nobody is left that would make it come in for nothing).
    template <class Now> bool look(Now now)
    {
        ++looks;
        __atomic_store_n(&burst, 0u, __ATOMIC_RELAXED);
        if (!__atomic_load_n(&open, __ATOMIC_SEQ_CST)) return false;
        const uint32_t pending = now();
        for (unsigned n = 0; n < kSources; ++n)
            if ((pending >> n & 1u) && source[n].deliver(int(n))) ++source[n].byLook;
        if (!__atomic_load_n(&masked, __ATOMIC_SEQ_CST) || waiting(now())) return false;
        __atomic_store_n(&masked, 0u, __ATOMIC_SEQ_CST);
        return true;
    }
    // A source was enabled. True: the line's mask comes off.
    bool enabled(int n)
    {
        source[n].enable();
        return __atomic_load_n(&open, __ATOMIC_SEQ_CST) && __atomic_exchange_n(&masked, 0u, __ATOMIC_SEQ_CST);
    }
    void begin()
    {
        for (auto &s : source) {
            __atomic_store_n(&s.enabled, 0u, __ATOMIC_SEQ_CST);
            __atomic_store_n(&s.action, Action(nullptr), __ATOMIC_RELEASE);
            s.target = nullptr;
            s.context = nullptr;
            s.nub = nullptr;
        }
        __atomic_store_n(&masked, 1u, __ATOMIC_SEQ_CST);     // the line starts masked: until the first source is enabled
        __atomic_store_n(&open, 1u, __ATOMIC_SEQ_CST);
    }
    // No delivery after this returns true.
    template <class Wait> bool end(Wait waitMs, unsigned budgetMs)
    {
        __atomic_store_n(&open, 0u, __ATOMIC_SEQ_CST);
        bool idle = true;
        for (auto &s : source) {
            __atomic_store_n(&s.enabled, 0u, __ATOMIC_SEQ_CST);
            unsigned waited = 0;
            while (__atomic_load_n(&s.busy, __ATOMIC_SEQ_CST) && waited++ < budgetMs) waitMs(1);
            idle = idle && !__atomic_load_n(&s.busy, __ATOMIC_SEQ_CST);
        }
        return idle;
    }
};

// What the controller's registers say, for `pending`. `iman`: the interrupt management registers of interrupters 0 to 2; `status`:
// USBSTS. Bit 0 of IMAN is "interrupt pending"; USBSTS bit 2 is the host system error, which belongs to the first source.
inline uint32_t pending(const uint32_t iman[kSources], uint32_t status)
{
    uint32_t bits = 0;
    for (unsigned n = 0; n < kSources; ++n)
        if (iman[n] != 0xffffffffu && (iman[n] & 1u)) bits |= 1u << n;
    if (status != 0xffffffffu && (status & 4u)) bits |= 1u;
    return bits;
}

// A 64-bit register of this controller is two 32-bit ones, and of a pair written the high half goes first (Linux gives every DWC3
// host the "write-64-hi-lo" quirk; UniXNU's QcomDwc3 and that project's Reg64.h do the same on top of the same driver).
template <class Window> uint64_t read64(Window &w, uint32_t offset)
{
    const uint64_t low = w.load(offset);
    return low | uint64_t(w.load(offset + 4)) << 32;
}
template <class Window> void write64(Window &w, uint32_t offset, uint64_t value)
{
    w.store(offset + 4, uint32_t(value >> 32));
    w.barrier();
    w.store(offset, uint32_t(value));
    w.barrier();
}

}  // namespace surfaceUsb
