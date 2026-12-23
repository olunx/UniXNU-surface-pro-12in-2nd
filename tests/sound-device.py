#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-sound-device.py with made-up reference checkouts: a builder that makes the plug-in's bundle (the tool passes the
macOS target and 4 KiB pages, and lays the bundle out for /Library/Audio/Plug-Ins/HAL with its program executable); one that fails
and one that makes nothing (a warning, an empty directory, no error: the build goes on); a plug-in whose signature fails the check
the bundle's builder makes, or is for other pages, is left out the same way. What an earlier build left is removed."""
import os, stat, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
GOOD = '''import os, sys
from pathlib import Path
assert sys.argv[2] == 'arm64e-apple-macos27.0' and os.environ['UNIXNU_PAGE_SIZE'] == '4096'
bundle = Path(sys.argv[1]) / 'ShengAudio.driver/Contents'
(bundle / 'MacOS').mkdir(parents=True); (bundle / '_CodeSignature').mkdir()
(bundle / 'MacOS/ShengAudio').write_bytes(b'program'); (bundle / 'Info.plist').write_text('plist'); (bundle / '_CodeSignature/CodeResources').write_text('seal')
(Path(sys.argv[1]) / 'trust.json').write_text('{}')
print('built')
'''


def run(builder, verify=0, pages='4096'):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'ref/scripts').mkdir(parents=True)
        if builder is not None:
            (work / 'ref/scripts/build-sheng-audio-hal.py').write_text(builder)
        (work / 'out/Library/old').mkdir(parents=True)
        (work / 'out/Library/old/left').write_text('x')
        (work / 'bin').mkdir()
        (work / 'bin/codesign').write_text('#!/bin/sh\ncase "$1" in --verify) [ "$2" = --strict ] || exit 9; case "$3" in */Contents/MacOS/ShengAudio) ;; *) exit 9;; esac; '
                                           f'[ {verify} = 0 ] || echo "invalid signature"; exit {verify};; --display) echo "Page size={pages}"; echo "CDHash=00";; esac\n')
        (work / 'bin/codesign').chmod(0o755)
        done = subprocess.run([sys.executable, str(root / 'tools/build-sound-device.py'), str(work / 'ref'), str(work / 'out')], capture_output=True, text=True,
                              env=dict(os.environ, PATH=str(work / 'bin') + os.pathsep + os.environ['PATH']))
        files = {p.relative_to(work / 'out').as_posix(): p for p in (work / 'out').rglob('*') if p.is_file()}
        modes = {name: stat.S_IMODE(p.stat().st_mode) for name, p in files.items()}
        return done, modes


done, modes = run(GOOD)
home = 'Library/Audio/Plug-Ins/HAL/ShengAudio.driver/Contents/'
assert done.returncode == 0 and 'WARNING' not in done.stdout, done.stdout + done.stderr
assert set(modes) == {home + 'MacOS/ShengAudio', home + 'Info.plist', home + '_CodeSignature/CodeResources'}, modes
assert modes[home + 'MacOS/ShengAudio'] == 0o755
for builder in ('import sys\nprint("no SDK")\nsys.exit(1)\n', 'print("nothing made")\n', None):
    done, modes = run(builder)
    assert done.returncode == 0 and 'WARNING: the sound device' in done.stdout and modes == {}, (done.stdout, done.stderr, modes)
for verify, pages in ((1, '4096'), (0, '16384')):
    done, modes = run(GOOD, verify, pages)
    assert done.returncode == 0 and 'its signature did not pass the check' in done.stdout and modes == {}, (done.stdout, done.stderr, modes)
    assert ('invalid signature' in done.stdout) == bool(verify) and ('not signed for 4 KiB pages' in done.stdout) == (pages != '4096')
print('PASS: sound device plug-in: built with the macOS target and 4 KiB pages, laid out for the audio service\'s directory; a failed build or a signature that does not pass warns and leaves nothing')
