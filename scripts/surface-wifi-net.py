#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Usage: surface-wifi-net.py <UniXNU-sheng package/WifiNet.cpp> <output.cpp>

This board's lines in the log of the network side of Wi-Fi. WifiNet.cpp is UniXNU-sheng's (a pinned checkout, not in this repository);
on the Surface the radio finds networks and the system never reads them (boots 18, 37 and 40), and the log could not say which side
lets them go: requests carried no name of who made them, and the end of a scan was told without a line. The copy written here adds:
who makes each request (the process's name; 900 of them, not 300, and since 2026-12-31 the reading of held networks apart, 60 of it), when a scan is asked for and with how many channels, when its end
is told and how long after, a request for the held results, and how many results a reader took. No name of a network and no address
is in any of them. Since round 67 it also tells each airportd that turns up that the driver is available (event 55).
2026-12-27 (the default since it found the owner's place in Apple's Maps on the device, build 9acee5b, boot 40; surface-loc=0 leaves it
out): after the end of a scan that went on the air and left networks held, the system is also told that
the held networks were renewed (event 15). Without it the location service never reads them: no place in Apple's Maps here, with
Location Services on, the service running and Maps allowed. From the OPPO Pad Mini port (hikkiflove/OPD2515-macOS, BSD-2-Clause-Patent,
commit 6194546 "notify Core Location when OPD2515 Wi-Fi scans refresh the BSS cache", board/opd2515/package/Opd2515WifiNet.cpp:
kEvScanCacheUpdated = 15 on 26C5035r, posted after event 10, never for a scan answered from the held list); that port declares a
virtual machine as this one does, and its location works.
2026-12-29 (after build 1621796 on the device, where the owner found the list of networks nearly empty): which held networks are handed
out goes by the last scan on the air and no longer by the clock alone, and a request for the held networks sends a scan of every channel
out beside its answer when the last one is a minute old (surface-rescan=0 leaves that out).
2026-12-30 (written without a device run): the 6 GHz band, by package/yoga-usb/SurfaceWifi6.h, which tells why macOS never saw it. With
switch x of the start under test (in every start since 2026-12-31, after builds 2dcf9b2 and a042203 joined a WPA3 network on the band;
surface-wifi6=0 is without) or kern.surface_wifi6=1 a scan's 6 GHz channels go to the radio and the card's list of channels has the
band's; without, every answer is the original's. Two more log lines: what bands a scan's channels were of, and how many channels the
card is said to have.
Every replacement must be found exactly once, so a change of the pinned source stops the build here."""
import sys
from pathlib import Path

CHANGES = [
    ('extern "C" int sheng_kev_post(struct kev_msg *) __asm__("_kev_post_msg");',
     'extern "C" int sheng_kev_post(struct kev_msg *) __asm__("_kev_post_msg");\n'
     'extern "C" void proc_selfname(char *, int);\n'
     'extern "C" int proc_selfpid(void);\n'
     'extern "C" unsigned surface_switch_get(const char *name, unsigned otherwise);   // SurfaceWifiStack.cpp: the switch list of this board\n'
     'static unsigned long long gSurfaceScanAsked, gSurfaceAirDone;   // when a scan was last asked for; when one on the air last ended'),
    ('  if (code != kEvScanDone || error) log(6, "wifi-net: event %u bytes %u -> %d", code, static_cast<unsigned>(length), error);\n}',
     '  if (code != kEvScanDone || error) log(6, "wifi-net: event %u bytes %u -> %d", code, static_cast<unsigned>(length), error);\n'
     # 2026-12-31, after build ff69f2d on the device: with the bands of what is held. The owner saw no 6 GHz network in the list of a start
     # that had joined a 5 GHz one at once, and the count alone does not say whether the scans of the band heard any while joined.
     '  else { static unsigned told; if (told++ < 40) { static nw_bss_info b; unsigned two = 0, five = 0, six = 0; const int held = nw_wifi_bss_count();\n'
     '    for (int i = 0; i < held && i < 256; ++i) if (!nw_wifi_bss_get(i, &b)) { if (b.freq_mhz < 3000u) ++two; else if (b.freq_mhz < 5925u) ++five; else ++six; }\n'
     '    log(6, "wifi-net: the end of scan %u is told: %d networks held (%u at 2.4 GHz, %u at 5, %u at 6), %llu ms after it was asked for", told, held, two, five, six,\n'
     '        static_cast<unsigned long long>(continuous_ms()) - gSurfaceScanAsked); } }\n}\n'
     '// Surface, round 67: the wireless daemon keeps "driver available" for each interface, and one it finds after its own start begins\n'
     '// at no; it then asks for no scan and joins nothing (yzddmr6/onepluspad-2pro-macos, WifiApple80211.h: event 55 of 27.3, a record of\n'
     '// 0xf8 bytes with the value at +8). It is told once for each airportd that turns up; surface-wifiavail=0 leaves it out.\n'
     'void surface_airportd_seen(const char *who) {\n'
     '  static int last, wanted = -1;\n'
     '  if (strcmp(who, "airportd")) return;\n'
     '  const int pid = proc_selfpid();\n'
     '  if (pid == last) return;\n'
     '  last = pid;\n'
     '  if (wanted < 0) { uint32_t v = 1; PE_parse_boot_argn("surface-wifiavail", &v, sizeof v); wanted = v != 0; }\n'
     '  uint32_t record[0xf8 / 4]; memset(record, 0, sizeof record); record[2] = 1;\n'
     '  if (wanted) post_event(55, record, sizeof record);\n'
     '  log(6, "wifi-net: airportd %d is here; told that the driver is available: %d", pid, wanted);\n'
     '}'),
    ('{ static unsigned said; if (said++ < 16) log(6, "wifi-net: scan request: scan type %u, ssid length %u, %d networks held", scanType, ssidLength, nw_wifi_bss_count()); }',
     '{ static unsigned said; gSurfaceScanAsked = continuous_ms();\n'
     '        if (said++ < 40) log(6, "wifi-net: scan %u asked for: type %u, a name of %u bytes, %u channels named, %d networks held", said, scanType, ssidLength, frequencies, nw_wifi_bss_count()); }'),
    ('void on_scan_done() { __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE); gScanCursor = 0; post_event(kEvScanDone, nullptr, 0); }',
     '// Surface, build 1621796: a held network is passed over when it was not heard in the minute before the last scan on the air ended (ten\n'
     '// minutes at the most). The pinned source passes over what was not heard for a minute by the clock, and macOS, once joined, asks for\n'
     '// scans rarely: a minute after the last one its list was down to the joined network.\n'
     'static bool surface_held_stale(uint32_t age_ms) {\n'
     '  const unsigned long long now = continuous_ms(), since = gSurfaceAirDone && now > gSurfaceAirDone ? now - gSurfaceAirDone : 0;\n'
     '  return age_ms > SHENG_WIFI_HELD_MS + (since < 600000ull ? since : 600000ull);\n'
     '}\n'
     'void surface_scan_done(bool air) {\n'
     '  if (air) gSurfaceAirDone = continuous_ms();\n'
     '  __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE); gScanCursor = 0; post_event(kEvScanDone, nullptr, 0);\n'
     '  static int wanted = -1; if (wanted < 0) wanted = surface_switch_get("loc", 1) == 1u;\n'
     '  const int held = nw_wifi_bss_count();\n'
     '  if (!wanted || !air || !gPower || held <= 0) return;\n'
     '  post_event(15, nullptr, 0);\n'
     '  static unsigned told; if (told++ < 20) log(6, "wifi-net: the held list is told as renewed (%u): %d held", told, held);\n'
     '}\n'
     'void on_scan_done() { surface_scan_done(true); }'),
    ('void cached_scan_done(thread_call_param_t, thread_call_param_t) { on_scan_done(); }',
     'void cached_scan_done(thread_call_param_t, thread_call_param_t) { surface_scan_done(false); }'),
    ('if (scanType == kScanTypeCached && nw_wifi_bss_count() > 0) { gScanCursor = 0; gResultsShown = 24; return 0; }',
     'if (scanType == kScanTypeCached && nw_wifi_bss_count() > 0) { static unsigned held; log(6, "wifi-net: the held networks are asked for (%u), no scan", ++held);\n'
     '        // Surface: when the last scan on the air is a minute old (after a sleep the module holds only the few channels the system asked\n'
     '        // for on waking), one of every channel goes out beside the answer, once a minute at the most, on a settled link or with none, and\n'
     '        // not while the system saves power. surface-rescan=0 leaves it out.\n'
     '        { const uint64_t at = continuous_ms(); static uint64_t last; static int wanted = -1; if (wanted < 0) wanted = surface_switch_get("rescan", 1) == 1u;\n'
     '          if (st.state != NW_STA_UP) gLinkUpMs = 0; else if (!gLinkUpMs) gLinkUpMs = at;\n'
     '          const uint32_t saving = effective_power_save();\n'
     '          const bool settled = st.state == NW_STA_UP ? at - gLinkUpMs >= SHENG_WIFI_LINK_SETTLE_MS : st.state < NW_STA_AUTH;\n'
     '          if (wanted && gPower && settled && saving != 1u && saving != 2u && sheng_power_read_mode() != SHENG_PM_LOW_POWER && !__atomic_load_n(&gScanning, __ATOMIC_ACQUIRE) &&\n'
     '              (!gSurfaceAirDone || at - gSurfaceAirDone >= 60000ull) && (!last || at - last >= 60000ull)) {\n'
     '            last = at;\n'
     '            if (!surface_scan_every_channel()) {\n'
     '              gScanning = 1; sheng_wifi_air_mark(&gAir, nullptr, 0, at); gLastPsScanMs = at; sheng_wifi_wake();\n'
     '              static unsigned told; if (told++ < 20) log(6, "wifi-net: the last scan on the air ended %llu s ago: one of every channel goes out beside the answer", gSurfaceAirDone ? static_cast<unsigned long long>(at - gSurfaceAirDone) / 1000 : 0ull);\n'
     '            } } }\n'
     '        gScanCursor = 0; gResultsShown = 24; return 0; }'),
    # 2026-12-30, the 6 GHz band (SurfaceWifi6.h; in every start, surface-wifi6=0 or kern.surface_wifi6=0 without): a scan's 6 GHz channels go to
    # the radio, and the card's list of channels has those of the band the radio's own list has in use.
    ('#include "WifiLink.h"\n',
     '#include "WifiLink.h"\n'
     '#include "SurfaceWifi6.h"\n'
     'extern "C" int surface_wifi6;                              // surface_optim_ctl.c: kern.surface_wifi6, -1 until it is set\n'
     'extern "C" unsigned surface_switch_get(const char *name, unsigned otherwise);\n'
     'static inline int surface_wifi6_on() { static int start = -1; if (start < 0) start = surface_switch_get("wifi6", 1) != 0u; return surface_wifi6 >= 0 ? surface_wifi6 != 0 : start; }\n'
     'static surface_wifi_scan_bands gSurfaceScanBands;\n'),
    ('void fill_channel(channel &c, uint32_t mhz, uint8_t bw_code = NW_BW_UNKNOWN) {',
     '// The scan of every channel this port sends out itself (below): with the band, the card\'s 2.4 and 5 GHz channels by name and the band\'s\n'
     '// preferred ones the radio has in use, since the driver\'s own "every channel" leaves the band out.\n'
     'static int surface_scan_every_channel() {\n'
     '  if (!surface_wifi6_on()) return nw_wifi_scan_frequencies(nullptr, 0, nullptr, 0);\n'
     '  enum { kRadio = 128 };\n'
     '  uint32_t mhz[SURFACE_WIFI_SCAN_MOST]; unsigned n = 0, six = 0;\n'
     '  const uint16_t *known = nullptr; const size_t count = sheng_wifi_supported_frequencies(&known);\n'
     '  for (size_t i = 0; i < count && n < SURFACE_WIFI_SCAN_MOST; ++i) mhz[n++] = known[i];\n'
     '  nw_wifi_channel *radio = static_cast<nw_wifi_channel *>(IOMallocData(kRadio * sizeof(nw_wifi_channel)));\n'
     '  const int have = radio ? nw_wifi_channels_get(radio, kRadio, nullptr) : 0;\n'
     '  for (int i = 0; i < have && n < SURFACE_WIFI_SCAN_MOST; ++i)\n'
     '    if (surface_wifi6_listed(radio[i].freq_mhz, radio[i].band, radio[i].flags) && surface_wifi6_preferred(radio[i].freq_mhz)) { mhz[n++] = radio[i].freq_mhz; six++; }\n'
     '  if (radio) IOFreeData(radio, kRadio * sizeof(nw_wifi_channel));\n'
     '  if (!six) return nw_wifi_scan_frequencies(nullptr, 0, nullptr, 0);\n'
     '  static unsigned told; if (told++ < 6) log(6, "wifi-net: the scan of every channel names %u, %u of them at 6 GHz", n, six);\n'
     '  return nw_wifi_scan_frequencies(nullptr, 0, mhz, n);\n'
     '}\n'
     'void fill_channel(channel &c, uint32_t mhz, uint8_t bw_code = NW_BW_UNKNOWN) {'),
    ('        frequencies = sheng_wifi_scan_frequencies(out.raw, rq.req_len < copied ? rq.req_len : copied, SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT,\n'
     '                                                  SHENG_WIFI_SCAN_ONE_CHANNELS, mhz);',
     '        frequencies = surface_wifi_scan_frequencies(out.raw, rq.req_len < copied ? rq.req_len : copied, SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT,\n'
     '                                                    SHENG_WIFI_SCAN_ONE_CHANNELS, mhz, surface_wifi6_on(), &gSurfaceScanBands);'),
    ('        if (!bad) frequencies = sheng_wifi_scan_frequencies(out.raw, held, SHENG_WIFI_SCAN_MULTIPLE_CHANNEL_COUNT, SHENG_WIFI_SCAN_MULTIPLE_CHANNELS, mhz);',
     '        if (!bad) frequencies = surface_wifi_scan_frequencies(out.raw, held, SHENG_WIFI_SCAN_MULTIPLE_CHANNEL_COUNT, SHENG_WIFI_SCAN_MULTIPLE_CHANNELS, mhz, surface_wifi6_on(), &gSurfaceScanBands);\n'
     '        { static unsigned told; const surface_wifi_scan_bands &b = gSurfaceScanBands;\n'
     '          if ((b.six || b.other) && told++ < 24) log(6, "wifi-net: scan channels: %u entries, %u at 2.4 GHz, %u at 5 GHz, %u at 6 GHz, %u of another kind (flags %x); %u go to the radio, %u of them at 6 GHz", b.entries, b.low, b.mid, b.six, b.other, b.other_flags, b.sent, b.six_sent); }'),
    ('    for (size_t i = 0; i < count; ++i) { fill_channel(*reinterpret_cast<channel *>(&out.chans.list[n]), known[i]); out.chans.list[n].flags |= SHENG_APPLE80211_C_FLAG_ACTIVE; n++; }\n',
     '    for (size_t i = 0; i < count; ++i) { fill_channel(*reinterpret_cast<channel *>(&out.chans.list[n]), known[i]); out.chans.list[n].flags |= SHENG_APPLE80211_C_FLAG_ACTIVE; n++; }\n'
     '    if (surface_wifi6_on()) {\n'
     '      // The band\'s channels the radio\'s own list has in use (none before the radio runs; fewer once the country is known).\n'
     '      enum { kRadio = 128 };\n'
     '      nw_wifi_channel *radio = static_cast<nw_wifi_channel *>(IOMallocData(kRadio * sizeof(nw_wifi_channel)));\n'
     '      const int have = radio ? nw_wifi_channels_get(radio, kRadio, nullptr) : 0; unsigned six = 0;\n'
     '      for (int i = 0; i < have && n < 400; ++i) if (surface_wifi6_listed(radio[i].freq_mhz, radio[i].band, radio[i].flags)) {\n'
     '        fill_channel(*reinterpret_cast<channel *>(&out.chans.list[n]), radio[i].freq_mhz); out.chans.list[n].flags |= SHENG_APPLE80211_C_FLAG_ACTIVE; n++; six++; }\n'
     '      if (radio) IOFreeData(radio, kRadio * sizeof(nw_wifi_channel));\n'
     '      static unsigned told, last = ~0u; if (six != last && told++ < 12) { last = six; log(6, "wifi-net: the card\'s channels as told: %u, %u of them at 6 GHz", n, six); }\n'
     '    }\n'),
    ('    } while (sheng_wifi_held_stale(b.age_ms));',
     '    } while (surface_held_stale(b.age_ms));'),
    ('{ gScanCursor = 0; return EIO; }   // after the last record',
     '{ static unsigned told; if (told++ < 60) log(6, "wifi-net: reading %u ends after %u of %d held networks", told, gScanCursor, count); gScanCursor = 0; return EIO; }   // after the last record'),
    ('    if (!repeat && (shown < 300 || first || joinState)) { ++shown; log(6, "wifi-net: request %u: %s type %d %s len %u val %d -> %d (len %u val %d)", shown, ifp == kKernelRequest ? "uc" : "ioctl",',
     '    char who[24] = ""; proc_selfname(who, sizeof who); surface_airportd_seen(who);\n'
     # 2026-12-31, after build 9a64e02 on the device: the 900 were used up 76 s in, 600 of them by one kind, the reading of held networks
     # (2280 bytes each, hundreds in two seconds), and what was asked while a 6 GHz network was joined by hand was not on record. That kind
     # is shown 60 times now and does not count; the others have the 900 to themselves.
     '    static unsigned readings;\n'
     '    if (!repeat && ((type == kScanResult ? readings++ < 60 : shown < 900) || first || joinState)) { if (type != kScanResult) ++shown; log(6, "wifi-net: request %u by %s: %s type %d %s len %u val %d -> %d (len %u val %d)", shown, who, ifp == kKernelRequest ? "uc" : "ioctl",'),
    # The same build: the owner joined a 6 GHz network in System Settings, and the Wi-Fi list of the menu bar did not show it as joined.
    # What the system is told the joined channel is, each time it changes: its number is counted anew in each band, so the band's flag
    # is what tells 6 GHz channel 85 from none at all.
    ('  case kChannel: if (st.state < NW_STA_AUTH) return ENOENT; w[0] = 1; fill_channel(*reinterpret_cast<channel *>(out.raw + 4), st.freq_mhz, st.bw_code); return copy_out(rq, w, 16);',
     '  case kChannel: if (st.state < NW_STA_AUTH) return ENOENT; w[0] = 1; fill_channel(*reinterpret_cast<channel *>(out.raw + 4), st.freq_mhz, st.bw_code);\n'
     '    { static unsigned told; static uint32_t last; const channel &c = *reinterpret_cast<channel *>(out.raw + 4);\n'
     '      if (st.freq_mhz != last && told < 24) { ++told; last = st.freq_mhz; log(6, "wifi-net: the joined channel as told: %u MHz, number %u, flags %x, width code %u, state %u", static_cast<unsigned>(st.freq_mhz),\n'
     '                                                                              static_cast<unsigned>(c.channel), static_cast<unsigned>(c.flags), static_cast<unsigned>(st.bw_code), static_cast<unsigned>(st.state)); } }\n'
     '    return copy_out(rq, w, 16);'),
]


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    text = Path(sys.argv[1]).read_text()
    for old, new in CHANGES:
        if text.count(old) != 1:
            raise SystemExit(f'surface-wifi-net: found {text.count(old)} times, expected once: {old[:90]}')
        text = text.replace(old, new)
    Path(sys.argv[2]).write_text(text)
    print(f'surface-wifi-net: {len(CHANGES)} places changed')


if __name__ == '__main__':
    main()
