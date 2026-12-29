// SPDX-License-Identifier: BSD-2-Clause-Patent
// The router's flow control answered as the protocol has it, 2026-12-29.
//
// A sender on the IPC router counts the packets it has sent to one port of ours. With the fifth it asks for an answer (confirm_rx in the
// packet's header), and from the tenth on it sends that port nothing more until a RESUME_TX names it: the packet goes from our port to the
// sender's node and port, and its words are *our* node and port, the destination the sender may go on sending to. UniXNU-sheng's
// QcomQrtr.c, which this port compiles as it is, answers from the control port and names the sender's own address; the sound processor
// matches that to nothing. The OnePlus Pad 2 Pro port found the same with its Wi-Fi firmware, which sent nothing after its tenth packet
// (yzddmr6/onepluspad-2pro-macos 4c19514f, drivers/soc/wifi/Sm8750Wifi/WifiQrtr.c, resume_tx, BSD-2-Clause-Patent: the fact is taken
// from there, the code here is this port's).
//
// What it explains on this machine: build 1621796 heard six answers to some eighty questions for sensors by name, and not one value from the
// two sensors that were switched on; build 9366261 heard five answers, all of them before the sensors were up, and then nothing. Ten
// packets each time: the answers and the service's replies to the first requests. The sound itself goes over another channel, and the
// processor asks where its parts are four times, so nothing else ever came to the tenth packet.
//
// seen() is given every packet as it comes in, before QcomQrtr.c, whose own answer still goes out and does no harm; turn() sends what is
// owed and keeps what the link would not take. tests/surface-router-flow.cpp
#pragma once
#include <stdint.h>

namespace surfaceRouter {
constexpr uint32_t kHeader = 32, kWords = 20, kData = 1, kResume = 7, kOwedMost = 6;
struct Flow {
    struct Owed { uint32_t node, port, ours; } owed[kOwedMost];
    uint32_t count;
    uint32_t asked, sent, forgotten;                        // packets that asked for an answer; answers sent; answers that found no room in the list

    static uint32_t rd(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
    static void wr(uint8_t *p, uint32_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); p[2] = uint8_t(v >> 16); p[3] = uint8_t(v >> 24); }

    // One packet from the link: a data packet whose sender waits for the answer is noted.
    void seen(const uint8_t *packet, uint32_t length)
    {
        if (!packet || length < kHeader || rd(packet) != 1 || rd(packet + 4) != kData || !rd(packet + 16)) return;
        if (rd(packet + 20) > length - kHeader) return;                                 // not a whole packet: QcomQrtr.c drops it too
        const Owed one = {rd(packet + 8), rd(packet + 12), rd(packet + 28)};
        ++asked;
        for (uint32_t n = 0; n < count; ++n) if (owed[n].node == one.node && owed[n].port == one.port && owed[n].ours == one.ours) return;
        if (count == kOwedMost) { ++forgotten; return; }
        owed[count++] = one;
    }
    // The answer to one sender, a whole packet of kHeader + kWords bytes.
    static void answer(uint8_t *out, uint32_t ourNode, const Owed &to)
    {
        for (uint32_t n = 0; n < kHeader + kWords; ++n) out[n] = 0;
        wr(out, 1);
        wr(out + 4, kResume);
        wr(out + 8, ourNode);
        wr(out + 12, to.ours);
        wr(out + 20, kWords);
        wr(out + 24, to.node);
        wr(out + 28, to.port);
        wr(out + kHeader, kResume);
        wr(out + kHeader + 4, ourNode);
        wr(out + kHeader + 8, to.ours);
    }
    // What is owed is sent; send returns 0 when the link took the packet. What it does not take stays owed.
    template <typename Send> void turn(uint32_t ourNode, Send send)
    {
        uint32_t kept = 0;
        for (uint32_t n = 0; n < count; ++n) {
            uint8_t packet[kHeader + kWords];
            answer(packet, ourNode, owed[n]);
            if (send(packet, kHeader + kWords)) owed[kept++] = owed[n];
            else ++sent;
        }
        count = kept;
    }
};
}  // namespace surfaceRouter
