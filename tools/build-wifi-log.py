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
 - No app has its picture in the list of apps, though the service that draws them runs: what the services that draw them say about
   failures, again five minutes later ('Surface icons:').

Round 88, on what the log of build 35cfc12 says:
 - The Wi-Fi page and its switch wait for airportd, which waits for the location service, which ends itself again and again. What this
   job does about that is said at LOCATION below ('Surface location:'); 'sudo launchctl enable system/com.apple.locationd' brings it back.
 - The pictures were drawn (thousands of jobs for the graphics unit) and yet not found by the programs. So: whether the store is there
   and whose it is ('Surface icons kept:'), where the one that draws stands
   ('Surface icons sample:'), and their own messages with the words the system hides otherwise (the setting for the two
   subsystems com.apple.iconservices and com.apple.renderbox only; names of apps can be among them, so the log stays private).

Round 89, on what the log of build 1a1971e says:
 - What ended the location service was this port's own clock (patches/xnu/surface-own-clock-name.patch has the reason). The service is
   switched on again where round 88's job left it out, its setting is not touched any more, and only when it still ends itself it is left out.
 - The pictures are drawn when they are asked for, and the store fills; there is no file called an index in it on this system, so the services are
   not started again any more. The list of programs keeps the stand-ins it was given first. The menu bar tool now asks for every
   program's picture after login (package/cell-menu/pictures.swift) and counts how many are the program's own ('Surface icons seen:'); then the
   program that shows the list is ended once, and the system starts it again when the list is opened: it asks the filled store.

Round 91, on what the owner saw in build 0cd59d3: the network with the login page is joined and has an address, and the system's assistant
does not open: the menu bar tool's note about the login page ('Surface login page:') and the assistant's own words ('Surface login log:', web addresses
left out); and a phone's hotspot that the menu bar lists and System Settings does not: what that page says ('Surface settings log:').

It also removes the launchd agent of round 62 (GIGACAGE_ENABLED), which stays on the Data volume once written. No program of Apple's
is changed, taken apart or run by hand.

2026-12-28, on build e534c46's start (boot 43, AirDrop under test with awdl=1): the peer-to-peer service ran, and neither side of an
AirDrop found the other. The service was started 19.3 s into the start, the Wi-Fi card answered at 23.2 s and this port's AirDrop
interface was up at 24.4 s; 102 s in, the service still turned airportd away 'because there is no Wi-Fi'. It looks once, at its own
start. Since 2026-12-31 the kernel keeps the service waiting for the card instead (SurfaceWifiStack.cpp), and this job, with
awdl=1 only, ends the service by a signal only when it was refused all the same (kern.surface_wifi_p2p is -1; the program is not
read or changed; asking launchd to start it anew was refused on the device, build aa133c7). 25 s after the card: whether Wi-Fi has
a network, the service's state and words, and airportd's lines about joining by itself ('Surface AirDrop:'). Ending it at a fixed
time made macOS join a network by itself in 9 starts of 14 (51 to 57 s in) and in 0 of 2 (27 s in); see AIRDROP below.
The service also kept the machine from sleeping for the 30 s the
system allows it (both sleeps of that start); whether that goes with the same refusal shows in the power service's lines.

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
STORE = '/Library/Caches/com.apple.iconservices.store'
PRIVATE = ("for part in com.apple.renderbox com.apple.iconservices; do "
           "/usr/bin/defaults write /Library/Preferences/Logging/Subsystems/$part DEFAULT-OPTIONS -dict Enable-Private-Data -bool true > /dev/null 2>&1; "
           "/usr/bin/log config --subsystem $part --mode private_data:on > /dev/null 2>&1; done; ")
KEPT = ("{ /bin/ls -ldn /Library/Caches " + STORE + " /private/var/folders/*/*/C/com.apple.iconservices* 2>&1; "
        "echo \"files in the store: $(/usr/bin/find " + STORE + " -type f 2>/dev/null | /usr/bin/wc -l)\"; "
        "/usr/bin/find " + STORE + " -type f 2>/dev/null | /usr/bin/sed -E 's#.*/##; s#.*[.]#.#; s#[0-9A-Fa-f-]{20,}#<id>#' | /usr/bin/sort | /usr/bin/uniq -c | /usr/bin/head -n 6; } | "
        "/usr/bin/sed -E -e 's#/folders/[^/]+/[^/]+#/folders/<id>#' -e 's/^/Surface icons kept: /' > /dev/console; ")
# The counts of the menu bar tool; when it is done, the program that shows the list of programs (its name differs between versions) ends
# once. Without the tool's note nothing is ended.
SEEN = ("round=0; note=/private/tmp/surface-pictures.txt; while [ $round -lt 40 ]; do round=$((round + 1)); /bin/sleep 15; "
        "if [ -f $note ] && [ ! -L $note ] && /usr/bin/grep -q '^done' $note; then "
        "/usr/bin/head -n 5 $note | /usr/bin/cut -c1-160 | /usr/bin/sed 's/^/Surface icons seen: /' > /dev/console; "
        "for name in 'Siri AI' Spotlight Apps; do /usr/bin/pkill -x \"$name\" && echo \"Surface icons seen: $name is started again\" > /dev/console; done; break; fi; done")
DRAWS = ("/usr/bin/sample iconservicesagent 3 20 -mayDie -file /private/tmp/surface-icons.txt > /dev/null 2>&1; "
         "/usr/bin/awk '/^Call graph:/{on=1} /^Total number in stack/{on=0} on' /private/tmp/surface-icons.txt 2>/dev/null | /usr/bin/head -n 160 | "
         "/usr/bin/cut -c1-200 | /usr/bin/sed 's/^/Surface icons sample: /' > /dev/console; /bin/rm -f /private/tmp/surface-icons.txt; ")
