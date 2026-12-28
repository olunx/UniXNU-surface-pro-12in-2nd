#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the check of the GPU's drawing (package/gpu-check/main.m) for the add-on archive (tools/build-wifi-service.py has the layout).

    build-gpu-check.py OUTPUT_DIRECTORY

bin/surface-gpu-check             the program, signed ad hoc for 4 KiB pages
gpu-check/bin/WindowServer        the same program under the window server's name: the native Metal plug-in goes by the program's name
                                  for some of its choices, and those are the ones the garbled desktop was drawn with

The program is first run here, on the Mac that builds it: every check has to come out right on Apple's own GPU, otherwise it is the
check that is wrong and not the plug-in. tools/build-wifi-log.py's job runs it on the Surface in a start with the native plug-in
(key 3) and writes what it says to the log. Only a diagnosis: when it does not compile or does not pass, the build goes on without it.
"""
from pathlib import Path
import shutil
import subprocess
import sys

device, out = Path(__file__).resolve().parents[1], Path(sys.argv[1]).resolve()


def said(*command, limit=None):
    """Runs a command, shows what it said, and returns whether it succeeded."""
    try:
        done = subprocess.run([str(c) for c in command], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=limit)
    except (OSError, subprocess.TimeoutExpired) as error:
        print(f'{command[0]}: {error}')
        return False
    print(done.stdout, end='')
    return done.returncode == 0


def build():
    program = out / 'bin/surface-gpu-check'
    program.parent.mkdir(parents=True)
    if not said('xcrun', '--sdk', 'macosx', 'clang', '-target', 'arm64-apple-macos14.0', '-O2', '-fobjc-arc', '-Wall', '-Wextra',
                device / 'package/gpu-check/main.m', '-framework', 'Foundation', '-framework', 'Metal', '-framework', 'IOSurface',
                '-o', program) or not program.is_file():
        print('GPU check: the program did not compile')
        return False
    program.chmod(0o755)
    if not said(program, '-q', limit=120):
        print('GPU check: not every check came out right on this Mac (the lines above), so the checks themselves are not to be trusted')
        return False
    copy = out / 'gpu-check/bin/WindowServer'
    copy.parent.mkdir(parents=True)
    shutil.copyfile(program, copy)
    copy.chmod(0o755)
    for path, name in ((program, 'org.surface.gpu.check'), (copy, 'org.surface.gpu.check.server')):
        if not said('codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier', name, path) or not said('codesign', '--verify', '--strict', path):
            print('GPU check: the signature did not pass')
            return False
    return True


shutil.rmtree(out, ignore_errors=True)
out.mkdir(parents=True)
if build():
    print(f'GPU check: {out / "bin/surface-gpu-check"}')
else:
    shutil.rmtree(out)
    out.mkdir()
    print('WARNING: the check of the GPU\'s drawing is NOT in this bundle (the words above say why). Everything else is as before,\n'
          '         only the log of a start with key 3 says less. Tell Claude.')
