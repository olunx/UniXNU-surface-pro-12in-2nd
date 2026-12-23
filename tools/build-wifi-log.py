#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""What the system's own Wi-Fi service says and where it stands, into this port's boot log: one launchd job in the Data volume's
/Library/LaunchDaemons.

The driver's side of Wi-Fi is in the boot log; the system's side (airportd, WiFiAgent, wifid) is only in the system's log store on the
running machine, and the two have to be read together. In a boot whose arguments switch Wi-Fi on, this job writes to the console, which
the boot log records (patches/xnu/surface-log-after-console-off.patch):
 1. about a minute after the start, where airportd's threads stand, from the system's /usr/bin/sample over two seconds ('Surface wifi
    sample:', the call graph only, 150 lines at most: names of functions, no data of the process);
 2. a minute later (not earlier: in boot 46 the log store answered 'cannot use --last when archive metadata is missing' 74 s after
    the start), the peer-to-peer daemon's own first lines ('Surface wifi start:', 80 at most), and since round 74 what the note at
    RESPAWN below lists ('Surface respawn:', 'Surface wifi p2p:');
 3. then what airportd, WiFiAgent, wifid and wifip2pd said about scans, power, joining, the driver, a virtual machine or a failure
    in the last three minutes ('Surface wifi log:', 150 at most).
Addresses are replaced by <mac> and <ip>, what follows the word ssid and the value of anything called a name or a network by <name>;
the system's log already hides private values.

Why 1 and 2 (boot 44 of 2026-12-23, build 65d089c): every two seconds airportd says that its main run loop is not alive and has never
checked in ('gRunLoop Health check NOT alive ... count[0]'), from its start to the shut-down; requests answered on its other threads
work, a scan asked for by the settings pane is 'passed to the daemon' and comes back empty half a minute later without the driver
ever being asked. So its main thread stands somewhere from the start, and that place is what the sample names. Round 67's first
dump kept the last 200 lines of three minutes and so had lost the start.

What the sample said (boot 46, build 9e014ea): the main thread is idle in its run loop after all; the queue of the interface
(xpc-intf-ctx.en0) stands in -[WiFiP2PAWDLStateMonitor copyActiveServiceUniqueIdentifiers], a synchronous question to the Wi-Fi
peer-to-peer daemon that is never answered, and auto-join and every client's request wait for that queue. See boot-menu.toml,
vmm-hide.

It also removes the launchd agent of round 62 (GIGACAGE_ENABLED), which stays on the Data volume once written. No program of Apple's
is changed or taken apart: the sample is the system's own tool's list of which functions the threads are in.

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
# Round 74. The sample of boot 48 (build 0450821, vmm-hide=wifip2pd in the arguments) still shows airportd's queue waiting for the
# peer-to-peer daemon's answer, and that boot's log has a service started again every ten seconds by three or four of launchd's
# helpers at a time ('xpcproxy[..]' lines), in every entry: some services end as soon as they start. So: what launchd says of
# services that ended (counted, the names kept), whether wifip2pd runs and how often it was started, its own first lines, where its
# threads stand, and the names of the newest crash reports with the two words of each that say how the program ended.
RESPAWN = ("/usr/bin/log show --last 4m --style compact --predicate 'process == \"launchd\"' 2>&1 | "
           "/usr/bin/grep -E 'exited|respawn|abnormal|Pushing' | "
           "/usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +launchd\\[[0-9a-fx:]+\\] //' -e 's/\\[[0-9]+\\]/[N]/g' -e 's/[0-9]+ seconds/N seconds/g' | "
           "/usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | /usr/bin/head -n 40 | /usr/bin/cut -c1-220 | "
           "/usr/bin/sed 's/^/Surface respawn: /' > /dev/console; ")
P2P = ("{ /bin/ps -axo pid,etime,comm | /usr/bin/grep -E 'wifip2pd|airportd|wifid|WiFiAgent' | /usr/bin/grep -v grep; "
       "/bin/launchctl print system/com.apple.wifip2pd 2>&1 | /usr/bin/grep -E 'state =|pid =|runs =|last exit|program =|spawn type' | /usr/bin/head -n 8; "
       "/bin/ls -t /Library/Logs/DiagnosticReports 2>/dev/null | /usr/bin/head -n 12; "
       "for report in $(/bin/ls -t /Library/Logs/DiagnosticReports/*.ips 2>/dev/null | /usr/bin/head -n 4); do "
       "echo \"$report\"; /usr/bin/grep -o -E '\"(exception|termination)\" *: *\\{[^}]*\\}' \"$report\" 2>/dev/null | /usr/bin/head -n 2; done; "
       "if [ -x /usr/bin/sample ]; then /usr/bin/sample wifip2pd 1 -mayDie -file /private/tmp/surface-wifip2pd.txt > /private/tmp/surface-wifip2pd.err 2>&1; fi; "
       "if [ -s /private/tmp/surface-wifip2pd.txt ]; then "
       "/usr/bin/awk '/^Call graph:/{on=1} /^Total number in stack/{on=0} on' /private/tmp/surface-wifip2pd.txt | /usr/bin/head -n 70; "
       "else echo 'no sample of wifip2pd:'; /usr/bin/head -n 2 /private/tmp/surface-wifip2pd.err 2>&1; fi; } | "
       "/usr/bin/cut -c1-200 | /usr/bin/sed 's/^/Surface wifi p2p: /' > /dev/console; ")
START = ("/usr/bin/log show --last 4m --info --style compact --predicate 'process == \"wifip2pd\"' 2>&1 | "
         "/usr/bin/grep -v -E '" + NOISE + "' | /usr/bin/head -n 80 | " + MASK +
         " | /usr/bin/sed 's/^/Surface wifi start: /' > /dev/console; ")
SAMPLE = ("if [ -x /usr/bin/sample ]; then /usr/bin/sample airportd 2 -mayDie -file /private/tmp/surface-airportd.txt "
          "> /private/tmp/surface-airportd.err 2>&1; fi; "
          "if [ -s /private/tmp/surface-airportd.txt ]; then "
          "/usr/bin/awk '/^Call graph:/{on=1} /^Total number in stack/{on=0} on' /private/tmp/surface-airportd.txt | /usr/bin/head -n 150; "
          "else echo 'no sample:'; /usr/bin/head -n 3 /private/tmp/surface-airportd.err 2>&1; fi | "
          "/usr/bin/cut -c1-200 | /usr/bin/sed 's/^/Surface wifi sample: /' > /dev/console; ")
LATER = ("/usr/bin/log show --last 3m --info --style compact --predicate '" + PROGRAMS + "' 2>&1 | "
         "/usr/bin/grep -v -E '" + NOISE + "|_healthCheckTimerHandler' | /usr/bin/grep -E -i '" + WORDS + "' | /usr/bin/tail -n 150 | " + MASK +
         " | /usr/bin/sed 's/^/Surface wifi log: /' > /dev/console")
SCRIPT = (
    '/bin/rm -f /Library/LaunchAgents/org.surface.session.plist; '
    'case "$(/usr/sbin/sysctl -n kern.bootargs)" in *wifi:*|*surface-wifi=*) ;; *) exit 0 ;; esac; '
    '/bin/sleep 45; ' + SAMPLE + P2P + '/bin/sleep 60; ' + RESPAWN + START + LATER)


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: build-wifi-log.py <output directory>')
    folder = Path(sys.argv[1]) / 'Library/LaunchDaemons'
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'org.surface.wifi-log.plist').write_bytes(plistlib.dumps({
        'Label': 'org.surface.wifi-log', 'ProgramArguments': ['/bin/sh', '-c', SCRIPT], 'RunAtLoad': True, 'UserName': 'root',
        'ProcessType': 'Background'}))
    print('Wi-Fi log: airportd\'s first lines, where its threads stand, and the service\'s later lines go to the boot log in boots with Wi-Fi')


if __name__ == '__main__':
    main()