# The location service: it ended itself a second after each start, and whoever asks it a question waits for its next start: the Wi-Fi page for ten
# seconds, its switch longer. It is switched on again here; if it still ends, its words about why, and it is left out, so that questions are refused at
# once instead of waiting. 'sudo launchctl enable system/com.apple.locationd' brings it back.
RUNS = "$(/bin/launchctl print system/com.apple.locationd 2>/dev/null | /usr/bin/awk '$1 == \"runs\" {print $3; exit}')"
LOCATION = (
    "say() { echo \"Surface location: $1\" > /dev/console; }; "
    "/bin/launchctl enable system/com.apple.locationd > /dev/null 2>&1; "
    "/bin/launchctl print system/com.apple.locationd > /dev/null 2>&1 || { /bin/launchctl bootstrap system /System/Library/LaunchDaemons/com.apple.locationd.plist > /dev/null 2>&1; say 'was left out, is back'; }; "
    "/bin/sleep 30; runs=" + RUNS + "; say \"started ${runs:-0} times\"; if [ \"${runs:-0}\" -ge 4 ]; then "
    "/usr/bin/log show --last 1m --info --style compact --predicate 'process == \"locationd\"' 2>&1 | "
    "/usr/bin/grep -E -i 'terminating|exception|assert|reason|TMS|time ?source|CoreTime' | /usr/bin/grep -v Timestamp | /usr/bin/head -n 12 | " + MASK +
    " | /usr/bin/sed 's/^/Surface location: /' > /dev/console; "
    "/bin/launchctl disable system/com.apple.locationd; /bin/launchctl bootout system/com.apple.locationd > /dev/null 2>&1; "
    "say 'still ends itself: left out until the next start'; fi")
# A place: the owner, build dba8f56 (2026-12-26): Location Services can be switched on, and Apple's Maps finds no place. The location service runs
# and does not end; its own words are only in the system's log store. So while Maps runs they are fetched, twice at most: the lines that speak
# of Wi-Fi, a scan, a request or a failure. No place and no access point goes into the boot log: numbers with four or more decimals become
# <n>, addresses <mac>, names <name>, as everywhere here; the system's log hides private values by itself.
# Build 7d0087c on the device: the first 60 matching lines were nearly all the service's activity markers (who asked whether location is
# allowed), which say nothing about why no place is found. Build 7e8f5b8: with the markers left out, nothing remained: at the level the log
# keeps, the service writes no message at all while Maps asks. Its messages are of the level that is only seen while it is listened to. So:
# while Maps runs, the service is listened to for 50 seconds at that level, and its lines are given each kind once with how often it came,
# the 70 most frequent kinds; numbers with a fraction and numbers of four digits or more are replaced (a count such as "0 known" is what
# is looked for), as are addresses and names, so no place or identifier can be in a line. Before that, whether the
# service is switched on as its own settings file has it.
GROUP = (" | /usr/bin/sed -E 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +locationd\\[[0-9a-fx:]+\\] //' | " + MASK +
         " | /usr/bin/sed -E -e 's/0x[0-9A-Fa-f]+/<n>/g' -e 's/-?[0-9]+[.][0-9]+/<n>/g' -e 's/[0-9]{4,}/<n>/g' | /usr/bin/cut -c1-200 | /usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | "
         "/usr/bin/head -n 70 | /usr/bin/sed 's/^/Surface place: /' > /dev/console; ")
# Build acb139a: listening found 0 lines twice, with the service switched on (its settings file says 1), and the job could not tell an
# empty listening from one that failed. Third form, each part saying how much it saw: (a) all the service has written since the start,
# markers too, by kind; (b) what Maps itself wrote about location in the last two minutes, by kind; (c) whether Maps is in the service's
# list of clients and what is noted for it (key names and small numbers only); (d) the listening again, with the number of lines of any
# kind it brought, so that "the listening saw nothing" and "the listening did not work" can be told apart.
PLACE = ("seen=0; round=0; while [ $round -lt 90 ] && [ $seen -lt 2 ]; do round=$((round + 1)); /bin/sleep 20; "
         "if /usr/bin/pgrep -x Maps > /dev/null 2>&1; then seen=$((seen + 1)); "
         "/usr/bin/log stream --level debug --style compact --predicate 'process == \"locationd\"' > /private/tmp/surface-place.txt 2>&1 & listener=$!; "
         "/bin/sleep 50; kill $listener 2>/dev/null; "
         "echo \"Surface place: Maps runs; location switched on: $(/usr/bin/defaults read /var/db/locationd/Library/Preferences/ByHost/com.apple.locationd LocationServicesEnabled 2>&1 | /usr/bin/tail -n 1 | /usr/bin/cut -c1-60); "
         "listening for 50 s brought $(/usr/bin/grep -c '' /private/tmp/surface-place.txt) lines, $(/usr/bin/grep -c 'locationd\\[' /private/tmp/surface-place.txt) of the service\" > /dev/console; "
         "/usr/bin/grep 'locationd\\[' /private/tmp/surface-place.txt" + GROUP +
         "/usr/bin/log show --last boot --info --debug --style compact --predicate 'process == \"locationd\"' > /private/tmp/surface-place.txt 2>&1; "
         "echo \"Surface place: since the start the service wrote $(/usr/bin/grep -c 'locationd\\[' /private/tmp/surface-place.txt) lines\" > /dev/console; "
         "/usr/bin/grep 'locationd\\[' /private/tmp/surface-place.txt" + GROUP +
         "/usr/bin/log show --last 2m --info --debug --style compact --predicate 'process == \"Maps\" AND (eventMessage CONTAINS[c] \"location\" OR subsystem CONTAINS[c] \"location\")' > /private/tmp/surface-place.txt 2>&1; "
         "echo \"Surface place: Maps wrote $(/usr/bin/grep -c 'Maps\\[' /private/tmp/surface-place.txt) lines about location in two minutes\" > /dev/console; "
         "/usr/bin/grep 'Maps\\[' /private/tmp/surface-place.txt | /usr/bin/sed -E 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +Maps\\[[0-9a-fx:]+\\] /Maps: /'" + GROUP.replace("/usr/bin/head -n 70", "/usr/bin/head -n 25") +
         "/usr/bin/defaults read /var/db/locationd/clients 2>&1 | /usr/bin/grep -i -A 14 'com.apple.Maps.*= *{' | "
         "/usr/bin/grep -E '= -?[0-9]{1,3};$|Maps|rror|does not exist' | /usr/bin/cut -c1-120 | /usr/bin/head -n 16 | /usr/bin/sed 's/^/Surface place: client: /' > /dev/console; "
         "/bin/rm -f /private/tmp/surface-place.txt; /bin/sleep 120; fi; done")
