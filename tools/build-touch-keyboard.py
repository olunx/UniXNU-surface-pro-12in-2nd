#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the on-screen keyboard for use without the cover, and its job, for the add-on archive.

    build-touch-keyboard.py OUTPUT_DIRECTORY

Library/Input Methods/SurfaceTouchKeyboard.app   package/touch-keyboard/TouchKeyboard.m: the keyboard on the desktop. macOS runs it as an
                                                 input method of the palette kind; it types as a virtual HID keyboard
bin/surface-osk                                  package/touch-keyboard/surface-osk.m: decides between that one and the system's own
                                                 Accessibility Keyboard (login window, lock screen), and has neither while a keyboard is there
Library/LaunchAgents/org.surface.osk.plist       starts the second at the login window and on the desktop

All from yzddmr6/onepluspad-2pro-macos (userland/osk, BSD-2-Clause-Patent), which runs the same macOS 27.3.1. The two rights are in the
programs' own signatures (com.apple.developer.hid.virtual.device; com.apple.private.accessibility.visuals) and count because the bundle's
builder puts their code hashes into the owner's trust record, as with every program of the archive. No program of Apple's is changed.
Under test: surface-osk ends at once in every start but the one without a key. When something does not compile or a signature does not
pass, the build goes on without the keyboard and says so. SURFACE_OSK=0 leaves it out outright; a job of an earlier build stays on the
Data volume, so one marked Disabled is written then.
"""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

IDENTIFIER, NAME, JOB_ID = 'org.surface.inputmethod.touchkeyboard', 'SurfaceTouchKeyboard', 'org.surface.osk'   # macOS wants .inputmethod. in the first
APP = f'Library/Input Methods/{NAME}.app'
TITLE = {'en': 'On-Screen Keyboard', 'zh-Hans': '\u5c4f\u5e55\u952e\u76d8'}
INFO = {
    'CFBundleDevelopmentRegion': 'en', 'CFBundleDisplayName': TITLE['en'], 'CFBundleExecutable': NAME, 'CFBundleIdentifier': IDENTIFIER,
    'CFBundleInfoDictionaryVersion': '6.0', 'CFBundleName': TITLE['en'], 'CFBundlePackageType': 'APPL', 'CFBundleShortVersionString': '1.0',
    'CFBundleVersion': '1', 'LSMinimumSystemVersion': '14.0', 'LSUIElement': True, 'InputMethodType': 'palette',
    'ComponentInvisibleInSystemUI': True, 'InputMethodConnectionName': f'{IDENTIFIER}_Connection',
    'InputMethodServerControllerClass': 'TouchKeyboardController', 'tsInputMethodCharacterRepertoireKey': ['Latn'],
}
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


def program(name, target, signed, right, *frameworks):
    target.parent.mkdir(parents=True, exist_ok=True)
    if not said('xcrun', '--sdk', 'macosx', 'clang', '-target', 'arm64-apple-macos14.0', '-O2', '-fobjc-arc', '-fblocks', '-Wall', '-I', source,
                f'-DTOUCH_KEYBOARD_ID="{IDENTIFIER}"', f'-DTOUCH_KEYBOARD_PRODUCT="{NAME}"', f'-DTOUCH_KEYBOARD_APP="/{APP}"', source / f'{name}.m',
                *(v for f in ('AppKit', 'Carbon', 'CoreFoundation', 'CoreGraphics', 'Foundation', 'IOKit', *frameworks) for v in ('-framework', f)),
                '-o', target) or not target.is_file():
        print(f'On-screen keyboard: {name} did not compile')
        return False
    target.chmod(0o755)
    rights = out.parent / f'{out.name}-{name}.plist'
    rights.write_bytes(plistlib.dumps({right: True}))
    # The same check the bundle's builder makes (tools/build-yoga-gpu-addon-ci.py, verified_cdhash), here, where a failure costs the keyboard alone.
    passed = said('codesign', '--force', '--sign', '-', '--pagesize', '4096', '--entitlements', rights, signed) and said('codesign', '--verify', '--strict', target)
    shown = subprocess.run(['codesign', '--display', '--verbose=4', '--entitlements', '-', '--xml', str(target)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    rights.unlink()
    if not passed or shown.returncode or 'Page size=4096' not in shown.stdout.splitlines() or right not in shown.stdout:
        print(shown.stdout, end='')
        print(f'On-screen keyboard: {name}: the signature did not pass, is not for 4 KiB pages, or lacks its right')
        return False
    return True


def build():
    app = out / APP
    for language, title in TITLE.items():
        strings = app / f'Contents/Resources/{language}.lproj/InfoPlist.strings'
        strings.parent.mkdir(parents=True)
        strings.write_bytes(plistlib.dumps({'CFBundleDisplayName': title, 'CFBundleName': title}))
    (app / 'Contents/Info.plist').write_bytes(plistlib.dumps(INFO))
    return (program('TouchKeyboard', app / 'Contents/MacOS' / NAME, app, 'com.apple.developer.hid.virtual.device', 'InputMethodKit', 'QuartzCore') and
            program('surface-osk', out / 'bin/surface-osk', out / 'bin/surface-osk', 'com.apple.private.accessibility.visuals'))


built = False
if os.environ.get('SURFACE_OSK', '1') == '0':
    print('On-screen keyboard: left out, as asked (SURFACE_OSK=0)')
else:
    try:
        built = build()
    except Exception as error:                                      # whatever goes wrong here costs the keyboard and nothing else
        print(f'On-screen keyboard: {type(error).__name__}: {error}')
    if not built:
        print('WARNING: the on-screen keyboard was NOT built (the words above say why). The build goes on without it. Tell Claude.')
if not built:
    shutil.rmtree(out / 'Library/Input Methods', ignore_errors=True)
    shutil.rmtree(out / 'bin', ignore_errors=True)
(out / 'Library/LaunchAgents' / f'{JOB_ID}.plist').write_bytes(plistlib.dumps(
    JOB if built else {'Label': JOB_ID, 'ProgramArguments': ['/usr/bin/true'], 'Disabled': True}))
if built:
    print(f'On-screen keyboard: {out / APP}')
