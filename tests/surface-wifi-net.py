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
    assert '9 places changed' in said, said
    text, original = out.read_text(), source.read_text()
    assert len(text.splitlines()) - len(original.splitlines()) == 53
    held = re.search(r'if \(level > 6 \|\| (.*?)\) return;', (root / 'package/yoga-usb/SurfaceWifiStack.cpp').read_text()).group(1)
    words = re.findall(r'has\(line, "([^"]+)"\)', held)
    assert len(words) == 5, words
    new = [line for line in re.findall(r'log\(6, "(wifi-net: [^"]*)"', text) if line not in original]
    assert len(new) == 8, new
    for line in new:
        assert not any(word in line for word in words), line
        assert '%s' not in line or line.startswith('wifi-net: request %u by %s'), line      # the one text is the asking process's name
    # A source that changed is refused, with nothing written.
    changed = Path(work) / 'changed.cpp'
    changed.write_text(original.replace('// after the last record', '// after the last one'))
    refused = subprocess.run([sys.executable, str(root / 'scripts/surface-wifi-net.py'), str(changed), str(Path(work) / 'none.cpp')], capture_output=True, text=True)
    assert refused.returncode and not (Path(work) / 'none.cpp').exists()
assert 'post_event(55, record, sizeof record)' in text and 'record[2] = 1' in text and 'shown < 900' in text
# 2026-12-27: the held list is told as renewed only with the switch, only after a scan on the air, only with networks held and the radio on.
assert text.count('post_event(15, nullptr, 0)') == 1 and 'if (!wanted || !air || !gPower || held <= 0) return;' in text
assert 'void cached_scan_done(thread_call_param_t, thread_call_param_t) { surface_scan_done(false); }' in text
# 2026-12-29: which held networks are handed out goes by the last scan on the air; a request for the held ones sends a scan of every channel
# out when that is a minute old, only with the switch, the radio on, a settled link or none, no saving of power, no scan under way.
assert 'sheng_wifi_held_stale(b.age_ms)' not in text and text.count('} while (surface_held_stale(b.age_ms));') == 1 and text.count('if (air) gSurfaceAirDone = continuous_ms();') == 1
assert 'return age_ms > SHENG_WIFI_HELD_MS + (since < 600000ull ? since : 600000ull);' in text
again = text[text.index('wifi-net: the held networks are asked for'):text.index('gScanCursor = 0; gResultsShown = 24; return 0; }', text.index('wifi-net: the held networks are asked for'))]
for word in ('surface_switch_get("rescan", 1) == 1u', 'gPower && settled', 'saving != 1u && saving != 2u', 'SHENG_PM_LOW_POWER', '!__atomic_load_n(&gScanning, __ATOMIC_ACQUIRE)',
             'at - gSurfaceAirDone >= 60000ull', 'at - last >= 60000ull', 'at - gLinkUpMs >= SHENG_WIFI_LINK_SETTLE_MS : st.state < NW_STA_AUTH', 'nw_wifi_scan_frequencies(nullptr, 0, nullptr, 0)'):
    assert again.count(word) == 1, word
print('PASS: Wi-Fi log lines: nine places, eight new lines that pass the filter, the availability event, the held list by the last scan and renewed when asked for, a changed source refused')
