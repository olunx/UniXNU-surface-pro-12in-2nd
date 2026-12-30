// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wi-Fi's 6 GHz band for macOS (Surface Pro 12-inch 2nd Edition), 2026-12-30. Written without a run on the device.
//
// The radio (WCN7850) and its driver (UniXNU/Ath12kWifi) have the band, and with the country learnt from the networks around the
// driver's own list has its channels in use (build 02de268, in Singapore: "regdom SG channels: hw=101 active=62 (2g=13 5g=25 dfs=16
// 6g=24)"). macOS never saw it for two reasons, both in UniXNU-sheng's network side, which this port builds from
// (scripts/surface-wifi-net.py): the list of channels the card is said to support has 2.4 and 5 GHz alone (WifiLink.h
// sheng_wifi_supported_frequencies), and of the channels a scan names only those two bands go to the radio (WifiScan.h
// sheng_wifi_channel_mhz), because a scan of all 59 channels of the band, on which the radio only listens, took most of eleven
// seconds, longer than a scan is waited for. A scan with no channel named leaves the band out in the driver itself (nw_sta.c).
//
// Here: the card's list gets the band's channels the radio's own list has in use, and a scan's 6 GHz channels go to the radio - all of
// them when they are few, and of many only the fifteen every access point of the band can be found on (the "preferred scanning
// channels", every fourth 20 MHz channel from 5: IEEE 802.11ax-2021, 26.17.2.3). Without the switch every answer is UniXNU-sheng's,
// value for value (tests/surface-wifi6.cpp holds the two beside each other).
#ifndef SURFACE_WIFI6_H
#define SURFACE_WIFI6_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SURFACE_WIFI_CHANNEL_2GHZ 0x8u
#define SURFACE_WIFI_CHANNEL_5GHZ 0x10u
#define SURFACE_WIFI_CHANNEL_6GHZ 0x2000u        // UniXNU-sheng WifiLink.h SHENG_APPLE80211_C_FLAG_6GHZ: what its results carry
#define SURFACE_WIFI_SCAN_ENTRY 12u               // {version, channel, flags}
#define SURFACE_WIFI_SCAN_READ 128u               // entries read; a longer list is every band
#define SURFACE_WIFI_SCAN_MOST 64u                // frequencies the driver takes for one scan
#define SURFACE_WIFI6_ALL 24u                     // more 6 GHz channels than this in one scan: the preferred ones alone

// MHz of a 20 MHz channel of the 6 GHz band (1, 5, 9 ... 233), 0 for anything else.
static inline uint32_t surface_wifi6_mhz(uint32_t channel)
{
    return channel >= 1 && channel <= 233 && channel % 4 == 1 ? 5950 + 5 * channel : 0;
}
static inline int surface_wifi6_preferred(uint32_t mhz)
{
    return mhz >= 5975 && mhz <= 7095 && (mhz - 5975) % 80 == 0;      // channels 5, 21, 37 ... 229
}
static inline uint32_t surface_wifi_channel_mhz(uint32_t channel, uint32_t flags, int six)
{
    if (flags & SURFACE_WIFI_CHANNEL_2GHZ) return channel == 14 ? 2484 : channel >= 1 && channel <= 13 ? 2407 + 5 * channel : 0;
    if (flags & SURFACE_WIFI_CHANNEL_5GHZ) return channel >= 1 && channel <= 196 ? 5000 + 5 * channel : 0;
    if (six && (flags & SURFACE_WIFI_CHANNEL_6GHZ)) return surface_wifi6_mhz(channel);
    return 0;
}

// What a scan's list of channels held, for the log.
struct surface_wifi_scan_bands {
    uint32_t entries, low, mid, six, other, other_flags, sent, six_sent;
};

static inline uint32_t surface_wifi_u32(const uint8_t *at) { uint32_t v; memcpy(&v, at, 4); return v; }

// The distinct frequencies a scan names, into mhz; 0 for every band (no list, none this driver takes, a list longer than is read or
// past what was copied, more than SURFACE_WIFI_SCAN_MOST of 2.4 and 5 GHz). The order is the request's; when all do not fit, 2.4 and
// 5 GHz come first.
static inline uint32_t surface_wifi_scan_frequencies(const uint8_t *req, size_t size, uint32_t count_at, uint32_t list_at, uint32_t mhz[SURFACE_WIFI_SCAN_MOST],
                                                     int six, struct surface_wifi_scan_bands *bands)
{
    struct surface_wifi_scan_bands none;
    if (!bands) bands = &none;
    memset(bands, 0, sizeof *bands);
    if (!req || size < (size_t)count_at + 4u) return 0;
    const uint32_t count = surface_wifi_u32(req + count_at);
    bands->entries = count;
    if (!count || count > SURFACE_WIFI_SCAN_READ || size < (size_t)list_at + (size_t)count * SURFACE_WIFI_SCAN_ENTRY) return 0;
    uint32_t low[SURFACE_WIFI_SCAN_MOST], high[SURFACE_WIFI_SCAN_READ], order[SURFACE_WIFI_SCAN_READ];
    uint32_t lows = 0, highs = 0, all = 0, preferred = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *entry = req + list_at + i * SURFACE_WIFI_SCAN_ENTRY;
        const uint32_t channel = surface_wifi_u32(entry + 4), flags = surface_wifi_u32(entry + 8);
        if (flags & SURFACE_WIFI_CHANNEL_2GHZ) ++bands->low;
        else if (flags & SURFACE_WIFI_CHANNEL_5GHZ) ++bands->mid;
        else if (flags & SURFACE_WIFI_CHANNEL_6GHZ) ++bands->six;
        else {
            ++bands->other;
            bands->other_flags |= flags;
        }
        const uint32_t f = surface_wifi_channel_mhz(channel, flags, six);
        if (!f) continue;
        uint32_t seen = 0;
        while (seen < all && order[seen] != f) ++seen;
        if (seen < all) continue;
        order[all++] = f;
        if (f >= 5925) {
            high[highs++] = f;
            if (surface_wifi6_preferred(f)) ++preferred;
        } else {
            if (lows == SURFACE_WIFI_SCAN_MOST) return 0;
            low[lows++] = f;
        }
    }
    // Few 6 GHz channels: as asked. Many: the preferred ones alone, if there are any among them.
    const int thin = highs > SURFACE_WIFI6_ALL && preferred;
    uint32_t n = 0;
    if (!thin && lows + highs <= SURFACE_WIFI_SCAN_MOST) {
        for (uint32_t i = 0; i < all; ++i) mhz[n++] = order[i];
    } else {
        for (uint32_t i = 0; i < lows; ++i) mhz[n++] = low[i];
        for (uint32_t i = 0; i < highs && n < SURFACE_WIFI_SCAN_MOST; ++i)
            if (!thin || surface_wifi6_preferred(high[i])) mhz[n++] = high[i];
    }
    bands->sent = n;
    for (uint32_t i = 0; i < n; ++i) bands->six_sent += mhz[i] >= 5925;
    return n;
}

// A channel of the radio's own list (UniXNU/Ath12kWifi nw_wifi_channels_get: frequency, band 0/1/2, flags with bit 0 "not in use here"
// and bit 7 "no 20 MHz") that goes into the list of what the card supports: of the 6 GHz band, in use, a 20 MHz channel.
static inline int surface_wifi6_listed(uint32_t mhz, uint32_t band, uint32_t flags)
{
    return band == 2 && !(flags & 0x81u) && mhz >= 5955 && mhz <= 7115 && (mhz - 5955) % 20 == 0;
}

#endif