# Who the machine says it is, for signing in to an Apple account (asked for by the owner, 2026-12-26), without any of it: how long the serial number
# and the two values a Mac's messages service asks for are and how many different characters each has (a made-up one shows as few), whether the
# kernel says it is a virtual machine, and the model. Then, every 61 s for ten minutes, how much of a core the window server takes and whether the
# setting enableWSAA of com.apple.CoreDisplay is set (Dippy1234/blade-native27 found the window server's load halved with it off at a scaled size;
# 'sudo defaults write /Library/Preferences/com.apple.CoreDisplay enableWSAA -bool false' and a restart try it here, 'defaults delete' undoes it).
SHAPE = "$(printf %s \"$v\" | /usr/bin/wc -c | /usr/bin/tr -d ' ') characters, $(printf %s \"$v\" | /usr/bin/fold -w 1 | /usr/bin/sort -u | /usr/bin/wc -l | /usr/bin/tr -d ' ') different"
# Who wakes the cores: twice in a start, the fourteen programs with the most wake-ups of an idle core in ten seconds (their names, share
# of a core and count; the kernel's own threads are one line, kernel_task).
LOAD = ("/bin/sleep 61; tree=$(/usr/sbin/ioreg -rd1 -c IOPlatformExpertDevice 2>/dev/null); "
        "v=$(echo \"$tree\" | /usr/bin/awk -F'\"' '$2 == \"IOPlatformSerialNumber\" {print $4; exit}'); serial=\"" + SHAPE + "\"; "
        "v=$(echo \"$tree\" | /usr/bin/awk -F'\"' '$2 == \"IOPlatformUUID\" {print $4; exit}'); uuid=\"" + SHAPE + "\"; "
        "v=$(/usr/sbin/nvram 4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB 2>/dev/null | /usr/bin/cut -f2); mlb=\"" + SHAPE + "\"; "
        "v=$(/usr/sbin/nvram 4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:ROM 2>/dev/null | /usr/bin/cut -f2); rom=\"" + SHAPE + "\"; v=; "
        "echo \"Surface identity: serial number $serial; hardware UUID $uuid; MLB $mlb; ROM $rom; virtual machine $(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null); "
        "model $(/usr/sbin/sysctl -n hw.model 2>/dev/null), $(/usr/sbin/sysctl -n hw.targettype 2>/dev/null); "
        # Build 9acee5b, boot 41: the kernel put the board number into NVRAM (it said so) and this read it as empty: what the tool says, without a value.
        "asking NVRAM for the board number says: $(/usr/sbin/nvram 4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB 2>&1 | /usr/bin/cut -f1 | /usr/bin/cut -c1-90)\" > /dev/console; "
        "round=0; while [ $round -lt 45 ]; do round=$((round + 1)); "
        "if [ $round -eq 2 ] || [ $round -eq 6 ]; then /usr/bin/top -l 2 -s 10 -c d -n 14 -o idlew -stats command,cpu,idlew 2>/dev/null | "
        "/usr/bin/awk '/^COMMAND/ {seen++; next} seen == 2 && NF {print}' | /usr/bin/cut -c1-70 | /usr/bin/sed 's/^/Surface wakeups (10 s): /' > /dev/console; fi; "
        "echo \"Surface load: window server $(/bin/ps -axo %cpu,comm | /usr/bin/awk '/WindowServer$/ {print $1; exit}') % of a core; enableWSAA "
        "$(/usr/bin/defaults read /Library/Preferences/com.apple.CoreDisplay enableWSAA 2>/dev/null || echo not set); battery "
        "$(/usr/bin/pmset -g batt 2>/dev/null | /usr/bin/grep -o '[0-9]*%; [a-zA-Z ]*' | /usr/bin/head -n 1) at $(/bin/date -u +%H:%M:%S)\" > /dev/console; /bin/sleep 61; done")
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
        "/bin/rm -f /private/tmp/surface-page-a.txt /private/tmp/surface-page-b.txt; "
        # Round 91: a phone's hotspot is in the menu bar's list and not in this page's: what the page and airportd say of hotspots and of the list.
        "/bin/sleep 40; /usr/bin/log show --last 90s --info --style compact --predicate "
        "'process == \"Wi-Fi\" OR ((process == \"airportd\" OR process == \"ControlCenter\" OR process == \"sharingd\") AND (eventMessage CONTAINS[c] \"hotspot\" OR eventMessage CONTAINS[c] \"tether\"))' 2>&1 | "
        "/usr/bin/grep -v -E 'Timestamp|iconservices|SkyLight|AppKit' | /usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' -e 's/0x[0-9a-f]+/0xN/g' | "
        "/usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | /usr/bin/head -n 90 | " + MASK + " | /usr/bin/sed 's/^/Surface settings log: /' > /dev/console")
