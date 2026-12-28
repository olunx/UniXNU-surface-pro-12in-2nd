// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Wi-Fi core and its password helper (unixnu-wpa_supplicant) talk through a kernel control socket (SurfaceWifiStack.cpp). The core
// lets go of the helper by itself when the helper does not take what the core has to tell it (128 messages or 512 KiB waiting,
// nw_control.c of UniXNU/Ath12kWifi); it then closes the radio. The helper's socket stays open and nothing tells the helper, so it
// waits for ever and Wi-Fi is gone until the next start (build 8367275, boot 45: 78.9 s into a connection, while AirDrop received a
// file; closed=1, opened stayed 1, the helper lived until shutdown, no frame came in for the last 180 s). What is decided from the
// two session numbers alone is here, so that the host test has it (tests/surface-wifi-link.cpp).
#pragma once
#include <stdint.h>

namespace surfaceWifiLink {
struct Watch { uint64_t session, toldMs; uint32_t seen, step; };    // step: 0 nothing done, 1 asked to end, 2 ended by force
enum { kNothing = 0, kAsk = 15, kForce = 9 };                         // the signals: SIGTERM, SIGKILL

// helper: the session of the helper whose socket is open (0: none). core: the session the core holds (0: none). Looked at once a
// second. The helper is ended, so that launchd starts it again and it connects anew, when the core has held another session or none
// on two looks in a row: one look alone could be the instant between a helper's connecting and this file's taking note of it.
// Asked first; by force when it is still there five seconds later; then nothing more for that helper.
inline int next(Watch &w, uint64_t helper, uint64_t core, uint64_t nowMs)
{
    if (!helper || helper == core) { w = Watch{}; return kNothing; }
    if (w.session != helper) { w = Watch{}; w.session = helper; }
    if (w.seen < 2 && ++w.seen < 2) return kNothing;
    if (w.step == 0) { w.step = 1; w.toldMs = nowMs; return kAsk; }
    if (w.step == 1 && nowMs - w.toldMs >= 5000) { w.step = 2; return kForce; }
    return kNothing;
}
}  // namespace surfaceWifiLink
