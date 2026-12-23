#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-wifi-log.py: the job's script runs as shell with the system's log, launchctl, sample, sysctl and sleep stood in for by
made-up ones. What reaches the console: which Wi-Fi programs and stand-ins run and how the newest crashes ended; the services that
ended, counted; launchd's state of the peer-to-peer service and its words about it, counted; the later lines that speak of a scan,
power or a failure; the call graph of airportd's sample and nothing else of it. No address, no name of a network. Without Wi-Fi in
the boot arguments nothing is written."""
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
LAUNCHD = """2026-12-23 11:42:10.123 Df launchd[1:1a2b] [system/com.apple.wifip2pd [450]:] Service exited due to SIGABRT | sent by wifip2pd[450]
2026-12-23 11:42:20.456 Df launchd[1:1a2c] [system/com.apple.wifip2pd [468]:] Service exited due to SIGABRT | sent by wifip2pd[468]
2026-12-23 11:42:20.457 Df launchd[1:1a2c] [system/com.apple.other [77]:] Service only ran for 0 seconds. Pushing respawn out by 10 seconds.
2026-12-23 11:42:21.000 Df launchd[1:1a2c] [system/com.apple.quiet [78]:] Successfully spawned
"""
PROXY = """2026-12-23 13:10:40.100 Df xpcproxy[701:2a] failed to set up the service com.apple.wifip2pd: 22: Invalid argument
2026-12-23 13:10:50.100 Df xpcproxy[733:2b] failed to set up the service com.apple.wifip2pd: 22: Invalid argument
2026-12-23 13:10:50.200 Df launchd[1:1a2c] [system/com.apple.wifip2pd [733]:] Service could not initialize: networkName=HomeNet, peer 12:34:56:78:9a:bc
2026-12-23 13:10:50.300 Df launchd[1:1a2c] [system/com.apple.wifip2pd [733]:] xpcproxy exited due to exit(78)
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
AUDIO = """2026-12-23 13:11:00.100 Df coreaudiod[310:4c] HALS_PlugInManager: loaded plug-in ShengAudio.driver, deviceName=Speakers
2026-12-23 13:11:00.200 Df coreaudiod[310:4c] routine tick
2026-12-23 13:11:01.000 E  Core-Audio-Driver-Service[322:5d] ShengAudio: open failed 0xe00002c7 from 10.0.0.7
"""
REPORT = '{"app_name":"usermanagerd","timestamp":"2026-12-23 13:10:55.00 +0800"}\n{\n  "exception" : {"type":"EXC_CRASH","signal":"SIGABRT"},\n' \
         '  "termination" : {"code":6,"indicator":"Abort trap: 6"},\n  "asi" : {"libsystem_c.dylib":["abort() called"]},\n  "threads" : []\n}\n'


def run(script, bootargs, sample=True):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'log.txt').write_text(LOG)
        (work / 'launchd.txt').write_text(LAUNCHD)
        (work / 'proxy.txt').write_text(PROXY)
        (work / 'audio.txt').write_text(AUDIO)
        (work / 'HAL/ShengAudio.driver').mkdir(parents=True)
        (work / 'reports').mkdir()
        (work / 'reports/usermanagerd-2026-12-23-131055.ips').write_text(REPORT)
        tools = {'log': 'case "$*" in *coreaudiod*) cat "%s";; *xpcproxy*) cat "%s";; *launchd*) cat "%s";; *) cat "%s";; esac' % (work / 'audio.txt', work / 'proxy.txt', work / 'launchd.txt', work / 'log.txt'),
                 'ps': 'echo "  205 01:11 /usr/libexec/airportd"; echo "  311 00:40 /private/var/ngpu/bin/unixnu-absentd"; echo "  9 00:01 /usr/sbin/other"; echo "  310 01:02 /usr/sbin/coreaudiod"',
                 'sample': ('while [ $# -gt 0 ]; do [ "$1" = -file ] && out=$2; shift; done; cat > "$out" <<\'EOF\'\n' + SAMPLE + 'EOF') if sample
                           else 'echo "sample: cannot examine process" >&2; exit 1',
                 'launchctl': 'echo "$2 = {"; echo "	path = /System/Library/LaunchDaemons/${2#system/}.plist"; echo "	state = spawn scheduled"; echo; echo "	username = _wifip2pd"; echo "	last exit code = 78: EX_CONFIG"; echo "}"',
                 'sysctl': 'echo "%s"' % bootargs, 'sleep': 'echo "$1" >> "%s"' % (work / 'slept')}
        for name, body in tools.items():
            (work / name).write_text('#!/bin/sh\n' + body + '\n')
            (work / name).chmod(stat.S_IRWXU)
        for name in ('rm', 'grep', 'awk', 'head', 'tail', 'sed', 'cut', 'sort', 'uniq', 'tr', 'ls'):
            (work / name).symlink_to(subprocess.run(['sh', '-c', 'command -v ' + name], capture_output=True, text=True, check=True).stdout.strip())
        here = script.replace('/usr/sbin/', str(work) + '/').replace('/usr/bin/', str(work) + '/').replace('/bin/sleep', str(work / 'sleep'))
        for name in ('ps', 'launchctl', 'ls'):
            here = here.replace('/bin/' + name + ' ', str(work / name) + ' ')
        here = here.replace('/bin/rm', str(work / 'rm')).replace('/dev/console', str(work / 'console')).replace('/private/tmp/', str(work) + '/')
        here = here.replace('/Library/Logs/DiagnosticReports', str(work / 'reports')).replace('/Library/Audio/Plug-Ins/HAL', str(work / 'HAL'))
        here = here.replace('/Library/LaunchAgents/', str(work) + '/').replace('> ' + str(work / 'console'), '>> ' + str(work / 'console'))
        assert subprocess.run(['sh', '-c', here], env={'PATH': os.environ['PATH']}).returncode == 0
        console = (work / 'console').read_text() if (work / 'console').exists() else ''
        slept = (work / 'slept').read_text().split() if (work / 'slept').exists() else []
        return console.replace(str(work), '<work>'), slept