# Round 91: the menu bar tool notes each new Wi-Fi connection and what answered there (package/cell-menu/portal.swift). A minute or so after a new note:
# the note, and what the system's own login assistant said in that time (six times at most).
PORTAL = ("if [ $portals -lt 6 ] && [ -f $note ] && [ ! -L $note ]; then size=$(/usr/bin/wc -l < $note); if [ \"$size\" != \"$had\" ]; then "
          "if [ \"$size\" = \"$seen\" ]; then had=$size; portals=$((portals + 1)); /usr/bin/tail -n 8 $note | /usr/bin/cut -c1-160 | /usr/bin/sed 's/^/Surface login page: /' > /dev/console; "
          "/usr/bin/log show --last 3m --info --style compact --predicate "
          "'process == \"captiveagent\" OR process CONTAINS \"Captive\" OR ((process == \"configd\" OR process == \"airportd\" OR process == \"symptomsd\") AND eventMessage CONTAINS[c] \"captive\")' 2>&1 | "
          "/usr/bin/grep -v Timestamp | /usr/bin/sed -E -e 's/^[0-9-]+ //' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' -e 's#(https?)://[^ ,;)]*#\\1://<page>#g' | /usr/bin/tail -n 70 | " + MASK +
          " | /usr/bin/sed 's/^/Surface login log: /' > /dev/console; else seen=$size; fi; fi; fi; ")
WAKES = ("wakes=0; round=0; woke=$(/usr/sbin/sysctl -n kern.waketime); portals=0; had=; seen=; note=/private/tmp/surface-portal.txt; "
         "while [ $round -lt 90 ]; do round=$((round + 1)); /bin/sleep 20; " + PORTAL +
         "now=$(/usr/sbin/sysctl -n kern.waketime); "
         "if [ $wakes -lt 3 ] && [ \"$now\" != \"$woke\" ]; then woke=$now; wakes=$((wakes + 1)); "
         "/usr/bin/pmset -g log 2>&1 | /usr/bin/grep -E 'is slow|[Tt]imed ?out|Delays|Entering Sleep|DarkWake|Wake from|Wake reason' | /usr/bin/tail -n 25 | "
         "/usr/bin/tr -s ' \t' ' ' | " + MASK + " | /usr/bin/sed 's/^/Surface power log: /' > /dev/console; fi; done")
# The look (the entry with perf:4) wants the machine left alone for four and a half minutes, and a machine left alone on battery goes to
# sleep: boots 30 and 33 of 2026-12-27 slept by themselves ("Idle Sleep") 213 s and 157 s after the start, for 274 s and 424 s, until the
# owner came back, so the readings after the first or second never came (the log's clock does not count the sleep, which looked like an
# early shutdown and was reported as one, wrongly). For that entry only the system's own caffeinate holds off the display's and the
# system's idle sleep for five minutes from the job's start, which covers the look (it ends 260 s after the kernel's start).
AWAKE = ('case "$(/usr/sbin/sysctl -n kern.bootargs)" in *perf:4*) /usr/bin/caffeinate -d -i -t 300 > /dev/null 2>&1 & '
         'echo "Surface look: idle sleep held off for 300 s" > /dev/console ;; esac; ')
# A program that uses the camera and ends by itself (build 9acee5b, boot 40: Photo Booth aborted three seconds after each start, and the boot
# log has no word of why): from its crash report the kind of end and the first names of the stack, once a report, three reports at most.
# Names of functions only; no report is copied.
# 2026-12-28 (build e534c46, boot 43: Photo Booth ended in an exception out of -[NSString hasSuffix:], and the report's stack has no
# name of Photo Booth's own): the exception's own sentence from the system's log, which says what was wrong with the argument.
# 2026-12-28 (build 8367275, boot 45): the line that came was the log tool's own (it writes its arguments to the log, and they hold
# the words looked for), so the tool's lines are left out. And since the exception's sentence says no more than the stack does (a nil
# argument), the program's own last lines before its end come too, twelve at most ('its own words:'): what it was doing with the
# cameras, the microphone or the screen when it ended is only there.
# 2026-12-28 (build bbe8316, boot 46): the last lines were all of the stack as AppKit prints it, and of that the system's own part. So the
# system libraries' lines are left out here, and from the report comes the way the exception took with the places that have no
# name too ('way:', image number + place; the program's own functions are among those), and the first images' names in their order.
# This reads the report macOS wrote; no program is taken apart.
WAY = ("/usr/bin/grep '\"lastExceptionBacktrace\"' \"$report\" 2>/dev/null | /usr/bin/head -n 1 | /usr/bin/grep -o -E '[{][^}]*[}]' | /usr/bin/head -n 9 | "
       "/usr/bin/sed -E -e 's/.*\"imageOffset\" *: *([0-9]+).*\"symbol\" *: *\"([^\"]*)\".*\"imageIndex\" *: *([0-9]+).*/\\3+\\1 \\2/' "
       "-e 's/.*\"imageOffset\" *: *([0-9]+).*\"imageIndex\" *: *([0-9]+).*/\\2+\\1/' | /usr/bin/tr '\\n' ';' | /usr/bin/cut -c1-400 | /usr/bin/sed -E -e 's/^/Surface crash: way: /' > /dev/console; echo > /dev/console; "
       "/usr/bin/sed -n '/\"usedImages\"/,$p' \"$report\" 2>/dev/null | /usr/bin/grep -o -E '\"name\" *: *\"[^\"]*\"' | /usr/bin/head -n 14 | /usr/bin/sed -E 's/\"name\" *: *//' | /usr/bin/tr '\\n' ' ' | "
       "/usr/bin/cut -c1-400 | /usr/bin/sed 's/^/Surface crash: images from 0: /' > /dev/console; echo > /dev/console; ")
REASON = ("/usr/bin/log show --last 2m --style compact --predicate 'eventMessage CONTAINS \"uncaught exception\"' 2>&1 | /usr/bin/grep 'uncaught exception' | "
          "/usr/bin/grep -v 'log run noninteractively' | "
          "/usr/bin/tail -n 1 | /usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' | " + MASK +
          " | /usr/bin/sed 's/^/Surface crash: /' > /dev/console; "
          "who=\"$(echo \"$report\" | /usr/bin/sed -E -e 's#.*/##' -e 's/-[0-9-]+[.]ips$//' | /usr/bin/tr -d '\"')\"; "
          "/usr/bin/log show --last 3m --info --style compact --predicate \"process == \\\"$who\\\"\" 2>/dev/null | /usr/bin/grep -E '^[0-9]{4}-' | "
          "/usr/bin/grep -v 'uncaught exception' | /usr/bin/grep -v -E '\\] [0-9]+ +(HIToolbox|AppKit|dyld|Foundation|CoreFoundation|libobjc[.]A[.]dylib|libdispatch[.]dylib) +0x' | /usr/bin/tail -n 16 | /usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' | " + MASK +
          " | /usr/bin/sed 's/^/Surface crash: its own words: /' > /dev/console; ")
