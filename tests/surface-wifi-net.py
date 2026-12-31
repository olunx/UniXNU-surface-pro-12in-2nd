#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Usage: surface-wifi-net.py <UniXNU-sheng checkout>. scripts/surface-wifi-net.py on the pinned source: every place is found once, the
copy differs from the original only by added log lines, and none of them has a word the board's log filter holds back
(SurfaceWifiStack.cpp logLine), so they reach the log."""
import re, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = Path(sys.argv[1]) / 'package/WifiNet.cpp'
with tempfile.TemporaryDirectory() as work:
    out = Path(work) / 'WifiNet.surface.cpp'
    said = subprocess.run([sys.executable, str(root / 'scripts/surface-wifi-net.py'), str(source), str(out)], check=True, capture_output=True, text=True).stdout
    assert '15 places changed' in said, said
    text, original = out.read_text(), source.read_text()
    assert len(text.splitlines()) - len(original.splitlines()) == 94
    held = re.search(r'if \(level > 6 \|\| (.*?)\) return;', (root / 'package/yoga-usb/SurfaceWifiStack.cpp').read_text()).group(1)
    words = re.findall(r'has\(line, "([^"]+)"\)', held)
    assert len(words) == 5, words
    new = [line for line in re.findall(r'log\(6, "(wifi-net: [^"]*)"', text) if line not in original]
    assert len(new) == 12, new
    for line in new:
        assert not any(word in line for word in words), line
        assert '%s' not in line or line.startswith('wifi-net: request %u by %s'), line      # the one text is the asking process's name
    # A source that changed is refused, with nothing written.
    changed = Path(work) / 'changed.cpp'
    changed.write_text(original.replace('// after the last record', '// after the last one'))
    refused = subprocess.run([sys.executable, str(root / 'scripts/surface-wifi-net.py'), str(changed), str(Path(work) / 'none.cpp')], capture_output=True, text=True)
    assert refused.returncode and not (Path(work) / 'none.cpp').exists()
assert 'post_event(55, record, sizeof record)' in text and 'record[2] = 1' in text and 'shown < 900' in text
# The reading of held networks is shown 60 times and does not use up the other requests' 900; the joined channel is told as it changes.
assert '(type == kScanResult ? readings++ < 60 : shown < 900) || first || joinState' in text and 'if (type != kScanResult) ++shown;' in text
assert text.count('wifi-net: the joined channel as told: %u MHz, number %u, flags %x') == 1 and 'st.freq_mhz != last && told < 24' in text
# 2026-12-27: the held list is told as renewed only with the switch, only after a scan on the air, only with networks held and the radio on.
assert text.count('post_event(15, nullptr, 0)') == 1 and 'if (!wanted || !air || !gPower || held <= 0) return;' in text
assert 'void cached_scan_done(thread_call_param_t, thread_call_param_t) { surface_scan_done(false); }' in text
# 2026-12-29: which held networks are handed out goes by the last scan on the air; a request for the held ones sends a scan of every channel
# out when that is a minute old, only with the switch, the radio on, a settled link or none, no saving of power, no scan under way.
assert 'sheng_wifi_held_stale(b.age_ms)' not in text and text.count('} while (surface_held_stale(b.age_ms));') == 1 and text.count('if (air) gSurfaceAirDone = continuous_ms();') == 1
assert 'return age_ms > SHENG_WIFI_HELD_MS + (since < 600000ull ? since : 600000ull);' in text
again = text[text.index('wifi-net: the held networks are asked for'):text.index('gScanCursor = 0; gResultsShown = 24; return 0; }', text.index('wifi-net: the held networks are asked for'))]
for word in ('surface_switch_get("rescan", 1) == 1u', 'gPower && settled', 'saving != 1u && saving != 2u', 'SHENG_PM_LOW_POWER', '!__atomic_load_n(&gScanning, __ATOMIC_ACQUIRE)',
             'at - gSurfaceAirDone >= 60000ull', 'at - last >= 60000ull', 'at - gLinkUpMs >= SHENG_WIFI_LINK_SETTLE_MS : st.state < NW_STA_AUTH', 'surface_scan_every_channel()'):
    assert again.count(word) == 1, word
# 2026-12-30: the 6 GHz band, only with the switch of the start under test or kern.surface_wifi6; both of the original's calls for a scan's channels
# go through this port's, and the card's list is the original's followed by the band's channels of the radio's own list.
assert 'sheng_wifi_scan_frequencies(' not in text and text.count('surface_wifi_scan_frequencies(out.raw') == 2 and text.count('surface_wifi6_on(), &gSurfaceScanBands') == 2
assert 'return surface_wifi6 >= 0 ? surface_wifi6 != 0 : start; }' in text and 'start = surface_switch_get("wifi6", 1) != 0u' in text
listed = text[text.index('case kSupportedChannels: case kHwSupportedChannels: {'):text.index('out.chans.count = n; return copy_out(rq, &out.chans, sizeof out.chans); }')]
assert listed.count('if (surface_wifi6_on()) {') == 1 and 'n < 400' in listed and listed.count('IOMallocData') == 1 and listed.count('IOFreeData') == 1
# The scan of every channel this port sends itself: the driver's own without the band (or with none of its channels in use), by name with it.
every = text[text.index('static int surface_scan_every_channel() {'):text.index('void fill_channel(channel &c')]
assert every.count('return nw_wifi_scan_frequencies(nullptr, 0, nullptr, 0);') == 2 and 'if (!surface_wifi6_on()) return' in every and 'if (!six) return' in every
assert 'surface_wifi6_preferred(radio[i].freq_mhz)' in every and every.count('n < SURFACE_WIFI_SCAN_MOST') == 2
# Every function of the radio's driver the network side calls keeps its name at the build (scripts/build-surface-wifi.py gives every other
# global name of the component a prefix): build 42f6768 ended at the kernel's link because nw_wifi_channels_get was not among them.
build = (root / 'scripts/build-surface-wifi.py').read_text()
kept = set(re.findall(r"'_(nw_\w+)'", build[build.index('keep = {'):build.index('objs = [o for _, o, _ in jobs]')]))
code = re.sub(r'//[^\n]*', '', text)
called = set(re.findall(r'\b(nw_(?:wifi|awdl)_\w+)\s*\(', code))
assert 'nw_wifi_channels_get' in called and len(called) > 15, sorted(called)
assert called <= kept, f'not kept at the build: {sorted(called - kept)}'
print('PASS: Wi-Fi log lines: fifteen places, twelve new lines that pass the filter, the availability event, the held list by the last scan and renewed when asked for, a changed source refused')