with tempfile.TemporaryDirectory() as work:
    subprocess.run([sys.executable, str(root / 'tools/build-wifi-log.py'), work], check=True, capture_output=True)
    job = plistlib.loads((Path(work) / 'Library/LaunchDaemons/org.surface.wifi-log.plist').read_bytes())
script = job['ProgramArguments'][2]
assert job['ProgramArguments'][:2] == ['/bin/sh', '-c'] and job['UserName'] == 'root' and job['RunAtLoad'] is True
assert subprocess.run(['sh', '-n', '-c', script]).returncode == 0 and script.count('> /dev/console') == 6
assert '/usr/libexec/wifip2pd' not in script and 'plutil' not in script and 'codesign' not in script     # no program of Apple's is named to be read or run

out, slept = run(script, 'surface-on=wifi:4,bt:2 -v')
lines = out.splitlines()
p2p = [l for l in lines if l.startswith('Surface wifi p2p: ')]
respawn = [l for l in lines if l.startswith('Surface respawn: ')]
why = [l for l in lines if l.startswith('Surface wifi why: ')]
later = [l for l in lines if l.startswith('Surface wifi log: ')]
sample = [l for l in lines if l.startswith('Surface wifi sample: ')]
assert slept == ['45', '60'] and len(p2p) + len(respawn) + len(why) + len(later) + len(sample) == len(lines)
assert out.index('Surface wifi p2p: ') < out.index('Surface respawn: ') < out.index('Surface wifi why: ') < out.index('Surface wifi log: ') < out.index('Surface wifi sample: ')
# Which run, the stand-in among them; the newest report's name, and how that program ended, with the library's own message.
assert len(p2p) == 7 and 'airportd' in p2p[0] and 'unixnu-absentd' in p2p[1] and not any('other' in l for l in p2p), p2p
assert p2p[2].endswith('usermanagerd-2026-12-23-131055.ips') and '"exception"' in p2p[4] and '"termination"' in p2p[5] and 'abort() called' in p2p[6]
assert 'timestamp' not in out and 'threads' not in out
assert len(respawn) == 2 and respawn[0].split()[2] == '2' and 'com.apple.wifip2pd [N]:] Service exited due to SIGABRT | sent by wifip2pd[N]' in respawn[0], respawn
assert 'Pushing respawn out by N seconds' in respawn[1] and not any('quiet' in l for l in respawn)
# launchd's state of the service (the lines that say it, no more), then its helper's words and its own, counted.
assert 'state = spawn scheduled' in why[0] and 'last exit code = 78: EX_CONFIG' in why[1] and not any('username' in l or 'path =' in l for l in why), why
helper = [l for l in why if 'failed to set up the service' in l]
assert len(helper) == 1 and helper[0].split()[3] == '2' and 'xpcproxy[N]' in helper[0] and '22: Invalid argument' in helper[0], helper
assert any('Service could not initialize: networkName=<name>, peer <mac>' in l for l in why) and not any('exited due to exit(78)' in l for l in why) and len(why) == 4
assert len(later) == 4 and not any('healthCheck' in l or 'unrelated' in l for l in later), later
assert len(sample) == 6 and 'Call graph:' in sample[0] and 'com.apple.main-thread' in sample[1] and 'mach_msg2_trap' in sample[3], sample
assert not any(word in out for word in ('Binary Images', 'Total number', 'Path:', 'AAAAAAAA'))
for secret in ('HomeNet', 'CafeGuest', '12:34', 'AA:BB', '192.168'):
    assert secret not in out, (secret, out)
assert all(len(l) <= 300 + 22 for l in lines)
assert 'Surface sound log' not in out                    # only when the sound device was asked for
out, slept = run(script, 'surface-on=wifi:4,bt:2,5g:3,audio:8 -v')
sound = [l[len('Surface sound log: '):] for l in out.splitlines() if l.startswith('Surface sound log: ')]
assert len(sound) == 4 and 'coreaudiod' in sound[0] and sound[1] == 'ShengAudio.driver', sound
assert sound[2] == 'coreaudiod[N] HALS_PlugInManager: loaded plug-in ShengAudio.driver, deviceName=<name>' and sound[3].endswith('ShengAudio: open failed 0xe00002c7 from <ip>'), sound
assert out.index('Surface wifi sample: ') < out.index('Surface sound log: ') and 'Speakers' not in out and 'routine' not in out
out, slept = run(script, 'surface-on=wifi:4', False)
assert 'Surface wifi sample: no sample:' in out and 'cannot examine process' in out and 'Surface wifi log: ' in out
out, slept = run(script, 'surface-on=5g:3 -v')
assert out == '' and slept == []
print('PASS: Wi-Fi service log job: who runs, how crashes ended, the peer-to-peer service\'s state, the later lines, the sample\'s call graph; the audio service\'s lines when the sound device is asked for; names and addresses out; nothing without Wi-Fi')