# Build aa133c7 on the device (boot 44) showed two things. This part took the report of the start before for a new one, 48 s in, and
# had the cameras described the second way from then on; and Photo Booth ended by itself twice more with them described so. So the
# way of describing them is not what ends it, nothing is switched here any more (kern.surface_camera_way stays, by hand), and only
# reports written since this start count (a report's time against the kernel's own time of its start). With a report, how many
# cameras macOS lists goes to the log too.
LISTED = ("echo \"Surface crash: cameras macOS lists now: $(/usr/sbin/system_profiler SPCameraDataType 2>/dev/null | /usr/bin/grep -c 'Model ID')\" > /dev/console; ")
CRASH = ("list=/private/tmp/surface-crash.txt; /bin/rm -f $list; began=$(/usr/sbin/sysctl -n kern.boottime | /usr/bin/sed -E 's/^[^0-9]*sec = ([0-9]+).*/\\1/'); round=0; while [ $round -lt 40 ]; do round=$((round + 1)); /bin/sleep 23; "
         "/bin/ls -t /Users/*/Library/Logs/DiagnosticReports/*.ips 2>/dev/null | /usr/bin/grep -E -i 'Photo.Booth|QuickTime|FaceTime|SurfaceCamera|cmio' | /usr/bin/head -n 2 | "
         "while IFS= read -r report; do "
         "if [ \"$(/usr/bin/stat -f %m \"$report\" 2>/dev/null || echo 0)\" -lt \"${began:-0}\" ]; then continue; fi; "
         "if [ -f $list ] && { /usr/bin/grep -q -x -F \"$report\" $list || [ $(/usr/bin/wc -l < $list) -ge 3 ]; }; then continue; fi; echo \"$report\" >> $list; "
         "{ echo \"$report\" | /usr/bin/sed -E -e 's#.*/##' -e 's/-[0-9-]+[.]ips$//'; "
         "/usr/bin/grep -o -E '\"(exception|termination|asi)\" *: *\\{[^}]*\\}' \"$report\" 2>/dev/null | /usr/bin/head -n 3; "
         "/usr/bin/grep -o -E '\"symbol\" *: *\"[^\"]*\"' \"$report\" 2>/dev/null | /usr/bin/head -n 14 | /usr/bin/sed -E 's/\"symbol\" *: *//' | /usr/bin/tr '\\n' ' '; echo; } | "
         "/usr/bin/cut -c1-300 | /usr/bin/sed 's/^/Surface crash: /' > /dev/console; " + WAY + REASON + LISTED + "done; done")
# A program that shows the cameras and gives an error leaves no report (QuickTime Player, boot 47: a recording stopped as it began, and what it said
# was in the system's log store alone). While one of the two runs, its errors, the video encoder's and the cameras' program's are fetched, and
# what this port's Metal plug-in says of kernels compiled while a program runs (patches/adreno-metal/0003): every 46 s, six times at most.
FILMS = ("round=0; said=0; while [ $round -lt 60 ] && [ $said -lt 6 ]; do round=$((round + 1)); /bin/sleep 46; "
         "if /usr/bin/pgrep -x 'QuickTime Player' > /dev/null 2>&1 || /usr/bin/pgrep -x 'Photo Booth' > /dev/null 2>&1; then said=$((said + 1)); "
         "/usr/bin/log show --last 46s --info --style compact --predicate "
         "'(process == \"QuickTime Player\" OR process == \"Photo Booth\" OR process == \"VTEncoderXPCService\" OR process == \"SurfaceCamera\") AND "
         "(messageType == 16 OR messageType == 17 OR eventMessage CONTAINS \"compiler-extra-args\" OR eventMessage CONTAINS \"function reflection\" OR eventMessage CONTAINS \"surface-pictures\") AND NOT subsystem == \"com.apple.iconservices\"' 2>/dev/null | "
         "/usr/bin/grep -E '^[0-9]{4}-' | /usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' | /usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | /usr/bin/head -n 22 | " + MASK +
         " | /usr/bin/sed 's/^/Surface films: /' > /dev/console; fi; done")
# The start with the other Metal plugin (surface-on=metal:1: menu entry 3 until 2026-12-29, the start without a key since; since 2026-12-31 the
# everyday entry draws with it too, and these looks and the checks below stay with the start without a key: an entry of the menu has surface-entry=). Boot 49 (build c67f21a) reached the desktop with a garbled picture, and nothing
# the plugin itself says was in the log: its lines are in the system's store alone (subsystem org.unixnu.nativemetal). Three looks, 40 s apart:
# the window server's lines and everybody's errors, numbers and addresses taken out, equal lines counted.
NATIVE = ('case "$(/usr/sbin/sysctl -n kern.bootargs)" in *surface-entry=*) ;; *metal:1*) round=0; while [ $round -lt 6 ]; do round=$((round + 1)); /bin/sleep 40; '
          "/usr/bin/log show --last 45s --info --style compact --predicate "
          "'subsystem == \"org.unixnu.nativemetal\" AND (process == \"WindowServer\" OR messageType == 16 OR messageType == 17)' 2>/dev/null | "
          "/usr/bin/grep -E '^[0-9]{4}-' | /usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' -e 's/0x[0-9a-f]{6,}/0xN/g' | "
          "/usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn | /usr/bin/head -n 60 | " + MASK +
          " | /usr/bin/cut -c1-300 | /usr/bin/sed 's/^/Surface native Metal: /' > /dev/console; done ;; esac")
