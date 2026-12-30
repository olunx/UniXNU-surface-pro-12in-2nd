// SPDX-License-Identifier: BSD-2-Clause-Patent
// The interrupt sources macOS's own USB driver gets (package/yoga-usb/SurfaceUsbSources.h), against a model of that driver's three
// handlers and of a controller whose line carries interrupter 0 alone, or all three. Run by tests/surface-usb-apple.sh.
#include "SurfaceUsbSources.h"
#include <cassert>
#include <cstdio>
#include <vector>

namespace {
struct Nub {};
struct Target {};
using Action = void (*)(Target *, void *, Nub *, int);
using Set = surfaceUsb::Sources<Action, Target, Nub>;

// The controller and the driver above it. An interrupter with an event asks (pending) until its handler's work is done; the handler,
// as a level source's filter does, disables its source and leaves the work to the work loop, which enables it again.
struct Model {
    Set set;
    Nub nub;
    Target target;
    uint32_t pending = 0, wired = 1;                     // bits: interrupters asking; interrupters the line carries
    unsigned work[3] = {}, done[3] = {}, filters[3] = {};
    bool lineMasked = true;
    unsigned lineEntries = 0;
    static void handler(Target *, void *context, Nub *, int index)
    {
        Model *m = static_cast<Model *>(context);
        ++m->filters[index];
        if (!(m->pending >> index & 1u)) return;         // not this one's: nothing to do
        m->set.source[index].disable();
        ++m->work[index];
    }
    void start(unsigned count = 3)
    {
        set.begin();
        for (unsigned n = 0; n < count; ++n) {
            assert(set.source[n].install(&target, handler, this, &nub));
            assert(!set.source[n].on());                 // registered is not enabled
            if (set.enabled(int(n))) lineMasked = false;
        }
    }
    bool asserted() const { return (pending & wired) != 0; }
    // The line, as often as it comes in before something stops it; at most `limit` entries.
    unsigned line(unsigned limit = 1000)
    {
        unsigned n = 0;
        while (!lineMasked && asserted() && n < limit) {
            ++n;
            ++lineEntries;
            if (set.line([&] { return pending; })) lineMasked = true;
        }
        return n;
    }
    void look()
    {
        if (set.look([&] { return pending; })) lineMasked = false;
    }
    // The work loop: every handler's work done, the interrupter quiet, the source on again.
    void workLoop()
    {
        for (int n = 0; n < 3; ++n)
            while (work[n]) {
                --work[n];
                ++done[n];
                pending &= ~(1u << n);
                if (set.enabled(n)) lineMasked = false;
            }
    }
};

void wiredToTheFirstAlone()
{
    Model m;
    m.start();
    assert(!m.lineMasked);
    // A command completes: the line comes in once, the first handler takes it.
    m.pending = 1;
    assert(m.line() == 1 && m.work[0] == 1 && m.set.source[0].byLine == 1);
    // It still asks until the work loop has run: the line is masked for that long and does not come in for nothing.
    assert(m.lineMasked && m.line() == 0 && m.set.strays == 0);
    m.workLoop();
    assert(m.done[0] == 1 && !m.pending && !m.lineMasked);
    // A transfer completes on interrupter 1: no line. The look serves it within its millisecond.
    m.pending = 2;
    assert(m.line() == 0);
    m.look();
    assert(m.work[1] == 1 && m.set.source[1].byLook == 1 && m.set.source[1].byLine == 0);
    m.look();                                            // the handler disabled its source: not called a second time
    assert(m.filters[1] == 1);
    m.workLoop();
    assert(m.done[1] == 1);
    // Isochronous the same.
    m.pending = 4;
    m.look();
    m.workLoop();
    assert(m.done[2] == 1 && m.set.source[2].byLook == 1);
    // Nothing asks: the look calls nobody.
    const unsigned before = m.filters[0] + m.filters[1] + m.filters[2];
    for (int i = 0; i < 100; ++i) m.look();
    assert(m.filters[0] + m.filters[1] + m.filters[2] == before);
    assert(m.set.strays == 0 && m.set.storms == 0);
}

void wiredToAllThree()
{
    Model m;
    m.wired = 7;
    m.start();
    // A transfer's interrupter asks: the line comes in once and the second handler is called from it.
    m.pending = 2;
    assert(m.line() == 1 && m.work[1] == 1 && m.set.source[1].byLine == 1 && m.filters[0] == 0);
    // Its work is not done yet and the line is still up: it does not come in again and again.
    assert(m.lineMasked && m.line() == 0 && m.set.strays == 0);
    // The look does not unmask while the interrupter still waits for its work loop.
    m.look();
    assert(m.lineMasked && m.filters[1] == 1);
    // The work loop finishes and enables: the mask comes off.
    m.workLoop();
    assert(!m.lineMasked && m.done[1] == 1);
    // Two at once.
    m.pending = 5;
    assert(m.line() == 1 && m.work[0] == 1 && m.work[2] == 1);
    m.workLoop();
    assert(!m.lineMasked && m.done[0] == 1 && m.done[2] == 1 && m.set.storms == 0);
}

void aLineThatDoesNotStop()
{
    // Something holds the line up that no handler makes quiet (bit 0 asks, the handler takes it, and it asks again at once).
    Model m;
    m.start();
    m.pending = 1;
    unsigned entries = 0;
    for (int i = 0; i < 200 && !m.lineMasked; ++i) {
        entries += m.line(1);
        m.workLoop();
        m.pending = 1;                                   // and again
    }
    assert(m.lineMasked && entries == surfaceUsb::kStorm + 1 && m.set.storms == 1);
    // The next look serves the source itself and starts the count anew; the mask comes off when that work is done.
    const uint64_t served = m.set.source[0].byLook;
    m.look();
    assert(m.set.source[0].byLook == served + 1 && m.lineMasked && m.set.burst == 0);
    m.workLoop();
    assert(!m.lineMasked);
    // With nothing asking, a look alone takes the mask of a line that came for nobody off again.
    m.pending = 0;
    m.wired = 0;
    assert(m.set.line([] { return 0u; }) && m.set.strays == 1);
    m.lineMasked = true;
    m.look();
    assert(!m.lineMasked);
}

void registeringAndLeaving()
{
    Model m;
    m.start(1);                                          // the driver took the first source alone
    assert(m.set.source[0].there() && !m.set.source[1].there());
    m.pending = 2;
    m.look();                                            // nobody to call, nothing happens
    assert(m.filters[1] == 0 && !m.set.waiting(m.pending));
    // A second registration of a taken source is refused; after removing it is free again (the event source is added to a work loop,
    // taken off and added again within one start).
    assert(!m.set.source[0].install(&m.target, Model::handler, &m, &m.nub));
    unsigned waits = 0;
    assert(m.set.source[0].remove([&](unsigned) { ++waits; }, 10) && waits == 0);
    assert(m.set.source[0].install(&m.target, Model::handler, &m, &m.nub) && !m.set.source[0].on());
    // A removal while a delivery is under way waits for it, and says so if it does not end.
    m.set.source[0].busy = 1;
    assert(!m.set.source[0].deliver(0) && m.set.source[0].met == 1);
    assert(!m.set.source[0].remove([&](unsigned) { ++waits; }, 10) && waits == 10);
    m.set.source[0].busy = 0;
    // After the end nothing is delivered, by the line or by the look, and the line is to be masked.
    m.start();
    assert(m.set.end([](unsigned) {}, 10));
    m.pending = 7;
    const unsigned before = m.filters[0] + m.filters[1] + m.filters[2];
    assert(m.set.line([&] { return m.pending; }));
    assert(!m.set.look([&] { return m.pending; }));
    assert(m.filters[0] + m.filters[1] + m.filters[2] == before);
    assert(!m.set.valid(3) && !m.set.valid(-1) && m.set.valid(2));
}

void registers()
{
    const uint32_t quiet[3] = {2, 2, 2}, second[3] = {2, 3, 2}, gone[3] = {0xffffffffu, 0xffffffffu, 0xffffffffu};
    assert(surfaceUsb::pending(quiet, 0) == 0);
    assert(surfaceUsb::pending(second, 0x8) == 2);       // "an interrupt is pending somewhere" is not the first source's
    assert(surfaceUsb::pending(quiet, 0x4) == 1);        // the controller's error is
    assert(surfaceUsb::pending(gone, 0xffffffffu) == 0); // a controller that is not there asks for nothing
    struct Window {
        std::vector<std::pair<uint32_t, uint32_t>> stores;
        unsigned barriers = 0;
        uint32_t words[4] = {0x89abcdef, 0x01234567, 0, 0};
        uint32_t load(uint32_t offset) { return words[offset / 4]; }
        void store(uint32_t offset, uint32_t value) { stores.push_back({offset, value}); words[offset / 4] = value; }
        void barrier() { ++barriers; }
    } w;
    assert(surfaceUsb::read64(w, 0) == 0x0123456789abcdefull);
    surfaceUsb::write64(w, 8, 0x1122334455667788ull);
    assert(w.stores.size() == 2 && w.stores[0].first == 12 && w.stores[0].second == 0x11223344 && w.stores[1].first == 8 && w.stores[1].second == 0x55667788 && w.barriers == 2);
}
}  // namespace

int main()
{
    wiredToTheFirstAlone();
    wiredToAllThree();
    aLineThatDoesNotStop();
    registeringAndLeaving();
    registers();
    std::puts("surface-usb-apple: the driver's three interrupt sources served by a line that carries one interrupter or all, a line that does not stop held to 64 entries a look, 64-bit registers high half first: PASS");
    return 0;
}
