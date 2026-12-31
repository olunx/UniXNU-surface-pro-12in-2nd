#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-wifi-log.py: the job's script runs as shell with the system's log, launchctl, sample, sysctl and sleep stood in for by
made-up ones. What reaches the console: which Wi-Fi programs and stand-ins run and how the newest crashes ended; the services that
ended, counted; launchd's state of the peer-to-peer service and its words about it, counted; the later lines that speak of a scan,
power or a failure; the call graph of airportd's sample and nothing else of it. No address, no name of a network. Without Wi-Fi in
the boot arguments nothing is written. The Wi-Fi page's sample; the power service's lines, once for each wake; the store of app pictures
looked at; the menu bar tool's counts of the pictures, and the list of programs started again after them and only then; the location service switched
on again, brought back where it was left out, and left out when it ends itself all the same."""
import time
import os, plistlib, re, stat, subprocess, sys, tempfile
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
POWER = '''2026-12-24 10:00:00 +0800 Notification\tDisplay is turned off
2026-12-24 10:00:30 +0800 PM Client Acks\tDelays to Sleep notifications: [com.apple.example is slow(30000 ms)]
2026-12-24 10:00:31 +0800 Sleep\tEntering Sleep state due to 'Software Sleep pid=108' path /Users/somebody/x
2026-12-24 10:00:32 +0800 Assertions\tPID 1 Created
'''
ICONS = '''2026-12-24 10:01:00.100 E  iconservicesagent[467:1a] Failed to draw icon 0x7ff0 11111111-2222-3333-4444-555555555555
2026-12-24 10:01:00.200 E  iconservicesagent[467:1b] Failed to draw icon 0x7ff1 11111111-2222-3333-4444-555555555556
2026-12-24 10:01:01.200 Df iconservicesagent[467:1b] drew one
'''
PORTAL = '''2026-12-25 10:02:00.100 Df captiveagent[1067:1a] en0: probing http://captive.apple.com/hotspot-detect.html
2026-12-25 10:02:01.100 Df captiveagent[1067:1a] en0: result captive, SSID CafeGuest, page https://login.example.net/x?mac=12:34:56:78:9a:bc from 10.1.2.3
'''
SETTINGS = '''2026-12-25 10:03:00.100 Df Wi-Fi[900:1a] hotspot list 0x7ff0 is empty
2026-12-25 10:03:01.100 Df Wi-Fi[900:1b] hotspot list 0x7ff1 is empty
'''
P2PD = """2026-12-28 10:04:13.100 E  wifip2pd[280:1935] [com.apple.wifip2pd:xpc] Rejecting XPC connection from XPCSession[BID: com.apple.airport.airportd] because there is no Wi-Fi, peer 12:34:56:78:9a:bc
2026-12-28 10:04:13.200 Df wifip2pd[280:1936] routine tick
"""
REPORT = '{"app_name":"usermanagerd","timestamp":"2026-12-23 13:10:55.00 +0800"}\n{\n  "exception" : {"type":"EXC_CRASH","signal":"SIGABRT"},\n' \
         '  "termination" : {"code":6,"indicator":"Abort trap: 6"},\n  "asi" : {"libsystem_c.dylib":["abort() called"]},\n  "threads" : []\n}\n'

# The way an exception took, as macOS writes it into a report (one line), and its images: places without a name are the program's own.
STACK = ('  "lastExceptionBacktrace" : [{"imageOffset":1015220,"symbol":"__exceptionPreprocess","symbolLocation":164,"imageIndex":5},'
         '{"imageOffset":1406260,"symbol":"-[__NSCFString hasSuffix:]","symbolLocation":176,"imageIndex":5},{"imageOffset":212348,"imageIndex":0},'
         '{"imageOffset":113644,"symbol":"_dispatch_call_block_and_release","symbolLocation":32,"imageIndex":9}],\n'
         '  "threads" : [],\n  "usedImages" : [\n  {\n    "source" : "P",\n    "name" : "Photo Booth",\n    "path" : "\\/System\\/x"\n  },\n  {\n    "name" : "AVFCapture"\n  }\n]\n')


JOIN = """2026-12-31 01:28:08.846 Df airportd[222:1e14] [com.apple.WiFiManager:] [corewifi] AUTO-JOIN: Auto-join triggered (uuid=44F45, addedAt=(null), params=trigger=known_network_added, mode=best, preferredChannels=((null)), target=((null)), autoHotspot=0, throttled=0)
2026-12-31 01:28:08.846 Df airportd[222:1e13] [com.apple.WiFiManager:] [corewifi] AUTO-JOIN: Updated associated network (<redacted> - ssid HomeNet), bssid 12:34:56:78:9a:bc
2026-12-31 01:28:08.847 Df airportd[222:1e13] [com.apple.WiFiManager:] [corewifi] AUTO-JOIN: Auto-join aborted (requeued=0, cancelled=0, error=(82 'WiFi interface is OFF'), reason=WiFiOff)
2026-12-31 01:28:08.848 Df airportd[222:1e13] [com.apple.WiFiManager:] SC: something else about scan and join
"""


def run(script, bootargs, sample=True, wake=False, pictures=None, location='well', portal=None, awdl=False, booth=False, old=False, films=False, p2p=False, asked=1):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'log.txt').write_text(LOG)
        (work / 'launchd.txt').write_text(LAUNCHD)
        (work / 'proxy.txt').write_text(PROXY)
        (work / 'audio.txt').write_text(AUDIO)
        (work / 'HAL/ShengAudio.driver').mkdir(parents=True)
        (work / 'reports').mkdir()
        (work / 'power.txt').write_text(POWER)
        (work / 'icons.txt').write_text(ICONS)
        store = work / 'Caches/com.apple.iconservices.store'
        store.mkdir(parents=True)
        (work / 'folders/ab/cd/C/com.apple.iconservices').mkdir(parents=True)
        (work / 'db/locationd').mkdir(parents=True)
        (store / 'one.isdata').touch()
        (store / 'two.isdata').touch()
        (work / 'portal.txt').write_text(PORTAL)
        (work / 'settings.txt').write_text(SETTINGS)
        if portal:
            (work / 'surface-portal.txt').write_text(portal)
        if pictures:
            (work / 'surface-pictures.txt').write_text(pictures)
        (work / 'place.txt').write_text("2026-12-24 10:00:01.000 E  locationd[90:1] *** Terminating app due to uncaught exception 'X', reason: 'no such clock'\n2026-12-24 10:00:01.100 Df locationd[90:1] at 1.23, 4.56\n")
        (work / 'reports/usermanagerd-2026-12-23-131055.ips').write_text(REPORT)
        tools = {'log': 'case "$*" in config*) ;; *org.surface.osk*) echo "Timestamp Ty Process[PID:TID]"; echo "2026-12-29 10:02:01.100 Df surface-osk[88:1a] [org.surface.osk:daemon] started (session=aqua)";; *captiveagent*) cat "%s";; *ControlCenter*) cat "%s";; *locationd*) cat "%s";; *iconservices*) cat "%s";; *coreaudiod*) cat "%s";; *xpcproxy*) cat "%s";; *launchd*) cat "%s";; *) cat "%s";; esac' % (work / 'portal.txt', work / 'settings.txt', work / 'place.txt', work / 'icons.txt', work / 'audio.txt', work / 'proxy.txt', work / 'launchd.txt', work / 'log.txt'),
                 'ps': 'echo "  205 01:11 /usr/libexec/airportd"; echo "  311 00:40 /private/var/ngpu/bin/unixnu-absentd"; echo "  9 00:01 /usr/sbin/other"; echo "  310 01:02 /usr/sbin/coreaudiod"',
                 'sample': ('while [ $# -gt 0 ]; do [ "$1" = -file ] && out=$2; shift; done; cat > "$out" <<\'EOF\'\n' + SAMPLE + 'EOF') if sample
                           else 'echo "sample: cannot examine process" >&2; exit 1',
                 'launchctl': 'echo "$*" >> "%s"; case "$*" in *bootstrap*) echo > "%s"; exit;; *locationd*) [ %d = 1 ] || [ -f "%s" ] || exit 113; echo "	runs = %d"; exit;; esac; ' % (work / 'told', work / 'back', location != 'out', work / 'back', 9 if location == 'never' else 1) + 'echo "$2 = {"; echo "	path = /System/Library/LaunchDaemons/${2#system/}.plist"; echo "	state = spawn scheduled"; echo; echo "	username = _wifip2pd"; echo "	last exit code = 78: EX_CONFIG"; echo "}"',
                 'sysctl': ('case "$*" in *waketime*) echo x >> "%s"; if [ %d = 1 ] && [ $(wc -l < "%s") -ge 3 ]; then echo "{ sec = 9 }"; else echo "{ sec = 1 }"; fi;; *) echo "%s";; esac'
                            % (work / 'asked', wake, work / 'asked', bootargs)),
                 'caffeinate': 'echo "$*" >> "%s"' % (work / 'awake'),
                 'sleep': 'echo "$1" >> "%s"' % (work / 'slept'), 'pmset': 'cat "%s"' % (work / 'power.txt'), 'pkill': 'for last; do :; done; echo "$last" >> "%s"; [ "$last" = "Siri AI" ]' % (work / 'killed'),
                 'defaults': 'echo "$*" >> "%s"' % (work / 'set'), 'pgrep': 'exit 1', 'ioreg': 'echo \'    "IOPlatformSerialNumber" = "ABC1234XYZ"\'; echo \'    "IOPlatformUUID" = "00000000-0000-0000-0000-000000000000"\'', 'nvram': 'exit 1'}
        # AirDrop's part (awdl=1): the interface is there or not, and the peer-to-peer service's own lines are a file of their own.
        (work / 'p2p.txt').write_text(P2PD)
        # The card has answered or not (kern.surface_wifi_up); and the service: none, or process 280, which is 906 once it has been ended.
        tools['sysctl'] = tools['sysctl'].replace('case "$*" in ', 'case "$*" in *surface_wifi_up*) echo %d;; *surface_wifi_p2p*) echo %d;; ' % (awdl, asked), 1)
        tools['ifconfig'] = 'echo "	ether 12:34:56:78:9a:bc"; echo "	status: inactive"'
        (work / 'join.txt').write_text(JOIN)
        tools['log'] = tools['log'].replace('config*) ;;', 'config*) ;; *\'--predicate process == "airportd"\'*) cat "%s";;' % (work / 'join.txt'), 1)
        if p2p:
            tools['pgrep'] = 'case "$2" in wifip2pd) if /usr/bin/grep -q wifip2pd "%s" 2>/dev/null; then echo 906; else echo 280; fi;; *) exit 1;; esac' % (work / 'killed')
        # A program that uses the camera ended by itself: its report in the user's reports, the exception's sentence in the log, and the way the cameras are described.
        (work / 'mine').mkdir()
        if booth:
            (work / 'mine/Photo Booth-2026-12-28-100917.ips').write_text(REPORT.replace('usermanagerd', 'Photo Booth').replace('  "threads" : []\n', STACK))
        (work / 'reason.txt').write_text("2026-12-28 10:09:17.100 E  Photo Booth[1340:5e2] *** Terminating app due to uncaught exception 'NSInvalidArgumentException', reason: '*** -[__NSCFString hasSuffix:]: nil argument', name=Somebody\n"
                                        # Boot 45: the log tool's own line holds the words looked for, comes last, and was what the boot log got.
                                        "2026-12-28 10:09:40.000 Df log[1500:6a1] [com.apple.log:] log run noninteractively, parent: 1048 (bash), args: '/usr/bin/log' 'show' '--predicate' 'eventMessage CONTAINS \"uncaught exception\"'\n")
        # The program's own lines before its end, with the header the tool prints and the exception's sentence, which is given already.
        (work / 'booth.txt').write_text("Timestamp               Ty Process[PID:TID]\n"
                                        "2026-12-28 10:09:16.900 Df Photo Booth[1340:5e2] [com.apple.cmio:] CMIO_DAL_Device: found 2 devices\n"
                                        "2026-12-28 10:09:17.000 Df Photo Booth[1340:5e2] (AVFCapture) default device is /Users/somebody/x of en0 12:34:56:78:9a:bc\n"
                                        "2026-12-28 10:09:17.100 E  Photo Booth[1340:5e2] *** Terminating app due to uncaught exception 'NSInvalidArgumentException'\n"
                                        # Boot 46: the stack as AppKit prints it pushed everything else out; of it only the program's own places stay.
                                        "2026-12-28 10:09:17.101 E  Photo Booth[1340:5e2] [com.apple.AppKit:General] 3   Photo Booth                         0x0000000104c33d7c Photo Booth + 212348\n" +
                                        "".join(f"2026-12-28 10:09:17.101 E  Photo Booth[1340:5e2] [com.apple.AppKit:General] {n}  AppKit                              0x000000018df82720 _DPSNextEvent + 576\n" for n in range(4, 27)))
        tools['log'] = tools['log'].replace('config*) ;;', 'config*) ;; *"uncaught exception"*) cat "%s";; *process\\ ==\\ \\"Photo\\ Booth\\"*) cat "%s";;' % (work / 'reason.txt', work / 'booth.txt'), 1)
        tools['sysctl'] = tools['sysctl'].replace('case "$*" in ', 'case "$*" in *camera_way=1*) echo 1 > "%s";; *camera_way*) cat "%s" 2>/dev/null || echo 0;; ' % (work / 'way', work / 'way'), 1)
        # The start's own time, and a report's: written since this start, or (old) left by the one before.
        tools['sysctl'] = tools['sysctl'].replace('case "$*" in ', 'case "$*" in *boottime*) echo "{ sec = 1798450000, usec = 12 } Mon Dec 28 11:41:47 2026";; ', 1)
        tools['stat'] = 'echo %d' % (1798449000 if old else 1798450300)
        tools['system_profiler'] = 'echo "      Model ID: one"; echo "      Model ID: two"'
        tools['log'] = tools['log'].replace('config*) ;;', 'config*) ;; *\'--predicate process == "wifip2pd"\'*) cat "%s";;' % (work / 'p2p.txt'), 1)
        # A program that shows the cameras runs, and has given an error without ending.
        if films:
            tools['pgrep'] = '[ "$2" = "QuickTime Player" ]'
        (work / 'films.txt').write_text("Timestamp               Ty Process[PID:TID]\n" + "2026-12-28 13:35:10.100 E  QuickTime Player[440:5e2] [com.apple.avfoundation:] recording of en0 12:34:56:78:9a:bc failed -11800\n" * 3 +
                                        "2026-12-28 13:35:11.100 Df Photo Booth[1340:5e2] native-metal: compiler-extra-args-v1 forwarded\n")
        tools['log'] = tools['log'].replace('config*) ;;', 'config*) ;; *VTEncoderXPCService*) cat "%s";;' % (work / 'films.txt'), 1)
        for name, body in tools.items():
            (work / name).write_text('#!/bin/sh\n' + body + '\n')
            (work / name).chmod(stat.S_IRWXU)
        for name in ('rm', 'grep', 'awk', 'head', 'tail', 'sed', 'cut', 'sort', 'uniq', 'tr', 'ls', 'find', 'wc', 'fold'):
            (work / name).symlink_to(subprocess.run(['sh', '-c', 'command -v ' + name], capture_output=True, text=True, check=True).stdout.strip())
        here = script.replace('/usr/sbin/', str(work) + '/').replace('/usr/bin/', str(work) + '/').replace('/bin/sleep', str(work / 'sleep'))
        for name in ('ps', 'launchctl', 'ls'):
            here = here.replace('/bin/' + name + ' ', str(work / name) + ' ')
        here = here.replace('/sbin/ifconfig', str(work / 'ifconfig')).replace('/Users/*/Library/Logs/DiagnosticReports', str(work / 'mine'))
        here = here.replace('/bin/rm', str(work / 'rm')).replace('/dev/console', str(work / 'console')).replace('/private/tmp/', str(work) + '/').replace('/private/var/folders', str(work / 'folders')).replace('/private/var/db', str(work / 'db')).replace('/Library/Caches', str(work / 'Caches'))
        here = here.replace('/Library/Logs/DiagnosticReports', str(work / 'reports')).replace('/Library/Audio/Plug-Ins/HAL', str(work / 'HAL'))
        here = here.replace('/Library/LaunchAgents/', str(work) + '/').replace('> ' + str(work / 'console'), '>> ' + str(work / 'console'))
        assert subprocess.run(['sh', '-c', here], env={'PATH': os.environ['PATH']}).returncode == 0
        time.sleep(0.3)                                      # the stand-in for caffeinate is started in the background
        console = (work / 'console').read_text() if (work / 'console').exists() else ''
        words = lambda name: (work / name).read_text().splitlines() if (work / name).exists() else []
        assert (store / 'one.isdata').exists()               # nothing is thrown away
        did = {'killed': words('killed'), 'place': [l for l in words('told') if 'locationd' in l and not l.startswith('print')], 'set': [l for l in words('set') if 'locationd' in l], 'awake': words('awake'), 'anew': [l for l in words('told') if 'kickstart' in l], 'way': words('way')}
        slept = (work / 'slept').read_text().split() if (work / 'slept').exists() else []
        return console.replace(str(work), '<work>'), slept, did


with tempfile.TemporaryDirectory() as work:
    subprocess.run([sys.executable, str(root / 'tools/build-wifi-log.py'), work], check=True, capture_output=True)
    job = plistlib.loads((Path(work) / 'Library/LaunchDaemons/org.surface.wifi-log.plist').read_bytes())
script = job['ProgramArguments'][2]
assert job['ProgramArguments'][:2] == ['/bin/sh', '-c'] and job['UserName'] == 'root' and job['RunAtLoad'] is True
assert subprocess.run(['sh', '-n', '-c', script]).returncode == 0 and 'touch' not in script
assert '/usr/libexec/wifip2pd' not in script and 'plutil' not in script and 'codesign' not in script     # no program of Apple's is named to be read or run

out, slept, did = run(script, 'surface-on=wifi:4,bt:2 -v')
lines = out.splitlines()
p2p = [l for l in lines if l.startswith('Surface wifi p2p: ')]
respawn = [l for l in lines if l.startswith('Surface respawn: ')]
why = [l for l in lines if l.startswith('Surface wifi why: ')]
later = [l for l in lines if l.startswith('Surface wifi log: ')]
sample = [l for l in lines if l.startswith('Surface wifi sample: ')]
kept = [l[len('Surface icons kept: '):] for l in lines if l.startswith('Surface icons kept: ')]
draws = [l for l in lines if l.startswith('Surface icons sample: ')]
icons = [l[len('Surface icons: '):] for l in lines if l.startswith('Surface icons: ')]
page = [l for l in lines if l.startswith('Surface settings sample: ')]
# The on-screen keyboard's program: six looks in the start under test (no entry's name in the arguments), none in the others.
assert slept.count('299') == 6 and out.count('Surface keyboard on screen: 02:01 surface-osk[88:1a] [org.surface.osk:daemon] started (session=aqua)') == 6 and 'Timestamp Ty' not in out, out
assert run(script, 'surface-on=wifi:4 surface-entry=day')[1].count('299') == 0
assert slept.count('61') == 46 and sorted(s for s in slept if s not in ('20', '15', '61', '23', '46', '299')) == ['30', '300', '40', '45', '60'] and slept.count('23') == 40 and slept.count('46') == 60 and slept.count('20') == 180 and slept.count('15') == 40 and 'Surface place' not in out          # Maps does not run: the place loop only waits
assert [l.split() for l in out.splitlines() if 'settings log' in l] == ['Surface settings log: 2 Wi-Fi[N] hotspot list 0xN is empty'.split()] and 'Surface login' not in out, out
place = lambda: [l[len('Surface location: '):] for l in out.splitlines() if l.startswith('Surface location: ')]
assert place() == ['started 1 times'], place()
who = [l for l in lines if l.startswith('Surface identity: ')]
load = [l for l in lines if l.startswith('Surface load: ')]
# The shape of the serial number and not the number: the stand-in's ABC1234XYZ is ten characters of ten kinds; no value of the two keys is there.
assert len(who) == 1 and 'serial number 10 characters, 10 different; hardware UUID 36 characters, 2 different; MLB 0 characters, 0 different' in who[0], who
assert 'ABC1234XYZ' not in out and '00000000-0000' not in out and len(load) == 45 and all('enableWSAA' in l and '; battery ' in l for l in load), load
assert len(p2p) + len(respawn) + len(why) + len(later) + len(sample) + len(icons) + len(page) + len(kept) + len(draws) + len(who) + len(load) + 3 + 6 == len(lines)
assert sum(l.startswith('Surface colour profiles: ') and l.endswith("of this panel's in /Library/ColorSync/Profiles") for l in lines) == 1
assert len(page) == 2 * len(sample) and 'mach_msg2_trap' in page[3]          # the page's, then airportd's
assert len(icons) == 2 and icons[0] == icons[1], icons
assert icons[0].split()[0] == '2' and 'iconservicesagent[N] Failed to draw icon 0xN <id>' in icons[0], icons
assert len(kept) == 15 and kept[3].split(':')[1].strip() == '2' and kept[4].split() == ['2', '.isdata'] and '/folders/<id>/C/com.apple.iconservices' in ''.join(kept[:3]) and '/ab/cd' not in out, kept
assert len(draws) == 6 and did == {'killed': [], 'place': ['enable system/com.apple.locationd'], 'set': [], 'awake': [], 'anew': [], 'way': []}, did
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
out, slept, did = run(script, 'surface-on=wifi:4,bt:2,5g:3,audio:8 -v')
sound = [l[len('Surface sound log: '):] for l in out.splitlines() if l.startswith('Surface sound log: ')]
assert len(sound) == 4 and 'coreaudiod' in sound[0] and sound[1] == 'ShengAudio.driver', sound
assert sound[2] == 'coreaudiod[N] HALS_PlugInManager: loaded plug-in ShengAudio.driver, deviceName=<name>' and sound[3].endswith('ShengAudio: open failed 0xe00002c7 from <ip>'), sound
assert out.index('Surface wifi sample: ') < out.index('Surface sound log: ') and 'Speakers' not in out and 'routine' not in out
out, slept, did = run(script, 'surface-on=wifi:4', False)
assert 'Surface wifi sample: no sample:' in out and 'cannot examine process' in out and 'Surface wifi log: ' in out
out, slept, did = run(script, 'surface-on=5g:3 -v')
assert out == '' and slept == [] and did['awake'] == []
# 2026-12-27: the look's entry is kept from sleeping by itself for five minutes (display and system); no other entry is.
out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9,perf:4 diag=1')
assert did['awake'] == ['-d -i -t 300'] and out.splitlines()[0] == 'Surface look: idle sleep held off for 300 s', (did, out[:200])
out, slept, did = run(script, 'surface-on=perf:4')
assert did['awake'] == ['-d -i -t 300'] and out == 'Surface look: idle sleep held off for 300 s\n' and slept == []
out, slept, did = run(script, 'surface-on=wifi:4', wake=True, pictures='look 1: 61 programs, 3 with a picture of their own\ndone\n', location='out')
power = [l[len('Surface power log: '):] for l in out.splitlines() if l.startswith('Surface power log: ')]
assert len(power) == 2 and 'com.apple.example is slow(30000 ms)' in power[0] and 'Entering Sleep' in power[1] and 'path /Users/<user>/x' in power[1], power
assert 'somebody' not in out
assert did['killed'] == ['Siri AI', 'Spotlight', 'Apps'] and slept.count('15') == 1, did
assert [l for l in out.splitlines() if 'icons seen' in l] == ['Surface icons seen: look 1: 61 programs, 3 with a picture of their own', 'Surface icons seen: done', 'Surface icons seen: Siri AI is started again'], out
assert place() == ['was left out, is back', 'started 1 times'] and did['set'] == [] and [l.split()[0] for l in did['place']] == ['enable', 'bootstrap'], did
out, slept, did = run(script, 'surface-on=wifi:4', location='never', pictures='look 1: 61 programs\n')
assert did['killed'] == [] and 'icons seen' not in out              # the tool is not done: nothing is ended
assert place()[0] == 'started 9 times' and "reason: 'no such clock'" in place()[1] and place()[-1].startswith('still ends itself: left out') and '4.56' not in out, place()
assert did['place'] == ['enable system/com.apple.locationd', 'disable system/com.apple.locationd', 'bootout system/com.apple.locationd'] and did['set'] == [], did
out, slept, did = run(script, 'surface-on=wifi:4', portal='connection 1: an address\nconnection 1, question 1: a login page answers (302)\n')
login = [l for l in out.splitlines() if l.startswith('Surface login')]
assert login[:2] == ['Surface login page: connection 1: an address', 'Surface login page: connection 1, question 1: a login page answers (302)'] and len(login) == 4, login      # told once
assert 'probing http://<page>' in login[2] and 'result captive' in login[3] and not any(w in out for w in ('CafeGuest', 'example.net', '12:34', '10.1.2.3')), login
# 2026-12-28, AirDrop, as of 2026-12-31 (after build 166b8a6): with awdl=1, once the card has answered, the peer-to-peer service is left
# alone when the kernel kept it waiting for the card (kern.surface_wifi_p2p 1) or it never asked before (0); only when it was refused
# (-1) is it ended, by the signal that cannot be refused (launchd refused to start it anew on the device, build aa133c7, and is not
# asked). 25 s on: Wi-Fi's state, the service's state and words, airportd's lines about joining by itself. Without awdl=1 none of it.
for asked in (1, 0):
    out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9,camera awdl=1 -v', awdl=True, p2p=True, asked=asked)
    air = [l for l in out.splitlines() if l.startswith('Surface AirDrop')]
    assert did['anew'] == [] and 'wifip2pd' not in did['killed'] and slept.count('25') == 1 and slept.count('0.5') == 0, (did, slept)
    assert air.pop(0).startswith('Surface AirDrop: codes: ')
    assert air[0] == ('Surface AirDrop: the card answered after 0 waits of half a second; the peer-to-peer service (process 280) is left as it is: '
                      'it was not refused (kern.surface_wifi_p2p %d: 1 kept waiting for the card, 0 did not ask before it)' % asked), air
    assert air[1] == 'Surface AirDrop: Wi-Fi 25 s after the card: status: inactive' and 'state = ' in air[2] and 'because there is no Wi-Fi, peer <mac>' in air[-3], air
    assert air[-2:] == ['Surface AirDrop: 28:08.846 AUTO-JOIN: Auto-join triggered (trigger=known_network_added, mode=best',
                        "Surface AirDrop: 28:08.847 AUTO-JOIN: Auto-join aborted (requeued=0, cancelled=0, error=(82 'WiFi interface is OFF'), reason=WiFiOff)"], air[-2:]
    assert not any(w in l for l in air for w in ('routine', '12:34', 'HomeNet', 'something else'))
# Refused all the same: ended at once, and the one that follows is looked for.
out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9,camera awdl=1 -v', awdl=True, p2p=True, asked=-1)
air = [l for l in out.splitlines() if l.startswith('Surface AirDrop')]
assert did['killed'].count('wifip2pd') == 1 and slept.count('0.5') == 0 and air[1] == ('Surface AirDrop: the card answered after 0 waits of half a second; the peer-to-peer service (process 280) had been refused before it '
                                                                                         'and was ended (pkill says 1); the one after it is 906, seen after 0 looks of half a second'), (did, air)
# Refused, and no service runs as the card answers: nothing to end.
out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9,camera awdl=1 -v', awdl=True, asked=-1)
air = [l for l in out.splitlines() if l.startswith('Surface AirDrop')]
assert 'wifip2pd' not in did['killed'] and slept.count('0.5') == 0 and 'process none) is left as it is' in air[1], (did, air)
out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9 awdl=1', p2p=True)
air = [l for l in out.splitlines() if l.startswith('Surface AirDrop')]
assert did['anew'] == [] and 'wifip2pd' not in did['killed'] and slept.count('0.5') == 240 and air[1:] == ['Surface AirDrop: the card has not answered after two minutes: the peer-to-peer service is left as it started'], (did, air)
out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9,camera -v', awdl=True, p2p=True)
assert 'wifip2pd' not in did['killed'] and 'Surface AirDrop' not in out
# 2026-12-29: the six-figure codes are switched off when nobody has set them, once and with sharingd started anew, and left alone otherwise; while an
# incoming file is shown its programs' words are fetched, without addresses, twelve times at most.
with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    part = script[script.index('codes=/Library'):script.index('waits=0;')]
    seen = script[script.index('round=0; said=0; while [ $round -lt 400 ]'):]
    seen = seen[:seen.index(' ;; esac')]
    def tried(text, **tools):
        for name, body in tools.items():
            (work / name).write_text('#!/bin/sh\n' + body + '\n')
            (work / name).chmod(0o755)
        text = re.sub(r'/usr/bin/(defaults|pkill|pgrep|log)', lambda m: str(work / m[1]), text).replace('/bin/sleep', str(work / 'sleep')).replace('> /dev/console', '')
        return subprocess.run(['sh', '-c', text], capture_output=True, text=True, check=True).stdout.splitlines()
    kept = f'case $1 in read) cat {work}/set 2>/dev/null;; write) shift 4; [ $1 = false ] && echo 0 > {work}/set;; esac'
    assert tried(part, defaults=kept, pkill=f'echo $2 >> {work}/ended') == ['Surface AirDrop: codes switched off (nobody had set them)', 'Surface AirDrop: codes: 0']
    assert tried(part) == ['Surface AirDrop: codes: 0'] and (work / 'ended').read_text() == 'sharingd\n'
    (work / 'set').write_text('1\n')
    assert tried(part) == ['Surface AirDrop: codes: 1'] and (work / 'ended').read_text() == 'sharingd\n'
    lines = "2026-12-29 10:20:31.123 E  sharingd[566:1a2b] [com.apple.sharing:AirDrop] Receive failed for 12:34:56:78:9a:bc at 10.0.0.9\n2026-12-29 10:20:32.000 Df sharingd[566:1a2b] nothing of note\n"
    got = tried(seen, pgrep='exit 0', log=f"cat <<'EOF'\n{lines}EOF", sleep='exit 0')
    assert got == ['Surface AirDrop file: 20:31 sharingd[N] [com.apple.sharing:AirDrop] Receive failed for <mac> at <ip>'] * 12, got[:3]
    assert tried(seen, pgrep='exit 1') == []
assert 'kickstart' not in script and 'pkill -x wifip2pd' not in script and script.count('pkill -9 -x wifip2pd') == 1 and 'ifconfig awdl0' not in script and script.count('kern.surface_wifi_up') == 2 and script.count('kern.surface_wifi_p2p') == 2
# 2026-12-28, Photo Booth ended by itself: how, the exception's own sentence, and how many cameras macOS lists. Nothing is switched
# and nothing of this port's is ended (build aa133c7: the second way of describing the cameras did not help, and the report it went
# by was the start before's). A report older than this start is left out.
out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9,camera', booth=True)
crash = [l[len('Surface crash: '):] for l in out.splitlines() if l.startswith('Surface crash: ')]
assert crash[0] == 'Photo Booth' and '"exception"' in crash[1] and crash[-5] == "Photo Booth[N] *** Terminating app due to uncaught exception 'NSInvalidArgumentException', reason: '*** -[__NSCFString hasSuffix:]: nil argument', name=<name>", crash
# Boot 45: not the log tool's own line; and the program's own last words, without the tool's header, the sentence given already, a user's name or an address.
assert not any('log run noninteractively' in l for l in crash), crash
assert crash[-4:-1] == ['its own words: Photo Booth[N] [com.apple.cmio:] CMIO_DAL_Device: found 2 devices', 'its own words: Photo Booth[N] (AVFCapture) default device is /Users/<user>/x of en0 <mac>',
                        'its own words: Photo Booth[N] [com.apple.AppKit:General] 3   Photo Booth                         0x0000000104c33d7c Photo Booth + 212348'], crash
# Boot 46: the way the exception took, the program's own places in it by image and place, and which image is which.
assert 'way: 5+1015220 __exceptionPreprocess;5+1406260 -[__NSCFString hasSuffix:];0+212348;9+113644 _dispatch_call_block_and_release;' in crash and 'images from 0: "Photo Booth" "AVFCapture" ' in crash, crash
assert crash[-1] == 'cameras macOS lists now: 2' and 'SurfaceCamera' not in did['killed'] and did['way'] == [] and 'Surface camera:' not in out, (did, crash)
out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9,camera', booth=True, old=True)
assert 'Surface crash:' not in out and 'surface_camera_way' not in script, out
# 2026-12-28, build e40043d: QuickTime Player gave an error and left no report. While it runs its errors are fetched, six times at most, each sentence once with its count.
out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9,camera', films=True)
films = [l for l in out.splitlines() if l.startswith('Surface films: ')]
assert len(films) == 12 and films[0].split() == 'Surface films: 3 QuickTime Player[N] [com.apple.avfoundation:] recording of en0 <mac> failed -11800'.split() and films[1].endswith('1 Photo Booth[N] native-metal: compiler-extra-args-v1 forwarded'), films
out, slept, did = run(script, 'surface-on=wifi:4,5g:3,audio:9,camera')
assert 'Surface films:' not in out
print('PASS: Wi-Fi service log job: who runs, how crashes ended, the peer-to-peer service\'s state, the later lines, the sample\'s call graph; the audio service\'s lines when the sound device is asked for; the Wi-Fi page\'s sample; the power service\'s lines after a wake; the store of app pictures and its services; the location service; names and addresses out; nothing without Wi-Fi')