# The same start: which kind of drawing goes wrong (tools/build-gpu-check.py puts the program there). First as any program draws, then
# under the window server's name, then again with one part of the plug-in switched off at a time: what a switch puts right is where the
# fault is. Only the checks that fail are written after the first round.
#   apart     surfaces shared with the CPU are not mapped coherent         flush   the full flushes between passes, no shortcuts
#   compiler  no stored shaders, no constants from the preamble, longest waits between instructions
#   copies    no copies by the 2D engine or the command processor; each command buffer waited for
# Build 9086de5 (boot 51): in the first round 16 draws that read what is under them came out as 12, twice; in all later rounds right. The first round
# alone had to compile its shaders. So what reads the target is tried more often, six times in one process: 'again' as it is; 'cold' everything,
# with nothing taken from the shader store; and cold with the wait before such a draw as it was then ('one-step') and with the other order rule
# for overlapping triangles ('overlap'). The two new checks say which of the 16 draws are missing.
# Build 8d4626a: 'again' 2 of 24 wrong, 'cold' 1 of 114, 'one-step' 6 of 24, 'overlap' 8 of 24, the same draws missing in the small target and in the
# large one; and once the pixels that were right had the shape of the full-screen triangle at a quarter of its size. So the triangles
# themselves were wrong: the constant part of the vertex position was not loaded yet. The plug-in now has the shaders set these constants
# themselves (NativeMetal, the preamble's immediates), as the A840 port does for its garbled menus. 'loaded' is the way until 8d4626a: it should
# go wrong and the others not.
CHECK_ROUNDS = (
    ('usual', '', '/private/var/ngpu/bin/surface-gpu-check', ''),
    ('server', '', '/private/var/ngpu/gpu-check/bin/WindowServer', '-q'),
    ('again', '', '/private/var/ngpu/bin/surface-gpu-check', '-q -n 6 fetch fetch-screen fetch-which fetch-which-screen'),
    ('cold', 'NATIVE_METAL_DISABLE_DISK_CACHE=1', '/private/var/ngpu/bin/surface-gpu-check', '-q -n 3'),
    ('one-step', 'NATIVE_METAL_DISABLE_DISK_CACHE=1 NATIVE_METAL_FB_FETCH_DRAIN=1', '/private/var/ngpu/bin/surface-gpu-check', '-q -n 6 fetch fetch-screen fetch-which fetch-which-screen'),
    ('loaded', 'NATIVE_METAL_DISABLE_DISK_CACHE=1 NATIVE_METAL_DISABLE_IMM_PREAMBLE=1', '/private/var/ngpu/bin/surface-gpu-check', '-q -n 6 fetch fetch-screen fetch-which fetch-which-screen'),
    ('apart', 'NM_V2_COHERENT_CLIENT_IOSURFACE=0', '/private/var/ngpu/bin/surface-gpu-check', '-q'),
    ('flush', 'NATIVE_METAL_DISABLE_FAST_SYNC=1 NATIVE_METAL_DISABLE_HAZARD_SP_FAST_SYNC=1 NATIVE_METAL_DISABLE_WFI_DEDUP=1', '/private/var/ngpu/bin/surface-gpu-check', '-q'),
    ('compiler', 'NATIVE_METAL_DISABLE_DISK_CACHE=1 NM_AIR_DISABLE_PREAMBLE_CONSTS=1 NM_AIR_DISABLE_ALIAS_RT=1 NM_AIR_FORCE_SAFE_DELAY=1 NATIVE_METAL_DISABLE_IMM_PREAMBLE=1',
     '/private/var/ngpu/bin/surface-gpu-check', '-q'),
    ('copies', 'NATIVE_METAL_DISABLE_CP_MEMCPY=1 NATIVE_METAL_DISABLE_A2D_COPY_BUF=1 NATIVE_METAL_SYNC_SUBMIT=1', '/private/var/ngpu/bin/surface-gpu-check', '-q'),
)
CHECKS = ('case "$(/usr/sbin/sysctl -n kern.bootargs)" in *surface-entry=*) ;; *metal:1*) if [ -x /private/var/ngpu/bin/surface-gpu-check ]; then /bin/sleep 45; '
          + ''.join("{ /usr/bin/env %s /usr/bin/perl -e 'alarm 40; exec @ARGV' %s %s 2>&1; said=$?; [ $said -gt 128 ] && echo \"ended by signal $((said - 128))\"; } | "
                    "/usr/bin/cut -c1-420 | /usr/bin/sed 's/^/Surface GPU check %s: /' > /dev/console; /bin/sleep 1; " % (words, program, how, name)
                    for name, words, program, how in CHECK_ROUNDS)
          + 'else echo "Surface GPU check: the program is not in this bundle" > /dev/console; fi ;; esac')
