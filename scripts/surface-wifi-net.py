#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Usage: surface-wifi-net.py <UniXNU-sheng package/WifiNet.cpp> <output.cpp>

This board's lines in the log of the network side of Wi-Fi. WifiNet.cpp is UniXNU-sheng's (a pinned checkout, not in this repository);
on the Surface the radio finds networks and the system never reads them (boots 18, 37 and 40), and the log could not say which side
lets them go: requests carried no name of who made them, and the end of a scan was told without a line. The copy written here adds:
who makes each request (the process's name; 900 of them, not 300), when a scan is asked for and with how many channels, when its end
is told and how long after, a request for the held results, and how many results a reader took. No name of a network and no address
is in any of them. Since round 67 it also tells each airportd that turns up that the driver is available (event 55).
2026-12-27 (the default since it found the owner's place in Apple's Maps on the device, build 9acee5b, boot 40; surface-loc=0 leaves it
out): after the end of a scan that went on the air and left networks held, the system is also told that
the held networks were renewed (event 15). Without it the location service never reads them: no place in Apple's Maps here, with
Location Services on, the service running and Maps allowed. From the OPPO Pad Mini port (hikkiflove/OPD2515-macOS, BSD-2-Clause-Patent,
commit 6194546 "notify Core Location when OPD2515 Wi-Fi scans refresh the BSS cache", board/opd2515/package/Opd2515WifiNet.cpp:
kEvScanCacheUpdated = 15 on 26C5035r, posted after event 10, never for a scan answered from the held list); that port declares a
virtual machine as this one does, and its location works.
Every replacement must be found exactly once, so a change of the pinned source stops the build here."""
import sys
from pathlib import Path

CHANGES = [
    ('extern "C" int sheng_kev_post(struct kev_msg *) __asm__("_kev_post_msg");',
     'extern "C" int sheng_kev_post(struct kev_msg *) __asm__("_kev_post_msg");\n'
     'extern "C" void proc_selfname(char *, int);\n'
     'extern "C" int proc_selfpid(void);\n'
     'extern "C" unsigned surface_switch_get(const char *name, unsigned otherwise);   // SurfaceWifiStack.cpp: the switch list of this board\n'
     'static unsigned long long gSurfaceScanAsked;'),
    ('  if (code != kEvScanDone || error) log(6, "wifi-net: event %u bytes %u -> %d", code, static_cast<unsigned>(length), error);\n}',
     '  if (code != kEvScanDone || error) log(6, "wifi-net: event %u bytes %u -> %d", code, static_cast<unsigned>(length), error);\n'
     '  else { static unsigned told; if (told++ < 40) log(6, "wifi-net: the end of scan %u is told: %d networks held, %llu ms after it was asked for", told, nw_wifi_bss_count(),\n'
     '                                                   static_cast<unsigned long long>(continuous_ms()) - gSurfaceScanAsked); }\n}\n'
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
     'void surface_scan_done(bool air) {\n'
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
     'if (scanType == kScanTypeCached && nw_wifi_bss_count() > 0) { static unsigned held; log(6, "wifi-net: the held networks are asked for (%u), no scan", ++held); gScanCursor = 0; gResultsShown = 24; return 0; }'),
    ('{ gScanCursor = 0; return EIO; }   // after the last record',
     '{ static unsigned told; if (told++ < 60) log(6, "wifi-net: reading %u ends after %u of %d held networks", told, gScanCursor, count); gScanCursor = 0; return EIO; }   // after the last record'),
    ('    if (!repeat && (shown < 300 || first || joinState)) { ++shown; log(6, "wifi-net: request %u: %s type %d %s len %u val %d -> %d (len %u val %d)", shown, ifp == kKernelRequest ? "uc" : "ioctl",',
     '    char who[24] = ""; proc_selfname(who, sizeof who); surface_airportd_seen(who);\n'
     '    if (!repeat && (shown < 900 || first || joinState)) { ++shown; log(6, "wifi-net: request %u by %s: %s type %d %s len %u val %d -> %d (len %u val %d)", shown, who, ifp == kKernelRequest ? "uc" : "ioctl",'),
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
