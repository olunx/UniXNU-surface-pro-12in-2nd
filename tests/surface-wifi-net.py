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
    assert '8 places changed' in said, said
    text, original = out.read_text(), source.read_text()
    assert len(text.splitlines()) - len(original.splitlines()) == 30
    held = re.search(r'if \(level > 6 \|\| (.*?)\) return;', (root / 'package/yoga-usb/SurfaceWifiStack.cpp').read_text()).group(1)
    words = re.findall(r'has\(line, "([^"]+)"\)', held)
    assert len(words) == 5, words
    new = [line for line in re.findall(r'log\(6, "(wifi-net: [^"]*)"', text) if line not in original]
    assert len(new) == 7, new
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
print('PASS: Wi-Fi log lines: eight places, seven new lines that pass the filter, the availability event, a changed source refused')
