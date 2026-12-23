#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""What the system's own Wi-Fi service says, into this port's boot log: one launchd job in the Data volume's /Library/LaunchDaemons.

The driver's side of Wi-Fi is in the boot log; the system's side (airportd, WiFiAgent, wifid) is only in the system's log store on the
running machine, and the two have to be read together (boot 42 of 2026-12-23: the radio is up, airportd asks for no scan and switches
the radio off after three minutes, and nothing in the boot log says why). In a boot whose arguments switch Wi-Fi on, this job writes
the lines of those three programs that speak of scans, power, joining, the driver or a failure to the console, which the boot log
records (patches/xnu/surface-log-after-console-off.patch): twice, about 170 s and 350 s after the start, the last three minutes each
time, 200 lines at most. Addresses are replaced by <mac> and what follows the word ssid by <name>; the system's log already hides
private values. It also removes the launchd agent of round 62 (GIGACAGE_ENABLED), which stays on the Data volume once written.
No program of Apple's is changed.

Output: <out>/Library/LaunchDaemons/org.surface.wifi-log.plist, the layout of tools/build-surface-gpu-addon-ci.py --extra.
"""
import plistlib
import sys
from pathlib import Path

PROGRAMS = 'process == "airportd" OR process == "WiFiAgent" OR process == "wifid"'
WORDS = 'scan|power|join|driver|avail|fail|error|denied|unable|time[d ]*out|location|country|locale|interface|disab|enabl|not '
SCRIPT = (
    '/bin/rm -f /Library/LaunchAgents/org.surface.session.plist; '
    'case "$(/usr/sbin/sysctl -n kern.bootargs)" in *wifi:*|*surface-wifi=*) ;; *) exit 0 ;; esac; '
    'for wait in 150 180; do /bin/sleep $wait; '
    "/usr/bin/log show --last 3m --info --style compact --predicate '" + PROGRAMS + "' 2>&1 | "
    "/usr/bin/grep -E -i '" + WORDS + "' | "
    "/usr/bin/sed -E -e 's/([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}/<mac>/g' -e 's/([Ss][Ss][Ii][Dd])[^,;)]*/\\1 <name>/g' | "
    "/usr/bin/tail -n 200 | /usr/bin/cut -c1-240 | /usr/bin/sed 's/^/Surface wifi log: /' > /dev/console; "
    'done')


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: build-wifi-log.py <output directory>')
    folder = Path(sys.argv[1]) / 'Library/LaunchDaemons'
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'org.surface.wifi-log.plist').write_bytes(plistlib.dumps({
        'Label': 'org.surface.wifi-log', 'ProgramArguments': ['/bin/sh', '-c', SCRIPT], 'RunAtLoad': True, 'UserName': 'root',
        'ProcessType': 'Background'}))
    print('Wi-Fi log: the system service\'s lines go to the boot log in boots with Wi-Fi (twice, the last three minutes each)')


if __name__ == '__main__':
    main()
