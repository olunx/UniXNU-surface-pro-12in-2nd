#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""macOS's side of the speakers, into the bundle: UniXNU-sheng's audio server plug-in, unchanged, built on the owner's Mac.

The system's audio service lists a sound device when a plug-in in /Library/Audio/Plug-Ins/HAL presents one. UniXNU-sheng has such
a plug-in (hal/ShengAudioPlugIn.c): it opens the kernel service "ShengAudio", maps three pieces of shared memory (a control page
and the two rings), mixes what the system plays into the output ring a fixed lead ahead of the clock the control page gives, and
does volume and mute itself, in software. This port serves that service and that memory from package/yoga-usb/SurfaceAudio.cpp
(surface-audio=8) and plays the ring through the audio processor and the two amplifiers.

The plug-in is built by the reference project's own script (scripts/build-sheng-audio-hal.py, target arm64e-apple-macos27.0) and
signed for this machine's 4 KiB pages. Output: <out>/Library/Audio/Plug-Ins/HAL/ShengAudio.driver, the layout of
tools/build-surface-gpu-addon-ci.py --extra: the kernel writes Library/ files of the bundle to the Data volume's /Library, and the
plug-in's code hash joins the owner's trust cache with the bundle's other programs. If it cannot be built the directory stays
empty, the build goes on and macOS has no sound device, as before.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    if len(sys.argv) != 3:
        raise SystemExit('usage: build-sound-device.py <UniXNU-sheng checkout> <output directory>')
    builder = Path(sys.argv[1]) / 'scripts/build-sheng-audio-hal.py'
    out = Path(sys.argv[2])
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    with tempfile.TemporaryDirectory() as work:
        try:
            done = subprocess.run([sys.executable, str(builder), work, 'arm64e-apple-macos27.0'], text=True, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, env=dict(os.environ, UNIXNU_PAGE_SIZE='4096'))
            print(done.stdout, end='')
            built = Path(work) / 'ShengAudio.driver'
            program = built / 'Contents/MacOS/ShengAudio'
            ok = done.returncode == 0 and program.is_file() and program.stat().st_size > 0 and (built / 'Contents/Info.plist').is_file()
        except OSError as error:
            print(f'sound device: {error}')
            ok = False
        if not ok:
            print('WARNING: the sound device\'s plug-in was NOT built (the words above say why). The build goes on;\n'
                  '         macOS will show no sound device. Tell Claude.')
            return
        target = out / 'Library/Audio/Plug-Ins/HAL/ShengAudio.driver'
        shutil.copytree(built, target)
        (target / 'Contents/MacOS/ShengAudio').chmod(0o755)
        # The bundle's builder checks every program's signature and its 4 KiB pages and stops the whole build on a failure
        # (tools/build-yoga-gpu-addon-ci.py, verified_cdhash). The same check here, where a failure only leaves the plug-in out.
        try:
            program = target / 'Contents/MacOS/ShengAudio'
            verified = subprocess.run(['codesign', '--verify', '--strict', str(program)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            shown = subprocess.run(['codesign', '--display', '--verbose=4', str(program)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            signed = verified.returncode == 0 and shown.returncode == 0 and 'Page size=4096' in shown.stdout.splitlines()
            why = verified.stdout + ('' if signed or 'Page size=4096' in shown.stdout else 'not signed for 4 KiB pages\n')
        except OSError as error:
            signed, why = False, f'{error}\n'
        if not signed:
            print(why, end='')
            shutil.rmtree(out)
            out.mkdir()
            print('WARNING: the sound device\'s plug-in was built but its signature did not pass the check. The build goes on;\n'
                  '         macOS will show no sound device. Tell Claude.')
            return
    # The kernel takes names of 160 bytes at most below /Library.
    longest = max(len(p.relative_to(out).as_posix()) for p in out.rglob('*') if p.is_file())
    if longest > 150:
        raise SystemExit(f'sound device: a file name of {longest} bytes is too long for the bundle')
    print(f'Sound device plug-in: {target}')


if __name__ == '__main__':
    main()
