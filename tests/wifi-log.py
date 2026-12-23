#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-wifi-log.py: the job's script runs as shell with the system's log, launchctl, plutil, codesign, sysctl and sleep stood in
for by made-up ones. What reaches the console: which Wi-Fi programs run and how the newest crashes ended; the services that ended,
counted; why the peer-to-peer daemon does not start (the keys of four services' descriptions, its own description, its file and
signature summary, launchd's account, the helper's words counted); the later lines that speak of a scan, power or a failure. No
address, no name of a network. Without Wi-Fi in the boot arguments nothing is written."""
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
REPORT = '{"app_name":"usermanagerd","timestamp":"2026-12-23 13:10:55.00 +0800"}\n{\n  "exception" : {"type":"EXC_CRASH","signal":"SIGABRT"},\n' \
         '  "termination" : {"code":6,"indicator":"Abort trap: 6"},\n  "asi" : {"libsystem_c.dylib":["abort() called"]},\n  "threads" : []\n}\n'


def run(script, bootargs):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'log.txt').write_text(LOG)
        (work / 'launchd.txt').write_text(LAUNCHD)
        (work / 'proxy.txt').write_text(PROXY)
        (work / 'reports').mkdir()
        (work / 'reports/usermanagerd-2026-12-23-131055.ips').write_text(REPORT)
        tools = {'log': 'case "$*" in *xpcproxy*) cat "%s";; *launchd*) cat "%s";; *) cat "%s";; esac' % (work / 'proxy.txt', work / 'launchd.txt', work / 'log.txt'),
                 'ps': 'echo "  205 01:11 /usr/libexec/airportd"',
                 'launchctl': 'echo "$2 = {"; echo "	path = /System/Library/LaunchDaemons/${2#system/}.plist"; echo "	state = spawn scheduled"; echo; echo "	username = _wifip2pd"; echo "	last exit code = 78: EX_CONFIG"; echo "}"',
                 'plutil': 'echo "{"; echo "  \\"Label\\" => \\"${2##*/}\\""; echo "  \\"UserName\\" => \\"_wifip2pd\\""; echo "  \\"MachServices\\" => {"; echo "    \\"com.apple.wifip2pd\\" => 1"; echo "  }"; echo "}"',
                 'codesign': 'echo "Executable=/usr/libexec/wifip2pd" >&2; echo "Identifier=com.apple.wifip2pd" >&2; echo "Format=Mach-O thin (arm64e)" >&2; echo "Authority=Software Signing" >&2',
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
        here = here.replace('/Library/Logs/DiagnosticReports', str(work / 'reports')).replace('/usr/libexec/wifip2pd 2>&1; ', str(work / 'log') + ' 2>&1; ')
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
assert subprocess.run(['sh', '-n', '-c', script]).returncode == 0 and script.count('> /dev/console') == 4
assert 'sample' not in script and '/usr/libexec/wifip2pd ' in script and script.count('/usr/libexec/wifip2pd') == 2      # its file is listed and its signature summarised: it is not run

out, slept = run(script, 'surface-on=wifi:4,bt:2 -v')
lines = out.splitlines()
p2p = [l for l in lines if l.startswith('Surface wifi p2p: ')]
respawn = [l for l in lines if l.startswith('Surface respawn: ')]
why = [l for l in lines if l.startswith('Surface wifi why: ')]
later = [l for l in lines if l.startswith('Surface wifi log: ')]
assert slept == ['45', '60'] and len(p2p) + len(respawn) + len(why) + len(later) == len(lines)
assert out.index('Surface wifi p2p: ') < out.index('Surface respawn: ') < out.index('Surface wifi why: ') < out.index('Surface wifi log: ')
# Which run; the newest report's name, and how that program ended, with the library's own message; nothing else of the report.
assert len(p2p) == 6 and 'airportd' in p2p[0] and p2p[1].endswith('usermanagerd-2026-12-23-131055.ips') and p2p[2].endswith('.ips'), p2p
assert '"exception"' in p2p[3] and 'SIGABRT' in p2p[3] and '"termination"' in p2p[4] and 'abort() called' in p2p[5] and 'timestamp' not in out and 'threads' not in out
assert len(respawn) == 2 and respawn[0].split()[2] == '2' and 'com.apple.wifip2pd [N]:] Service exited due to SIGABRT | sent by wifip2pd[N]' in respawn[0], respawn
assert 'Pushing respawn out by N seconds' in respawn[1] and not any('quiet' in l for l in respawn)
# Why: four services' keys with the description's path, the daemon's own description, its file, the signature's summary, launchd's
# account without its empty lines, and the helper's words counted with launchd's (the lines the count above already has are left out).
keys = [l for l in why if 'keys of ' in l]
assert len(keys) == 4 and 'keys of wifip2pd (/System/Library/LaunchDaemons/com.apple.wifip2pd.plist): Label MachServices UserName' in keys[0], keys
assert 'keys of security.cryptexd (' in keys[1] and 'keys of airportd (' in keys[3]
assert sum('"UserName" => "_wifip2pd"' in l for l in why) == 1 and sum('"com.apple.wifip2pd" => 1' in l for l in why) == 1
assert any(l.endswith('Identifier=com.apple.wifip2pd') for l in why) and any('Format=Mach-O thin (arm64e)' in l for l in why) and not any('Authority' in l or 'Executable=' in l for l in why)
assert any('username = _wifip2pd' in l for l in why) and any('last exit code = 78: EX_CONFIG' in l for l in why) and not any(l == 'Surface wifi why: ' for l in why)
helper = [l for l in why if 'failed to set up the service' in l]
assert len(helper) == 1 and helper[0].split()[3] == '2' and 'xpcproxy[N]' in helper[0] and '22: Invalid argument' in helper[0], helper
assert any('Service could not initialize: networkName=<name>, peer <mac>' in l for l in why) and not any('exited due to exit(78)' in l for l in why)
assert len(later) == 4 and not any('healthCheck' in l or 'unrelated' in l for l in later), later
for secret in ('HomeNet', 'CafeGuest', '12:34', 'AA:BB', '192.168'):
    assert secret not in out, (secret, out)
assert all(len(l) <= 300 + 22 for l in lines)
out, slept = run(script, 'surface-on=5g:3 -v')
assert out == '' and slept == []
print('PASS: Wi-Fi service log job: who runs, how crashes ended, why the peer-to-peer daemon does not start, the later lines; names and addresses out; nothing without Wi-Fi')