# AirDrop (awdl=1): the peer-to-peer service looks for Wi-Fi once, as it starts, and it starts before this port's radio is up (boot 43).
# Boot 44 (build aa133c7) has it exactly. The service's own words carry a time of the wireless framework's clock, which on this
# machine is the kernel log's plus 22.85 s (a line of airportd's with both times gives that): it tried to take the interface at
# 19.1 s of the kernel's clock, got "unsupported" from the interface's connection and "device not configured" from the ioctl it
# fell back to, and never tried again; this port's radio had the interface ready to answer at 24.6 s (WifiAwdl.cpp attaches then,
# once the card has its address; before that the reference board's interface refuses both, by design). So the order is the
# cause. What that build did about it did nothing: launchctl refused to start an Apple service anew (it said 150: not permitted
# while System Integrity Protection is on), and the service of the start stayed (runs = 1, the same pid).
# Then the service was ended by a signal 20 s after the interface was there, and launchd was to start it again when the next
# program asked, "which the Wi-Fi services do every few seconds". They do not. 2026-12-31, build fc58fa2, nineteen starts in the
# log: macOS's first scan, and with it joining a known network, came within 0.4 s of the new service's start in every one, and
# in five of them (boots 9, 13, 15, 18, 19) nothing asked for the service for 30 to 120 s after it was ended, so macOS joined no
# network until the owner opened the Wi-Fi menu. airportd asks for the service while it tries to join at the start (it was turned
# away 16 times in boot 44), and had given up by the time the service was ended, 51 to 57 s in. And the job did not wait for the
# card at all: the interface's name is there from 7.9 s, the card answers at 24.4 s; the 20 s and the log's own time made it 51 s.
# Build 166b8a6 waited for the card itself (kern.surface_wifi_up) and ended the service at once, 27 s in: nothing asked for it
# afterwards in either start, and macOS joined no network at all (2 starts of 2; the owner). What the logs of 21 starts say together:
# airportd's first join after a start (trigger "login", or the interface's own bring-up) asks the service a question and waits for
# the answer (a sample of airportd in boots 2 and 6 shows it there: copyActiveServiceUniqueIdentifiers), and the service, refused
# once, keeps every asker waiting 'for Wi-Fi to come up'. Ending the service helped only when airportd was waiting at that moment.
# So the refusal itself is taken away: the kernel keeps that one program waiting until the card has answered (SurfaceWifiStack.cpp,
# surface_wifi_wait_for_card; kern.surface_wifi_p2p tells), and the service is not ended any more. Only if it was refused all the
# same (the wait switched off, or no card in 45 s) is it ended as before. 25 s on: whether Wi-Fi has a network, the service's state
# and words, and what airportd said about joining by itself ('AUTO-JOIN:' lines, without names).
P2P_WORDS = 'Wi-Fi|WiFi |AWDL|awdl|[Dd]river|[Ii]nterface|[Bb]ind|[Bb]ound|[Rr]eject|[Uu]nable|[Ff]ail|[Ee]rror| not | no '       # the program's own name has wifi in it
P2P_SAID = ("/usr/bin/log show --last %s --info --debug --style compact --predicate 'process == \"wifip2pd\"' 2>&1 | "
            "/usr/bin/grep -E '" + P2P_WORDS + "' | /usr/bin/sed -E -e 's/^[0-9-]+ [0-9:.]+ +[A-Za-z]+ +//' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' | /usr/bin/head -n %d")
# 2026-12-29, build 9086de5 on the machine (boot 50), with the network left: the iPhone saw this machine, the six-figure code was shown and typed in, data
# came in on AirDrop's interface (160 frames in the 15 s the log covers), and the file never arrived. Nothing in the log said why: sharingd's and
# rapportd's words are in the system's store alone. Two things. The code is macOS 27's own way of recognising the other device, by way of
# rapportd and, for devices of one Apple Account, of a registration this machine cannot have; the OnePlus Pad 2 Pro port found that,
# switches it off (com.apple.Sharing PINPairingAirDrop, its image/project-links.sh, commit a039a536, BSD-2-Clause-Patent) and sends and
# receives without: the other device is shown, and the one that gets the file is asked. The same here, once, unless somebody has
# set it either way; 'sudo defaults write /Library/Preferences/com.apple.Sharing PINPairingAirDrop -bool true' and a restart bring
# the codes back. And while macOS shows an incoming file (AirDropUI runs) its programs' words about it are fetched, every 12 s.
CODES = ('codes=/Library/Preferences/com.apple.Sharing; if ! /usr/bin/defaults read $codes PINPairingAirDrop > /dev/null 2>&1; then '
         '/usr/bin/defaults write $codes PINPairingAirDrop -bool false; /usr/bin/pkill -x sharingd; echo "Surface AirDrop: codes switched off (nobody had set them)" > /dev/console; fi; '
         'echo "Surface AirDrop: codes: $(/usr/bin/defaults read $codes PINPairingAirDrop 2>&1 | /usr/bin/cut -c1-40)" > /dev/console; ')
TRANSFER = ('case "$(/usr/sbin/sysctl -n kern.bootargs)" in *awdl=1*) round=0; said=0; while [ $round -lt 400 ] && [ $said -lt 12 ]; do round=$((round + 1)); /bin/sleep 6; '
            'if /usr/bin/pgrep -x AirDropUI > /dev/null 2>&1; then said=$((said + 1)); /bin/sleep 6; '
            "/usr/bin/log show --last 14s --info --style compact --predicate "
            "'process == \"sharingd\" OR process == \"AirDropUI\" OR (process == \"rapportd\" AND messageType >= 16) OR (process == \"wifip2pd\" AND messageType >= 16)' 2>/dev/null | "
            "/usr/bin/grep -E '^[0-9]{4}-' | /usr/bin/grep -E -i 'airdrop|transfer|receiv|error|fail|cancel|timed? ?out|invalid|refus|reject|denied|tls|certificate|upload|disk|sandbox' | "
            "/usr/bin/sed -E -e 's/^[0-9-]+ [0-9]+:([0-9:]+)[.0-9]* +[A-Za-z]+ +/\\1 /' -e 's/\\[[0-9a-fx:]+\\]/[N]/g' | /usr/bin/tail -n 45 | " + MASK +
            " | /usr/bin/cut -c1-330 | /usr/bin/sed 's/^/Surface AirDrop file: /' > /dev/console; fi; done ;; esac")
# The on-screen keyboard (tools/build-touch-keyboard.py), in the one start it runs in: what its program says of the keyboards that are there
# and of what it switches, once every five minutes for the first half hour. No key that is typed is in these lines. And the numbers macOS keeps
# of its size (names with zoom, scale, size, frame, width or height in the preferences of its program and of Universal Access, the pointer's
# and the screen zoom's left out), to see whether a size chosen by hand is kept and where.
KEYS = ('case "$(/usr/sbin/sysctl -n kern.bootargs)" in *surface-entry=*) ;; *) for round in 1 2 3 4 5 6; do /bin/sleep 299; '
        "/usr/bin/log show --last 5m --info --style compact --predicate 'subsystem == \"org.surface.osk\"' 2>/dev/null | /usr/bin/grep -E '^[0-9]{4}-' | "
        "/usr/bin/sed -E 's/^[0-9-]+ [0-9]+:([0-9:]+)[.0-9]* +[A-Za-z]+ +/\\1 /' | /usr/bin/cut -c1-300 | /usr/bin/tail -n 25 | "
        "/usr/bin/sed 's/^/Surface keyboard on screen: /' > /dev/console; "
        'for file in /Users/*/Library/Preferences/com.apple.AssistiveControl*.plist /Users/*/Library/Preferences/ByHost/com.apple.AssistiveControl*.plist /Users/*/Library/Preferences/com.apple.universalaccess.plist; do [ -f "$file" ] && '
        "/usr/bin/defaults read \"$file\" 2>/dev/null | /usr/bin/grep -i -E '(zoom|scale|size|frame|width|height)[^=]*=' | /usr/bin/grep -v -i -E 'cursor|closeview|mouse|font|hover' | /usr/bin/cut -c1-160 | /usr/bin/head -n 12 | "
        "/usr/bin/sed 's/^ */Surface keyboard on screen: kept: /' > /dev/console; done; done ;; esac")
