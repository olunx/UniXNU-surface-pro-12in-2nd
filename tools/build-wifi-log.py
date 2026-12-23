#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""What the system's own Wi-Fi service says and why its helper does not start, into this port's boot log: one launchd job in the Data
volume's /Library/LaunchDaemons.

The driver's side of Wi-Fi is in the boot log; the system's side is only in the system's log store on the running machine, and the
two have to be read together. In a boot whose arguments switch Wi-Fi on, this job writes to the console, which the boot log records
(patches/xnu/surface-log-after-console-off.patch). Addresses are replaced by <mac> and <ip>, what follows the word ssid and the
value of anything called a name or a network by <name>; the system's log already hides private values.

What is known (each from a boot's log, see porting.toml, network):
 - airportd's queue for the interface (xpc-intf-ctx.en0) stands in -[WiFiP2PAWDLStateMonitor copyActiveServiceUniqueIdentifiers], a
   synchronous question to the Wi-Fi peer-to-peer daemon that is never answered; auto-join and every client's request wait for that
   queue (the system's /usr/bin/sample, boots 46 and 48). That sample is no longer taken.
 - The peer-to-peer daemon never runs (boot 52, build c4d1fff): launchd starts it every ten seconds and its helper ends with exit code
   78 within 3 ms ('xpcproxy exited due to exit(78)', 'last exit code = 78: EX_CONFIG'), before the daemon's own program runs. The same
   happens to com.apple.security.cryptexd and com.apple.mobileactivationd, and usermanagerd ends with an abort again and again.

Round 75 asks why, about 105 s after the start ('Surface wifi why:'): the keys of the three services' launchd descriptions side by
side (what they share and others lack), the peer-to-peer daemon's description and launchd's full account of it, the program's file
and the summary of its signature, and what the helper (xpcproxy) and launchd say when it fails, counted. Before that, at 45 s
('Surface wifi p2p:'): which of the Wi-Fi programs run, and the newest crash reports' names with the words of each that say how the
program ended (its exception, termination and the library's own message). Then the services that ended, counted ('Surface
respawn:'), and what airportd, WiFiAgent, wifid and wifip2pd said about scans, power, joining or a failure ('Surface wifi log:').

It also removes the launchd agent of round 62 (GIGACAGE_ENABLED), which stays on the Data volume once written. No program of Apple's
is changed, taken apart or run by hand: descriptions and the signature's summary are read with the system's own tools.

Output: <out>/Library/LaunchDaemons/org.surface.wifi-log.plist, the layout of tools/build-surface-gpu-addon-ci.py --extra.
"""
import plistlib
import sys
from pathlib import Path

PROGRAMS = 'process == "airportd" OR process == "WiFiAgent" OR process == "wifid" OR process == "wifip2pd"'
WORDS = 'scan|power|join|driver|avail|fail|error|denied|unable|time[d ]*out|location|country|locale|interface|disab|enabl|not |virtual|reject|p2p'
NOISE = 'BEGIN REQ|END REQ|Update skipped|Received state update|os_boot_mode_query'
MASK = ("/usr/bin/sed -E -e 's/([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}/<mac>/g' -e 's/([Ss][Ss][Ii][Dd])[^,;)]*/\\1 <name>/g' "
        "-e 's/(([Nn]etwork|[Nn]ame)[A-Za-z]*[=:] ?)[^,;) ]*/\\1<name>/g' -e 's/([0-9]{1,3}[.]){3}[0-9]{1,3}/<ip>/g' | /usr/bin/cut -c1-240")
RESPAWN = ("/usr/bin/log show --last 4m --style compact --predicate 'process == \"launchd\"' 2>&1 | "
           "/usr/bin/grep -E 'exited|respawn|abnormal|Pushing' | /usr/bin/grep -v mdworker | "
           "/usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +launchd\\[[0-9a-fx:]+\\] //' -e 's/\\[[0-9]+\\]/[N]/g' -e 's/[0-9]+ seconds/N seconds/g' -e 's/ran for [0-9]+ms/ran for N ms/' | "
           "/usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | /usr/bin/head -n 20 | /usr/bin/cut -c1-220 | "
           "/usr/bin/sed 's/^/Surface respawn: /' > /dev/console; ")
P2P = ("{ /bin/ps -axo pid,etime,comm | /usr/bin/grep -E 'wifip2pd|airportd|wifid|WiFiAgent' | /usr/bin/grep -v grep; "
       "/bin/ls -t /Library/Logs/DiagnosticReports 2>/dev/null | /usr/bin/head -n 6; "
       "for report in $(/bin/ls -t /Library/Logs/DiagnosticReports/*.ips 2>/dev/null | /usr/bin/head -n 2); do "
       "echo \"$report\"; /usr/bin/grep -o -E '\"(exception|termination|asi)\" *: *\\{[^}]*\\}' \"$report\" 2>/dev/null | /usr/bin/head -n 3; done; } | "
       "/usr/bin/cut -c1-300 | /usr/bin/sed 's/^/Surface wifi p2p: /' > /dev/console; ")
WHY = ("{ for service in wifip2pd security.cryptexd mobileactivationd airportd; do "
       "about=$(/bin/launchctl print system/com.apple.$service 2>&1 | /usr/bin/sed -n 's/^[[:space:]]*path = //p' | /usr/bin/head -n 1); "
       "echo \"keys of $service ($about):\" $(/usr/bin/plutil -p \"$about\" 2>&1 | /usr/bin/grep -E '^  \"' | /usr/bin/cut -d'\"' -f2 | /usr/bin/sort | /usr/bin/tr '\\n' ' '); "
       "[ $service = wifip2pd ] && /usr/bin/plutil -p \"$about\" 2>&1 | /usr/bin/head -n 45; done; "
       "/bin/ls -l /usr/libexec/wifip2pd 2>&1; "
       "/usr/bin/codesign -dvv /usr/libexec/wifip2pd 2>&1 | /usr/bin/grep -E '^(Identifier|Format|CodeDirectory|Runtime|Launch)' | /usr/bin/head -n 6; "
       "/bin/launchctl print system/com.apple.wifip2pd 2>&1 | /usr/bin/grep -v -E '^[[:space:]]*$' | /usr/bin/head -n 60; "
       "/usr/bin/log show --last 3m --info --debug --style compact --predicate "
       "'process == \"xpcproxy\" OR (process == \"launchd\" AND (eventMessage CONTAINS \"wifip2pd\" OR eventMessage CONTAINS \"cryptexd\"))' 2>&1 | "
       "/usr/bin/grep -v -E 'exited due to|service state|Pushing respawn|Successfully spawned' | "
       "/usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' -e 's/[0-9]+ seconds/N seconds/g' | "
       "/usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | /usr/bin/head -n 40; } | " + MASK.replace('-c1-240', '-c1-300') +
       " | /usr/bin/sed 's/^/Surface wifi why: /' > /dev/console; ")
LATER = ("/usr/bin/log show --last 3m --info --style compact --predicate '" + PROGRAMS + "' 2>&1 | "
         "/usr/bin/grep -v -E '" + NOISE + "|_healthCheckTimerHandler' | /usr/bin/grep -E -i '" + WORDS + "' | /usr/bin/tail -n 80 | " + MASK +
         " | /usr/bin/sed 's/^/Surface wifi log: /' > /dev/console")
SCRIPT = (
    '/bin/rm -f /Library/LaunchAgents/org.surface.session.plist; '
    'case "$(/usr/sbin/sysctl -n kern.bootargs)" in *wifi:*|*surface-wifi=*) ;; *) exit 0 ;; esac; '
    '/bin/sleep 45; ' + P2P + '/bin/sleep 60; ' + RESPAWN + WHY + LATER)


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: build-wifi-log.py <output directory>')
    folder = Path(sys.argv[1]) / 'Library/LaunchDaemons'
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'org.surface.wifi-log.plist').write_bytes(plistlib.dumps({
        'Label': 'org.surface.wifi-log', 'ProgramArguments': ['/bin/sh', '-c', SCRIPT], 'RunAtLoad': True, 'UserName': 'root',
        'ProcessType': 'Background'}))
    print('Wi-Fi log: why the peer-to-peer daemon does not start, the services that end, and the Wi-Fi service\'s lines go to the boot log in boots with Wi-Fi')


if __name__ == '__main__':
    main()
