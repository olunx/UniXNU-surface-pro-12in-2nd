#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""A way to hand over this port's log lines from the running Surface, without taking the disk to the Mac: bin/surface-log.

The boot log on the T7 is read on the Mac (tools/make-surface-usb-disk.py --dump-log), which means unplugging the disk after every
round of tests. The drivers' lines also reach the system's own log store, and the system's /usr/bin/log can read them back while
macOS runs. This script, run in Terminal on the Surface as

    sh /private/var/ngpu/bin/surface-log          (or with a number of hours, 2 when none is given, 24 at most)

writes ~/Desktop/surface-log-<date>-<time>.txt.gz: the kernel's lines of the last hours that begin as this port's drivers' lines do
("Surface ...:", "Yoga ...:", "wifi-net:"), oldest first, with the same masks as the boot log's Wi-Fi sections (addresses become
<mac> and <ip>, what follows the word ssid and the value of anything called a name or a network becomes <name>), and before them
the boot arguments' switches and how long the system has been up. The file can then be given to Claude from the Surface's own
browser when it has a connection (5G).

It is not the whole boot log: lines written before the system's log service ran may be missing, the sections the log job writes to
the console alone ('Surface wifi ...', 'Surface sound log') are not in it, and neither is anything of a boot that ended in a reset
before the store was written. For those the disk still goes to the Mac. Not yet run on the device (round 79).

No program of Apple's is changed or taken apart; the script only runs the system's log, sysctl, uptime, date, grep, sed and gzip.

Output: <out>/bin/surface-log, the layout of tools/build-surface-gpu-addon-ci.py --extra (it goes to /private/var/ngpu/bin).
"""
import sys
from pathlib import Path

MASK = ("/usr/bin/sed -E -e 's/([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}/<mac>/g' -e 's/([Ss][Ss][Ii][Dd])[^,;)]*/\\1 <name>/g' "
        "-e 's/(([Nn]etwork|[Nn]ame)[A-Za-z]*[=:] ?)[^,;) ]*/\\1<name>/g' -e 's/([0-9]{1,3}[.]){3}[0-9]{1,3}/<ip>/g'")
SCRIPT = r'''#!/bin/sh
# Written by tools/build-log-export.py: this port's log lines of the last hours, to the desktop.
hours=${1:-2}
case "$hours" in ''|*[!0-9]*) echo "usage: sh $0 [hours, 1 to 24]"; exit 1 ;; esac
[ "$hours" -ge 1 ] && [ "$hours" -le 24 ] || { echo "usage: sh $0 [hours, 1 to 24]"; exit 1; }
out="$HOME/Desktop/surface-log-$(/bin/date +%Y%m%d-%H%M%S).txt"
echo "Reading the last $hours h of the system's log; this can take a minute or two ..."
{
    echo "surface-log: last $hours h, written $(/bin/date '+%Y-%m-%d %H:%M:%S')"
    echo "up: $(/usr/bin/uptime | /usr/bin/sed -E 's/^.* up +//; s/, +[0-9]+ users?.*$//')"
    echo "switches: $(/usr/sbin/sysctl -n kern.bootargs | /usr/bin/tr ' ' '\n' | /usr/bin/grep -E '^(surface-|platform-sleep)' | /usr/bin/tr '\n' ' ')"
    /usr/bin/log show --last "${hours}h" --style compact --predicate 'process == "kernel"' 2>&1 |
        /usr/bin/grep -E '(Surface|Yoga) [A-Za-z0-9 -]{1,24}:|wifi-net:' | @MASK@ | /usr/bin/cut -c1-400
} > "$out"
lines=$(/usr/bin/grep -c -E '(Surface|Yoga) |wifi-net:' "$out")
/usr/bin/gzip -f "$out"
if [ "$lines" -lt 5 ]; then
    echo "Only $lines lines of this port's drivers were found: the system's log does not hold them here."
    echo "Use the old way for this round (the disk to the Mac, --dump-log)."
else
    echo "$lines lines written to $out.gz"
    echo "Give that file to Claude (it is on the desktop)."
fi
'''.replace('@MASK@', MASK)


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: build-log-export.py <output directory>')
    folder = Path(sys.argv[1]) / 'bin'
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'surface-log').write_text(SCRIPT)
    (folder / 'surface-log').chmod(0o755)
    print('Log export for the running Surface: sh /private/var/ngpu/bin/surface-log writes this port\'s lines of the last hours to the desktop')


if __name__ == '__main__':
    main()
