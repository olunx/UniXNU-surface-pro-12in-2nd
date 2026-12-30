// SPDX-License-Identifier: BSD-2-Clause-Patent
// The 6 GHz band's channels in scans and in the card's list (package/yoga-usb/SurfaceWifi6.h), beside UniXNU-sheng's WifiScan.h, whose
// answers this port's must be value for value while the band is off. Run by tests/surface-wifi6.sh.
#include "SurfaceWifi6.h"
#include "WifiScan.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
struct Entry { uint32_t channel, flags; };
std::vector<uint8_t> request(uint32_t count_at, uint32_t list_at, const std::vector<Entry> &entries, uint32_t claimed = ~0u)
{
    std::vector<uint8_t> r(list_at + entries.size() * 12 + 8, 0);
    const uint32_t count = claimed == ~0u ? uint32_t(entries.size()) : claimed;
    memcpy(r.data() + count_at, &count, 4);
    for (size_t i = 0; i < entries.size(); ++i) {
        const uint32_t e[3] = {1, entries[i].channel, entries[i].flags};
        memcpy(r.data() + list_at + i * 12, e, 12);
    }
    return r;
}
std::vector<uint32_t> ours(const std::vector<uint8_t> &r, uint32_t count_at, uint32_t list_at, int six, surface_wifi_scan_bands *bands = nullptr, size_t size = ~size_t(0))
{
    uint32_t mhz[SURFACE_WIFI_SCAN_MOST];
    const uint32_t n = surface_wifi_scan_frequencies(r.data(), size == ~size_t(0) ? r.size() : size, count_at, list_at, mhz, six, bands);
    return std::vector<uint32_t>(mhz, mhz + n);
}
std::vector<uint32_t> theirs(const std::vector<uint8_t> &r, uint32_t count_at, uint32_t list_at, size_t size = ~size_t(0))
{
    uint32_t mhz[SHENG_WIFI_SCAN_FREQUENCIES];
    const uint32_t n = sheng_wifi_scan_frequencies(r.data(), size == ~size_t(0) ? r.size() : size, count_at, list_at, mhz);
    return std::vector<uint32_t>(mhz, mhz + n);
}
std::vector<Entry> band24() { std::vector<Entry> e; for (uint32_t c = 1; c <= 13; ++c) e.push_back({c, 0x8 | 0x2}); return e; }
std::vector<Entry> band5()
{
    std::vector<Entry> e;
    for (uint32_t c : {36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165}) e.push_back({c, 0x10 | 0x2});
    return e;
}
std::vector<Entry> band6(uint32_t first = 1, uint32_t last = 233) { std::vector<Entry> e; for (uint32_t c = first; c <= last; c += 4) e.push_back({c, 0x2000 | 0x2}); return e; }
std::vector<Entry> join(std::vector<Entry> a, const std::vector<Entry> &b) { a.insert(a.end(), b.begin(), b.end()); return a; }

void offIsTheOriginal()
{
    static_assert(SURFACE_WIFI_SCAN_MOST == SHENG_WIFI_SCAN_FREQUENCIES && SURFACE_WIFI_SCAN_READ == SHENG_WIFI_SCAN_CHANNELS_READ && SURFACE_WIFI_SCAN_ENTRY == SHENG_WIFI_SCAN_CHANNEL_ENTRY &&
                  SURFACE_WIFI_CHANNEL_2GHZ == SHENG_WIFI_CHANNEL_2GHZ && SURFACE_WIFI_CHANNEL_5GHZ == SHENG_WIFI_CHANNEL_5GHZ, "the same request as UniXNU-sheng reads");
    for (uint32_t c = 0; c < 260; ++c)
        for (uint32_t f : {0x0u, 0x8u, 0x10u, 0x2000u, 0x18u, 0x2008u, 0x2010u, 0x402u})
            assert(surface_wifi_channel_mhz(c, f, 0) == sheng_wifi_channel_mhz(c, f));
    // Requests of every shape, the two beside each other: both places a list can be at, counts that lie, lists cut short.
    srand(20261230);
    const uint32_t flags[] = {0x8 | 0x2, 0x10 | 0x2, 0x10 | 0x400, 0x2000 | 0x2, 0x2, 0x2000 | 0x800, 0x8 | 0x10};
    unsigned empty = 0, full = 0;
    for (int round = 0; round < 20000; ++round) {
        const bool multiple = rand() & 1;
        const uint32_t count_at = multiple ? SHENG_WIFI_SCAN_MULTIPLE_CHANNEL_COUNT : SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT, list_at = count_at + 4;
        std::vector<Entry> e(rand() % 140);
        for (auto &x : e) x = {uint32_t(rand() % 240), flags[rand() % 7]};
        const uint32_t claimed = rand() % 8 ? ~0u : uint32_t(rand() % 200);
        const auto r = request(count_at, list_at, e, claimed);
        const size_t size = rand() % 6 ? r.size() : size_t(rand()) % (r.size() + 1);
        const auto a = ours(r, count_at, list_at, 0, nullptr, size), b = theirs(r, count_at, list_at, size);
        assert(a == b);
        (a.empty() ? empty : full)++;
    }
    assert(empty > 1000 && full > 1000);
    // More 2.4 and 5 GHz channels than the driver takes: every band, as the original says, with the band on as well.
    std::vector<Entry> many;
    for (uint32_t c = 1; c <= 70; ++c) many.push_back({c, 0x10});
    const auto r = request(SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT, SHENG_WIFI_SCAN_ONE_CHANNELS, many);
    assert(theirs(r, SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT, SHENG_WIFI_SCAN_ONE_CHANNELS).empty() && ours(r, SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT, SHENG_WIFI_SCAN_ONE_CHANNELS, 0).empty() &&
           ours(r, SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT, SHENG_WIFI_SCAN_ONE_CHANNELS, 1).empty());
}

