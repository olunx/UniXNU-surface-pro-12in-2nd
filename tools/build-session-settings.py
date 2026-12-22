#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Settings of the login session that this port needs: one launchd agent in the Data volume's /Library/LaunchAgents.

GIGACAGE_ENABLED=0 for the session's processes. Safari's page process ends in WebKit's first step, Gigacage::ensureGigacage()
(the system's crash report, boot 37 of 2026-12-23): WebKit reserves address ranges of many GiB for its caged heaps, and this
port's processes have 512 GiB of address space with parts of it taken (patches/xnu/yoga-macos-4k-va.patch). WebKit's own
allocator reads this variable and goes without the cage when it says no (bmalloc Gigacage.cpp, shouldBeEnabled). Whether the
WebKit of this macOS still reads it, and whether a page process started by launchd gets the session's variables, is not
known (round 62, not on the device); patches/xnu/surface-vm-refusal.patch logs the refused reservation either way.
surface-gigacage=1 in the boot arguments leaves the variable unset. No program of Apple's is changed.

Output: <out>/Library/LaunchAgents/org.surface.session.plist, the layout of tools/build-surface-gpu-addon-ci.py --extra.
"""
import plistlib
import sys
from pathlib import Path

SCRIPT = ('case "$(/usr/sbin/sysctl -n kern.bootargs)" in *surface-gigacage=1*) exit 0 ;; esac; '
          '/bin/launchctl setenv GIGACAGE_ENABLED 0')


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: build-session-settings.py <output directory>')
    folder = Path(sys.argv[1]) / 'Library/LaunchAgents'
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'org.surface.session.plist').write_bytes(plistlib.dumps({
        'Label': 'org.surface.session', 'ProgramArguments': ['/bin/sh', '-c', SCRIPT], 'RunAtLoad': True,
        'LimitLoadToSessionType': 'Aqua', 'ProcessType': 'Background'}))
    print('Session settings: GIGACAGE_ENABLED=0 for the login session (surface-gigacage=1 leaves it out)')


if __name__ == '__main__':
    main()
