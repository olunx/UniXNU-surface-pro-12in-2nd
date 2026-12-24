#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""What the system's own Wi-Fi service says and does, into this port's boot log: one launchd job in the Data volume's
/Library/LaunchDaemons.

The driver's side of Wi-Fi is in the boot log; the system's side is only in the system's log store on the running machine, and the
two have to be read together. In a boot whose arguments switch Wi-Fi on, this job writes to the console, which the boot log records
(patches/xnu/surface-log-after-console-off.patch). Addresses are replaced by <mac> and <ip>, what follows the word ssid and the
value of anything called a name or a network by <name>; the system's log already hides private values.

What is known (each from a boot's log, see porting.toml, network):
 - airportd's queue for the interface (xpc-intf-ctx.en0) stood in -[WiFiP2PAWDLStateMonitor copyActiveServiceUniqueIdentifiers], a
   synchronous question to the Wi-Fi peer-to-peer daemon that was never answered; auto-join and every client's request waited for
   that queue (the system's /usr/bin/sample, boots 46 and 48).
 - That daemon never ran: the pinned framework's kernel refuses its program, with mobileactivationd's and cryptexd's (boot 57: 'Service
   could not initialize: posix_spawn(/usr/libexec/wifip2pd), error 0x1 - Operation not permitted'; deny-exec in
   macos-droidvm-k27-parity.patch), and this port's bundle lacked the framework's stand-in that answers in their place. Round 77
   adds it (tools/build-absent-service.py).

So this job now shows whether that worked: 45 s after the start which of the Wi-Fi programs and stand-ins run and how the newest
crashes ended ('Surface wifi p2p:'); a minute later the services that ended, counted ('Surface respawn:'), launchd's state of the
peer-to-peer service and what launchd and its helper said about it ('Surface wifi why:'), what airportd, WiFiAgent and wifid said
about scans, power, joining or a failure ('Surface wifi log:'), and where airportd's threads stand, from the system's
/usr/bin/sample over two seconds ('Surface wifi sample:', the call graph only, 120 lines at most: names of functions, no data of
the process).

In a boot whose arguments ask for the sound device (audio at 8), the same job then says what the system's audio service did with
this port's plug-in ('Surface sound log:'): the audio programs that run, what lies in the plug-in directory, and the audio
service's lines that name the plug-in, a driver or a failure (40 at most). The kernel's half is in the boot log already.

Round 87 adds, on what the owner saw in build e08db67:
 - The Wi-Fi page of System Settings took nine seconds to fill: its program ran from 277.1 s, and nothing reached the driver, nor did
   the system's own Wi-Fi diagnosis service start, before 285.8 s. When that program ("Wi-Fi") first appears, where its threads and
   then airportd's stand ('Surface settings sample:'), once in a start.
 - The machine took all the time allowed to go to sleep, as the system's power service waited for somebody who never answered: after
   each of the first three wakes, the lines of 'pmset -g log' about sleep, wake and whoever was slow ('Surface power log:').
 - No app has its picture in the list of apps, though the service that draws them runs. Its pictures are kept in a store, and one
   filled while the graphics did not work yet may stay without them (a guess, not yet shown here). So the store is thrown away once, as the reference project does for each
   build of its graphics driver (UniXNU's scripts/build-boot-runtime.py, restart_icon_services and clear_stale_icon_caches; the system
   makes it anew), before anybody logs in, and a note on the Data volume keeps it to once ('Surface icons:'). What the services that
   draw them say about failures follows with the rest, and again five minutes later.

It also removes the launchd agent of round 62 (GIGACAGE_ENABLED), which stays on the Data volume once written. No program of Apple's
is changed, taken apart or run by hand.

Output: <out>/Library/LaunchDaemons/org.surface.wifi-log.plist, the layout of tools/build-surface-gpu-addon-ci.py --extra.
"""
import plistlib
import sys
from pathlib import Path

PROGRAMS = 'process == "airportd" OR process == "WiFiAgent" OR process == "wifid" OR process == "wifip2pd"'
WORDS = 'scan|power|join|driver|avail|fail|error|denied|unable|time[d ]*out|location|country|locale|interface|disab|enabl|not |virtual|reject|p2p'
NOISE = 'BEGIN REQ|END REQ|Update skipped|Received state update|os_boot_mode_query'
MASK = ("/usr/bin/sed -E -e 's/([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}/<mac>/g' -e 's/([Ss][Ss][Ii][Dd])[^,;)]*/\\1 <name>/g' "
        "-e 's#/Users/[^/ ]*#/Users/<user>#g' "
        "-e 's/(([Nn]etwork|[Nn]ame)[A-Za-z]*[=:] ?)[^,;) ]*/\\1<name>/g' -e 's/([0-9]{1,3}[.]){3}[0-9]{1,3}/<ip>/g' | /usr/bin/cut -c1-240")
RESPAWN = ("/usr/bin/log show --last 4m --style compact --predicate 'process == \"launchd\"' 2>&1 | "
           "/usr/bin/grep -E 'exited|respawn|abnormal|Pushing' | /usr/bin/grep -v mdworker | "
           "/usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +launchd\\[[0-9a-fx:]+\\] //' -e 's/\\[[0-9]+\\]/[N]/g' -e 's/[0-9]+ seconds/N seconds/g' -e 's/ran for [0-9]+ms/ran for N ms/' | "
           "/usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | /usr/bin/head -n 20 | /usr/bin/cut -c1-220 | "
           "/usr/bin/sed 's/^/Surface respawn: /' > /dev/console; ")
P2P = ("{ /bin/ps -axo pid,etime,comm | /usr/bin/grep -E 'wifip2pd|airportd|wifid|WiFiAgent|absentd|wpa_supplicant' | /usr/bin/grep -v grep; "
       "/bin/ls -t /Library/Logs/DiagnosticReports 2>/dev/null | /usr/bin/head -n 6; "
       "for report in $(/bin/ls -t /Library/Logs/DiagnosticReports/*.ips 2>/dev/null | /usr/bin/head -n 2); do "
       "echo \"$report\"; /usr/bin/grep -o -E '\"(exception|termination|asi)\" *: *\\{[^}]*\\}' \"$report\" 2>/dev/null | /usr/bin/head -n 3; done; } | "
       "/usr/bin/cut -c1-300 | /usr/bin/sed 's/^/Surface wifi p2p: /' > /dev/console; ")
WHY = ("{ /bin/launchctl print system/com.apple.wifip2pd 2>&1 | /usr/bin/grep -E 'state =|pid =|runs =|last exit|program =' | /usr/bin/head -n 8; "
       "/usr/bin/log show --last 3m --info --style compact --predicate "
       "'(process == \"xpcproxy\" OR process == \"launchd\" OR process == \"unixnu-absentd\") AND (eventMessage CONTAINS \"wifip2pd\" OR eventMessage CONTAINS \"cryptexd\")' 2>&1 | "
       "/usr/bin/grep -v -E 'exited due to|service state|Pushing respawn|Successfully spawned|Timestamp' | "
       "/usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' -e 's/[0-9]+ seconds/N seconds/g' | "
       "/usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | /usr/bin/head -n 15; } | " + MASK +
       " | /usr/bin/sed 's/^/Surface wifi why: /' > /dev/console; ")
SAMPLE = ("; if [ -x /usr/bin/sample ]; then /usr/bin/sample airportd 2 -mayDie -file /private/tmp/surface-airportd.txt "
          "> /private/tmp/surface-airportd.err 2>&1; fi; "
          "if [ -s /private/tmp/surface-airportd.txt ]; then "
          "/usr/bin/awk '/^Call graph:/{on=1} /^Total number in stack/{on=0} on' /private/tmp/surface-airportd.txt | /usr/bin/head -n 120; "
          "else echo 'no sample:'; /usr/bin/head -n 3 /private/tmp/surface-airportd.err 2>&1; fi | "
          "/usr/bin/cut -c1-200 | /usr/bin/sed 's/^/Surface wifi sample: /' > /dev/console")
LATER = ("/usr/bin/log show --last 3m --info --style compact --predicate '" + PROGRAMS + "' 2>&1 | "
         "/usr/bin/grep -v -E '" + NOISE + "|_healthCheckTimerHandler' | /usr/bin/grep -E -i '" + WORDS + "' | /usr/bin/tail -n 150 | " + MASK +
         " | /usr/bin/sed 's/^/Surface wifi log: /' > /dev/console")
SOUND = ("; case \"$(/usr/sbin/sysctl -n kern.bootargs)\" in *audio:[89]*|*surface-audio=[89]*) "
         "{ /bin/ps -axo pid,etime,comm | /usr/bin/grep -E 'coreaudiod|Core-Audio-Driver|audiomxd' | /usr/bin/grep -v grep; "
         "/bin/ls /Library/Audio/Plug-Ins/HAL 2>&1 | /usr/bin/head -n 6; "
         "/usr/bin/log show --last 3m --info --style compact --predicate "
         "'process == \"coreaudiod\" OR process CONTAINS \"Core-Audio-Driver\" OR eventMessage CONTAINS \"ShengAudio\"' 2>&1 | "
         "/usr/bin/grep -E -i 'ShengAudio|plug-?in|driver|fail|error|denied|sandbox|not ' | /usr/bin/grep -v Timestamp | "
         "/usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' | /usr/bin/tail -n 40; } | " + MASK +
         " | /usr/bin/sed 's/^/Surface sound log: /' > /dev/console ;; esac")
ICONS_ANEW = (
    "note=/private/var/db/org.surface.icons-anew-1; if [ ! -e \"$note\" ]; then "
    "/bin/rm -rf /Library/Caches/com.apple.iconservices.store; "
    "for folder in /private/var/folders/*/*/C; do case \"$folder\" in /private/var/folders/zz/*) continue ;; esac; [ -L \"$folder\" ] && continue; "
    "/bin/rm -rf \"$folder/com.apple.iconservices\" \"$folder/com.apple.iconservices.store\"; done; "
    "/usr/bin/pkill -TERM -x iconservicesd; /usr/bin/pkill -TERM -x iconservicesagent; "
    "/usr/bin/touch \"$note\"; echo 'Surface icons: the store of app pictures was thrown away once, to be made anew' > /dev/console; fi; ")
ICONS = ("{ /bin/ps -axo pid,etime,rss,comm | /usr/bin/grep iconservices | /usr/bin/grep -v grep; "
         "/usr/bin/log show --last 5m --info --style compact --predicate "
         "'process BEGINSWITH \"iconservices\" OR subsystem == \"com.apple.iconservices\"' 2>&1 | "
         "/usr/bin/grep -E -i 'fail|error|unable|denied|not |nil|invalid|timed|exceed|placeholder|generic' | /usr/bin/grep -v Timestamp | "
         "/usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' -e 's/0x[0-9a-f]+/0xN/g' -e 's/[0-9A-F]{8}(-[0-9A-F]{4}){3}-[0-9A-F]{12}/<id>/g' | "
         "/usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | /usr/bin/head -n 30; } | " + MASK +
         " | /usr/bin/sed 's/^/Surface icons: /' > /dev/console")
GRAPH = "/usr/bin/awk '/^Call graph:/{on=1} /^Total number in stack/{on=0} on'"
# "-wait": one program that waits, rather than one started each second to look: every start of a program is a line in the boot log.
PAGE = ("/usr/bin/sample Wi-Fi 5 20 -wait -mayDie -file /private/tmp/surface-page-a.txt > /dev/null 2>&1; "
        "/usr/bin/sample airportd 3 20 -mayDie -file /private/tmp/surface-page-b.txt > /dev/null 2>&1; "
        "for part in a b; do " + GRAPH + " /private/tmp/surface-page-$part.txt 2>/dev/null | /usr/bin/head -n 150; done | "
        "/usr/bin/cut -c1-200 | /usr/bin/sed 's/^/Surface settings sample: /' > /dev/console; "
        "/bin/rm -f /private/tmp/surface-page-a.txt /private/tmp/surface-page-b.txt")
WAKES = ("wakes=0; round=0; woke=$(/usr/sbin/sysctl -n kern.waketime); "
         "while [ $round -lt 90 ] && [ $wakes -lt 3 ]; do round=$((round + 1)); /bin/sleep 20; "
         "now=$(/usr/sbin/sysctl -n kern.waketime); "
         "if [ \"$now\" != \"$woke\" ]; then woke=$now; wakes=$((wakes + 1)); "
         "/usr/bin/pmset -g log 2>&1 | /usr/bin/grep -E 'is slow|[Tt]imed ?out|Delays|Entering Sleep|DarkWake|Wake from|Wake reason' | /usr/bin/tail -n 25 | "
         "/usr/bin/tr -s ' \t' ' ' | " + MASK + " | /usr/bin/sed 's/^/Surface power log: /' > /dev/console; fi; done")
SCRIPT = (
    '/bin/rm -f /Library/LaunchAgents/org.surface.session.plist /Library/LaunchDaemons/org.surface.cell.apply.plist; '
    'case "$(/usr/sbin/sysctl -n kern.bootargs)" in *wifi:*|*surface-wifi=*) ;; *) exit 0 ;; esac; '
    + ICONS_ANEW + '( ' + PAGE + ' ) & ( ' + WAKES + ' ) & '
    '/bin/sleep 45; ' + P2P + '/bin/sleep 60; ' + RESPAWN + WHY + LATER + SAMPLE + SOUND + '; ' + ICONS + '; /bin/sleep 300; ' + ICONS + '; wait')


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: build-wifi-log.py <output directory>')
    folder = Path(sys.argv[1]) / 'Library/LaunchDaemons'
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'org.surface.wifi-log.plist').write_bytes(plistlib.dumps({
        'Label': 'org.surface.wifi-log', 'ProgramArguments': ['/bin/sh', '-c', SCRIPT], 'RunAtLoad': True, 'UserName': 'root',
        'ProcessType': 'Background'}))
    print('Wi-Fi log: which Wi-Fi programs run, the services that end, the Wi-Fi service\'s lines and where airportd stands go to the boot log in boots with Wi-Fi')


if __name__ == '__main__':
    main()
