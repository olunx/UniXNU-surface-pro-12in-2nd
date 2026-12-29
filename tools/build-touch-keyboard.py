#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the program that switches macOS's own Accessibility Keyboard, for use without the cover, and its job, for the add-on archive.

    build-touch-keyboard.py OUTPUT_DIRECTORY

bin/surface-osk                                  package/touch-keyboard/surface-osk.m: has the keyboard there at the login window and on the lock
                                                 screen while no other is, and on the desktop when "On-Screen Keyboard" is on in the
                                                 status app (kern.surface_osk)
Library/LaunchAgents/org.surface.osk.plist       starts it at the login window and on the desktop

From yzddmr6/onepluspad-2pro-macos (userland/osk, BSD-2-Clause-Patent), which runs the same macOS 27.3.1. Its other half, a keyboard of its
own as an input method, was in the builds until 8d4626a: macOS did not let it make its virtual keyboard, and the owner chose Apple's.
The right is in the program's own signature (com.apple.private.accessibility.visuals) and counts because the bundle's builder puts
its code hash into the owner's trust record, as with every program of the archive. No program of Apple's is changed.
Under test: surface-osk ends at once in every start but the one without a key. When it does not compile or its signature does not
pass, the build goes on without it and says so. SURFACE_OSK=0 leaves it out outright; a job of an earlier build stays on the
Data volume, so one marked Disabled is written then.
"""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

JOB_ID = 'org.surface.osk'
JOB = {
    'Label': JOB_ID, 'ProgramArguments': ['/private/var/ngpu/bin/surface-osk'], 'LimitLoadToSessionType': ['LoginWindow', 'Aqua'],
    'RunAtLoad': True, 'KeepAlive': {'SuccessfulExit': False}, 'ThrottleInterval': 10,
}

device, out = Path(__file__).resolve().parents[1], Path(sys.argv[1]).resolve()
source = device / 'package/touch-keyboard'
shutil.rmtree(out, ignore_errors=True)
(out / 'Library/LaunchAgents').mkdir(parents=True)


def said(*command):
    done = subprocess.run([str(c) for c in command], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(done.stdout, end='')
    return done.returncode == 0


def program(name, target, right):
    target.parent.mkdir(parents=True, exist_ok=True)
    if not said('xcrun', '--sdk', 'macosx', 'clang', '-target', 'arm64-apple-macos14.0', '-O2', '-fobjc-arc', '-fblocks', '-Wall', '-I', source,
                source / f'{name}.m', *(v for f in ('AppKit', 'CoreFoundation', 'CoreGraphics', 'Foundation', 'IOKit') for v in ('-framework', f)),
                '-o', target) or not target.is_file():
        print(f'On-screen keyboard: {name} did not compile')
        return False
    target.chmod(0o755)
    rights = out.parent / f'{out.name}-{name}.plist'
    rights.write_bytes(plistlib.dumps({right: True}))
    # The same check the bundle's builder makes (tools/build-yoga-gpu-addon-ci.py, verified_cdhash), here, where a failure costs the keyboard alone.
    passed = said('codesign', '--force', '--sign', '-', '--pagesize', '4096', '--entitlements', rights, target) and said('codesign', '--verify', '--strict', target)
    shown = subprocess.run(['codesign', '--display', '--verbose=4', '--entitlements', '-', '--xml', str(target)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    rights.unlink()
    if not passed or shown.returncode or 'Page size=4096' not in shown.stdout.splitlines() or right not in shown.stdout:
        print(shown.stdout, end='')
        print(f'On-screen keyboard: {name}: the signature did not pass, is not for 4 KiB pages, or lacks its right')
        return False
    return True


built = False
if os.environ.get('SURFACE_OSK', '1') == '0':
    print('On-screen keyboard: left out, as asked (SURFACE_OSK=0)')
else:
    try:
        built = program('surface-osk', out / 'bin/surface-osk', 'com.apple.private.accessibility.visuals')
    except Exception as error:                                      # whatever goes wrong here costs the keyboard and nothing else
        print(f'On-screen keyboard: {type(error).__name__}: {error}')
    if not built:
        print('WARNING: the on-screen keyboard was NOT built (the words above say why). The build goes on without it. Tell Claude.')
if not built:
    shutil.rmtree(out / 'bin', ignore_errors=True)
(out / 'Library/LaunchAgents' / f'{JOB_ID}.plist').write_bytes(plistlib.dumps(
    JOB if built else {'Label': JOB_ID, 'ProgramArguments': ['/usr/bin/true'], 'Disabled': True}))
if built:
    print(f'On-screen keyboard: {out / 'bin/surface-osk'}')
