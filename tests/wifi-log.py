#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-wifi-log.py: the job's script runs as shell with the system's log, sample, sysctl and sleep stood in for by made-up
ones. What reaches the console: airportd's first lines with its repeated one once, the call graph of the sample and nothing else of it,
the later lines that speak of a scan, power or a failure; no address, no name of a network. Without Wi-Fi in the boot arguments
nothing is written; without a sample its error is."""
import os, plistlib, stat, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
LOG = """2026-12-23 08:24:54.100 Df airportd[200:a1b] starting up, interfaceName=en0 networkName=HomeNet
2026-12-23 08:24:54.200 Df airportd[200:a1b] BEGIN REQ [GET POWER] noise
2026-12-23 08:24:56.000 Df airportd[200:a1c] _healthCheckTimerHandler: gRunLoop Health check NOT alive, now[52.9]
2026-12-23 08:24:58.000 Df airportd[200:a1c] _healthCheckTimerHandler: gRunLoop Health check NOT alive, now[54.9]
2026-12-23 08:25:02.927 Df airportd[200:a1b] scan request failed for en0, bssid 12:34:56:78:9a:bc, ssid=HomeNet, error -3905
2026-12-23 08:25:03.000 Df airportd[200:a1b] something unrelated here, router 192.168.1.1
2026-12-23 08:25:04.000 I  WiFiAgent[400:22] Power state changed to OFF (SSID 'CafeGuest'; reason 3)
2026-12-23 08:25:05.000 Df airportd[200:a1b] peer AA:BB:CC:DD:EE:FF did not answer; timed out
"""
SAMPLE = """Analysis of sampling airportd (pid 200) every 1 millisecond
Process:         airportd [200]
Path:            /usr/libexec/airportd
----

Call graph:
    1640 Thread_1234   DispatchQueue_1: com.apple.main-thread  (serial)
    + 1640 start  (in dyld) + 6076  [0x18a2b0f4c]
    +   1640 mach_msg2_trap  (in libsystem_kernel.dylib) + 8  [0x18a5f1c34]
    1640 Thread_1240

Total number in stack (recursive counted multiple, when >=5):
        5       _pthread_wqthread  (in libsystem_pthread.dylib) + 0  [0x18a62a8c0]
Binary Images:
       0x100000000 -        0x100777fff  airportd (2600.3) <AAAAAAAA-0000-0000-0000-000000000000> /usr/libexec/airportd
"""


def run(script, bootargs, sample):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'log.txt').write_text(LOG)
        tools = {'log': 'cat "%s"' % (work / 'log.txt'), 'sysctl': 'echo "%s"' % bootargs, 'sleep': 'echo "$1" >> "%s"' % (work / 'slept'),
                 'sample': ('while [ $# -gt 0 ]; do [ "$1" = -file ] && out=$2; shift; done; cat > "$out" <<\'EOF\'\n' + SAMPLE + 'EOF') if sample
                           else 'echo "sample: cannot examine process" >&2; exit 1'}
        for name, body in tools.items():
            (work / name).write_text('#!/bin/sh\n' + body + '\n')
            (work / name).chmod(stat.S_IRWXU)
        for name in ('rm', 'grep', 'awk', 'head', 'tail', 'sed', 'cut'):
            (work / name).symlink_to(subprocess.run(['sh', '-c', 'command -v ' + name], capture_output=True, text=True, check=True).stdout.strip())
        here = script.replace('/usr/sbin/', str(work) + '/').replace('/usr/bin/', str(work) + '/').replace('/bin/sleep', str(work / 'sleep'))
        here = here.replace('/bin/rm', str(work / 'rm')).replace('/dev/console', str(work / 'console')).replace('/private/tmp/', str(work) + '/')
        here = here.replace('/Library/LaunchAgents/', str(work) + '/').replace('> ' + str(work / 'console'), '>> ' + str(work / 'console'))
        assert subprocess.run(['sh', '-c', here], env={'PATH': os.environ['PATH']}).returncode == 0
        console = (work / 'console').read_text() if (work / 'console').exists() else ''
        slept = (work / 'slept').read_text().split() if (work / 'slept').exists() else []
        return console, slept


with tempfile.TemporaryDirectory() as work:
    subprocess.run([sys.executable, str(root / 'tools/build-wifi-log.py'), work], check=True, capture_output=True)
    job = plistlib.loads((Path(work) / 'Library/LaunchDaemons/org.surface.wifi-log.plist').read_bytes())
script = job['ProgramArguments'][2]
assert job['ProgramArguments'][:2] == ['/bin/sh', '-c'] and job['UserName'] == 'root' and job['RunAtLoad'] is True
assert subprocess.run(['sh', '-n', '-c', script]).returncode == 0 and script.count('> /dev/console') == 3

out, slept = run(script, 'surface-on=wifi:4,bt:2 -v', True)
start = [l for l in out.splitlines() if l.startswith('Surface wifi start: ')]
sample = [l for l in out.splitlines() if l.startswith('Surface wifi sample: ')]
later = [l for l in out.splitlines() if l.startswith('Surface wifi log: ')]
assert slept == ['45', '60'] and len(start) + len(sample) + len(later) == len(out.splitlines())
assert out.index('Surface wifi sample: ') < out.index('Surface wifi start: ') < out.index('Surface wifi log: ')
assert len(start) == 6 and sum('healthCheck' in l for l in start) == 1 and not any('BEGIN REQ' in l for l in start), start
assert len(sample) == 6 and 'Call graph:' in sample[0] and 'com.apple.main-thread' in sample[1] and 'mach_msg2_trap' in sample[3], sample
assert not any(word in out for word in ('Binary Images', 'Total number', 'Path:', 'AAAAAAAA'))
assert len(later) == 4 and not any('healthCheck' in l or 'unrelated' in l for l in later), later
for secret in ('HomeNet', 'CafeGuest', '12:34', 'AA:BB', '192.168'):
    assert secret not in out, (secret, out)
assert 'networkName=<name>' in out and 'interfaceName=<name>' in out and all(len(l) <= 240 + 22 for l in out.splitlines())
out, slept = run(script, 'surface-on=wifi:4', False)
assert 'Surface wifi sample: no sample:' in out and 'cannot examine process' in out and 'Surface wifi log: ' in out
out, slept = run(script, 'surface-on=5g:3 -v', True)
assert out == '' and slept == []
print('PASS: Wi-Fi service log job: the first lines, the call graph of the sample alone, the later lines; names and addresses out; nothing without Wi-Fi')
