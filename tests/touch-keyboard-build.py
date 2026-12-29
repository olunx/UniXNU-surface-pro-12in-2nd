#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-touch-keyboard.py on a host with made-up compilers: what goes where, that a failure costs the keyboard alone, that a job of an
earlier build is switched off, and that it runs in the start under test only. The programs themselves are not compiled here."""
import os, plistlib, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]


def build(fails='', page='4096', env=None):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'bin').mkdir()
        (work / 'bin/xcrun').write_text(f'#!/bin/sh\nout=; for a in "$@"; do [ "$prev" = -o ] && out=$a; prev=$a; done\necho "$*" >> "{work}/calls"\n'
                                        f'case "$*" in *{fails or "nothing-of-this"}*) echo "error: made up"; exit 1;; esac\necho program > "$out"\n')
        (work / 'bin/codesign').write_text(f'#!/bin/sh\necho "$*" >> "{work}/calls"\ncase "$*" in *--display*) echo "Page size={page}" >&2; '
                                           'echo com.apple.private.accessibility.visuals;; esac\nexit 0\n')
        for name in ('xcrun', 'codesign'):
            (work / 'bin' / name).chmod(0o755)
        done = subprocess.run([sys.executable, str(root / 'tools/build-touch-keyboard.py'), str(work / 'out')], capture_output=True, text=True,
                              env=dict(os.environ, PATH=str(work / 'bin') + os.pathsep + os.environ['PATH'], **(env or {})))
        out = work / 'out'
        files = sorted(p.relative_to(out).as_posix() for p in out.rglob('*') if p.is_file())
        assert done.returncode == 0, done.stdout + done.stderr
        return done.stdout, files, plistlib.loads((out / 'Library/LaunchAgents/org.surface.osk.plist').read_bytes()), \
            (work / 'calls').read_text() if (work / 'calls').exists() else ''


said, files, job, calls = build()
assert files == ['Library/LaunchAgents/org.surface.osk.plist', 'bin/surface-osk'], files
assert job['ProgramArguments'] == ['/private/var/ngpu/bin/surface-osk'] and job['LimitLoadToSessionType'] == ['LoginWindow', 'Aqua'] and 'Disabled' not in job
assert 'WARNING' not in said and calls.count('--pagesize 4096') == 1
for case in (dict(fails='surface-osk.m'), dict(page='16384'), dict(env={'SURFACE_OSK': '0'})):
    said, files, job, calls = build(**case)
    assert files == ['Library/LaunchAgents/org.surface.osk.plist'] and job['Disabled'] is True and ('WARNING' in said) == ('env' not in case), case

program = (root / 'package/touch-keyboard/surface-osk.m').read_text()
assert '!strstr(line, "surface-entry=")' in program and '!underTest()) return 0;' in program
assert "f'surface-entry={identifier}'" in (root / 'tools/pack-stage1-esp.py').read_text()
assert 'OSDefineMetaClassAndStructors(SurfaceUsbHid, IOHIDDevice)' in (root / 'package/yoga-usb/SurfaceUsbInput.cpp').read_text() and '#define OUR_HID_CLASS "SurfaceUsbHid"' in program
control = (root / 'package/yoga-usb/surface_backlight_ctl.c').read_text()
assert 'surface_osk, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY' in control and '#define WISH "kern.surface_osk"' in program and '"surface-entry="' in control
local = (root / 'tools/build-local.sh').read_text()
assert 'build-touch-keyboard.py "$RUNNER_TEMP/touch-keyboard"' in local and '--extra "$RUNNER_TEMP/touch-keyboard"' in local
print('PASS: the on-screen keyboard: its files and jobs, left out when it cannot be built, the start under test only')
