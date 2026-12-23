#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-wifi-log.py: the job's script is valid shell, keeps the lines that speak of a scan, power or a failure, and lets no
address and nothing behind the word ssid through. The system's log(1) is stood in for by made-up lines."""
import plistlib, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as work:
    subprocess.run([sys.executable, str(root / 'tools/build-wifi-log.py'), work], check=True, capture_output=True)
    job = plistlib.loads((Path(work) / 'Library/LaunchDaemons/org.surface.wifi-log.plist').read_bytes())
script = job['ProgramArguments'][2]
assert job['ProgramArguments'][:2] == ['/bin/sh', '-c'] and job['UserName'] == 'root' and job['RunAtLoad'] is True
assert subprocess.run(['sh', '-n', '-c', script]).returncode == 0
assert script.count('> /dev/console') == 1 and '*wifi:*' in script and 'exit 0' in script
lines = """2026-12-23 07:02:32.927 Df airportd[215:a1b] scan request failed for en0, bssid 12:34:56:78:9a:bc, ssid=HomeNet, error -3905
2026-12-23 07:02:33.000 Df airportd[215:a1b] something unrelated here
2026-12-23 07:02:34.000 I  WiFiAgent[400:22] Power state changed to OFF (SSID 'CafeGuest'; reason 3)
2026-12-23 07:02:35.000 Df airportd[215:a1b] peer AA:BB:CC:DD:EE:FF did not answer; timed out
"""
filters = script.split('2>&1 | ', 1)[1].split(' > /dev/console')[0].replace('/usr/bin/', '').replace('/bin/', '')
out = subprocess.run(['sh', '-c', filters], input=lines, capture_output=True, text=True, check=True).stdout
assert out.count('Surface wifi log: ') == 3 and 'unrelated' not in out, out
for secret in ('HomeNet', 'CafeGuest', '12:34', 'AA:BB'):
    assert secret not in out, out
assert all(len(line) <= 240 + len('Surface wifi log: ') for line in out.splitlines())
print('PASS: Wi-Fi service log job: shell, the lines kept, names and addresses out')
