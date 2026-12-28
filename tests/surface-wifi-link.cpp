// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++17 -Ipackage/yoga-usb tests/surface-wifi-link.cpp
// SurfaceWifiLink.h: when the password helper is ended so that it connects anew, from the two session numbers alone.
#include "SurfaceWifiLink.h"
#include <cassert>
#include <cstdio>
using namespace surfaceWifiLink;

int main()
{
    Watch w = {};
    // No helper yet (the first one ends at 15 s for want of the driver), then a helper the core holds: nothing, however long.
    for (uint64_t t = 0; t < 600000; t += 1000) assert(next(w, t < 25000 ? 0 : 1, t < 25000 ? 0 : 1, t) == kNothing);

    // Boot 45: the core lets go of session 1 (it holds none), the helper's socket stays open. Nothing on the first look, asked to
    // end on the second, nothing while it ends.
    assert(next(w, 1, 0, 160000) == kNothing);
    assert(next(w, 1, 0, 161000) == kAsk);
    assert(next(w, 1, 0, 162000) == kNothing && next(w, 1, 0, 165000) == kNothing);
    // It went: its socket closed, launchd started another, the core holds that one. All is forgotten.
    assert(next(w, 0, 0, 166000) == kNothing);
    assert(next(w, 2, 2, 176000) == kNothing && w.seen == 0 && w.step == 0);

    // A helper that does not end when asked is ended by force five seconds on, once, and then left alone.
    assert(next(w, 2, 0, 200000) == kNothing && next(w, 2, 0, 201000) == kAsk);
    assert(next(w, 2, 0, 205000) == kNothing);
    assert(next(w, 2, 0, 206000) == kForce);
    for (uint64_t t = 207000; t < 400000; t += 1000) assert(next(w, 2, 0, t) == kNothing);

    // One look alone is not enough: the instant in which a new helper is connected and the note of it is not taken yet.
    w = Watch{};
    assert(next(w, 3, 0, 1000) == kNothing && next(w, 3, 3, 2000) == kNothing && next(w, 3, 0, 3000) == kNothing);
    assert(next(w, 3, 3, 4000) == kNothing);
    // The core holding another helper's session counts as not holding this one; a new helper starts the count again.
    assert(next(w, 3, 4, 5000) == kNothing);
    assert(next(w, 5, 4, 6000) == kNothing && next(w, 5, 4, 7000) == kAsk);
    puts("PASS");
    return 0;
}