void theBandInScans()
{
    const uint32_t at = SHENG_WIFI_SCAN_MULTIPLE_CHANNEL_COUNT, list = SHENG_WIFI_SCAN_MULTIPLE_CHANNELS;
    assert(surface_wifi6_mhz(1) == 5955 && surface_wifi6_mhz(93) == 6415 && surface_wifi6_mhz(233) == 7115 && !surface_wifi6_mhz(2) && !surface_wifi6_mhz(237) && !surface_wifi6_mhz(0));
    unsigned preferred = 0;
    for (uint32_t c = 1; c <= 233; c += 4) preferred += surface_wifi6_preferred(surface_wifi6_mhz(c));
    assert(preferred == 15 && surface_wifi6_preferred(5975) && surface_wifi6_preferred(7095) && !surface_wifi6_preferred(5955) && !surface_wifi6_preferred(5180));
    surface_wifi_scan_bands bands;
    // What a country with the lower part of the band has (Singapore: 24 channels): all of them, as asked.
    auto got = ours(request(at, list, band6(1, 93)), at, list, 1, &bands);
    assert(got.size() == 24 && got.front() == 5955 && got.back() == 6415 && bands.six == 24 && bands.six_sent == 24 && bands.sent == 24 && !bands.other);
    // The whole band: the fifteen every access point can be found on.
    got = ours(request(at, list, band6()), at, list, 1, &bands);
    assert(got.size() == 15 && got.front() == 5975 && got.back() == 7095 && bands.six == 59 && bands.six_sent == 15);
    // Every band in one list (97 channels): 2.4 and 5 GHz whole and first, then the fifteen.
    got = ours(request(at, list, join(join(band6(), band24()), band5())), at, list, 1, &bands);
    assert(got.size() == 13 + 25 + 15 && got[0] == 2412 && got[37] == 5825 && got[38] == 5975 && bands.low == 13 && bands.mid == 25 && bands.six == 59 && bands.sent == 53);
    // The two lower bands and the lower part of the upper one: 62, in the request's own order.
    got = ours(request(at, list, join(join(band24(), band6(1, 93)), band5())), at, list, 1, &bands);
    assert(got.size() == 62 && got[13] == 5955 && got[37] == 5180 && bands.six_sent == 24);
    // Twenty-eight channels none of which is a preferred one: nothing to thin them to, so as many as fit.
    std::vector<Entry> odd;
    for (uint32_t c = 1; odd.size() < 28; c += 4) if (!surface_wifi6_preferred(surface_wifi6_mhz(c))) odd.push_back({c, 0x2000});
    got = ours(request(at, list, odd), at, list, 1, &bands);
    assert(got.size() == 28);
    got = ours(request(at, list, join(join(band24(), band5()), odd)), at, list, 1, &bands);
    assert(got.size() == 64 && got[38] >= 5925 && bands.six_sent == 26);
    // A channel named twice goes once; a 40 MHz entry's channel that is no 20 MHz channel is passed over; flags of no band are counted.
    got = ours(request(at, list, {{5, 0x2000}, {5, 0x2000 | 0x400}, {3, 0x2000}, {7, 0x4}, {36, 0x10}}), at, list, 1, &bands);
    assert(got.size() == 2 && got[0] == 5975 && got[1] == 5180 && bands.six == 3 && bands.other == 1 && bands.other_flags == 0x4);
    // With the band off the same lists are the original's: the 6 GHz entries fall out, and a list of them alone is "every band".
    assert(ours(request(at, list, band6(1, 93)), at, list, 0, &bands).empty() && bands.six == 24 && !bands.sent);
    assert(ours(request(at, list, join(band24(), band6())), at, list, 0).size() == 13);
    // The card's list: of the radio's channels those of the band in use, 20 MHz ones.
    assert(surface_wifi6_listed(5955, 2, 0) && surface_wifi6_listed(6415, 2, 0x100) && !surface_wifi6_listed(6435, 2, 1) && !surface_wifi6_listed(5935, 2, 0) &&
           !surface_wifi6_listed(5180, 1, 0) && !surface_wifi6_listed(5955, 2, 0x80) && !surface_wifi6_listed(7135, 2, 0));
}
}  // namespace

int main()
{
    offIsTheOriginal();
    theBandInScans();
    std::puts("surface-wifi6: with the band off 20000 requests answered as UniXNU-sheng answers them; on, few channels as asked, many thinned to the fifteen preferred, 2.4 and 5 GHz first: PASS");
    return 0;
}