AUTOJOIN = ("/usr/bin/log show --last 1m --info --style compact --predicate 'process == \"airportd\"' 2>&1 | /usr/bin/grep 'AUTO-JOIN: ' | "
            "/usr/bin/grep -E 'triggered|aborted|STARTED|Scheduling|not allowed|Will run|deferr|[Ff]ail' | "
            "/usr/bin/sed -E -e 's/^[0-9-]+ [0-9]+:([0-9:.]+) +[A-Za-z]+ +airportd\\[[0-9a-fx:]+\\] \\[[^]]*\\] \\[corewifi\\] /\\1 /' "
            "-e 's/uuid=[0-9A-F]+, addedAt=[^,]*, params=//' -e 's/, preferredChannels=.*//' | /usr/bin/head -n 24")
AIRDROP = ('case "$(/usr/sbin/sysctl -n kern.bootargs)" in *awdl=1*) ' + CODES +
           'waits=0; while [ $waits -lt 240 ] && [ "$(/usr/sbin/sysctl -n kern.surface_wifi_up 2>/dev/null)" != 1 ]; do waits=$((waits + 1)); /bin/sleep 0.5; done; '
           'if [ "$(/usr/sbin/sysctl -n kern.surface_wifi_up 2>/dev/null)" = 1 ]; then '
           'was="$(/usr/bin/pgrep -x wifip2pd | /usr/bin/head -n 1)"; asked="$(/usr/sbin/sysctl -n kern.surface_wifi_p2p 2>/dev/null)"; '
           'if [ "$asked" = -1 ] && [ -n "$was" ]; then /usr/bin/pkill -9 -x wifip2pd; said="pkill says $?"; '
           'looks=0; now=""; while [ $looks -lt 60 ]; do now="$(/usr/bin/pgrep -x wifip2pd | /usr/bin/head -n 1)"; if [ -n "$now" ] && [ "$now" != "$was" ]; then break; fi; now=""; looks=$((looks + 1)); /bin/sleep 0.5; done; '
           'echo "Surface AirDrop: the card answered after $waits waits of half a second; the peer-to-peer service (process $was) had been refused before it and was ended ($said); '
           'the one after it is ${now:-not running 30 s on}, seen after $looks looks of half a second" > /dev/console; '
           'else echo "Surface AirDrop: the card answered after $waits waits of half a second; the peer-to-peer service (process ${was:-none}) is left as it is: '
           'it was not refused (kern.surface_wifi_p2p ${asked:-unknown}: 1 kept waiting for the card, 0 did not ask before it)" > /dev/console; fi; '
           '/bin/sleep 25; '
           "{ /sbin/ifconfig en0 2>/dev/null | /usr/bin/grep 'status:' | /usr/bin/sed 's/^[[:space:]]*/Wi-Fi 25 s after the card: /'; "
           "/bin/launchctl print system/com.apple.wifip2pd 2>&1 | /usr/bin/grep -E 'state =|pid =|runs =' | /usr/bin/head -n 4; "
           + P2P_SAID % ('1m', 20) + '; ' + AUTOJOIN + '; } | ' + MASK + " | /usr/bin/cut -c1-260 | /usr/bin/sed 's/^/Surface AirDrop: /' > /dev/console; "
           'else echo "Surface AirDrop: the card has not answered after two minutes: the peer-to-peer service is left as it started" > /dev/console; fi ;; esac')
SCRIPT = (
    '/bin/rm -f /Library/LaunchAgents/org.surface.session.plist /Library/LaunchDaemons/org.surface.cell.apply.plist; '
    + AWAKE +
    'case "$(/usr/sbin/sysctl -n kern.bootargs)" in *wifi:*|*surface-wifi=*) ;; *) exit 0 ;; esac; '
    # The panel's two colour profiles (tools/build-colour-profiles.py): whether the files are where macOS looks. In its list they go by the
    # names inside them, "sRGB" and "Enhanced", not by the files' names (the owner looked for the files' names and found none, build abe7fc0).
    'echo "Surface colour profiles: $(/bin/ls /Library/ColorSync/Profiles 2>&1 | /usr/bin/grep -c -i surface) of this panel\'s in /Library/ColorSync/Profiles" > /dev/console; '
    + PRIVATE + '( ' + LOCATION + ' ) & ( ' + PAGE + ' ) & ( ' + WAKES + ' ) & ( ' + SEEN + ' ) & ( ' + PLACE + ' ) & ( ' + LOAD + ' ) & ( ' + CRASH + ' ) & ( ' + FILMS + ' ) & ( ' + AIRDROP + ' ) & ( ' + TRANSFER + ' ) & ( ' + KEYS + ' ) & ( ' + NATIVE + ' ) & ( ' + CHECKS + ' ) & '
    '/bin/sleep 45; ' + P2P + KEPT + '/bin/sleep 60; ' + RESPAWN + WHY + LATER + SAMPLE + SOUND + '; ' + DRAWS + ICONS + '; ' + KEPT + '/bin/sleep 300; ' + ICONS + '; ' + KEPT + 'wait')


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
