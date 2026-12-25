#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-cell-menu.py with a made-up compiler and codesign, and the start-up job it writes with made-up defaults and sysctl.

The build: with every part compiling the tool has the sizes and the choice of network; when the networks' part does not compile the
tool is built with the sizes alone, when the sizes do not either by itself, and when nothing compiles the build goes on without the
tool (each with its warning, none an error). The job (etc/cell/apply.sh): the two switches as the owner left them and, when there is a
note of a network chosen by hand, that network, once, when the driver takes it; a note that is not 5 or 6 digits is never passed on;
without the connection it ends at once."""
import os, stat, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]


def build(fails):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'bin').mkdir()
        (work / 'bin/xcrun').write_text('#!/bin/sh\nout=; for a in "$@"; do [ "$prev" = -o ] && out=$a; prev=$a; done\n'
                                        'echo "$*" >> "%s"\ncase "$*" in %s esac\necho program > "$out"\n' % (
                                            work / 'calls', ' '.join(f'*{word}*) echo "error: made up"; exit 1;;' for word in fails)))
        (work / 'bin/codesign').write_text('#!/bin/sh\nexit 0\n')
        for name in ('xcrun', 'codesign'):
            (work / 'bin' / name).chmod(0o755)
        done = subprocess.run([sys.executable, str(root / 'tools/build-cell-menu.py'), str(work / 'out')], capture_output=True, text=True,
                              env=dict(os.environ, PATH=str(work / 'bin') + os.pathsep + os.environ['PATH']))
        files = sorted(p.relative_to(work / 'out').as_posix() for p in (work / 'out').rglob('*') if p.is_file())
        calls = (work / 'calls').read_text().splitlines()
        apply = (work / 'out/etc/cell/apply.sh').read_text()
        return done, files, calls, apply


done, files, calls, apply = build([])
assert done.returncode == 0 and 'WARNING' not in done.stdout and "with the screen sizes, the choice of network, the restart to Windows, the programs' pictures and the Wi-Fi login page" in done.stdout, done.stdout + done.stderr
assert 'bin/surface-cell-menu' in files and 'Library/LaunchAgents/org.surface.cell.menu.plist' in files and len(calls) == 1
assert '-D DISPLAY_SIZES -D OPERATORS -D WINDOWS -D PICTURES -D PORTAL' in calls[0] and calls[0].count('.swift') == 6 and 'windows.swift' in calls[0]
done, files, calls, _ = build(['WINDOWS'])
assert done.returncode == 0 and '"restart to Windows" in the menu bar tool did NOT compile' in done.stdout and 'with the screen sizes and the choice of network' in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 4 and calls[3].count('.swift') == 3 and 'operators.swift' in calls[3]
done, files, calls, _ = build(['PICTURES'])
assert done.returncode == 0 and "the programs' pictures in the menu bar tool did NOT compile" in done.stdout and 'network and the restart to Windows' in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 3 and 'pictures.swift' not in calls[2] and 'windows.swift' in calls[2]
done, files, calls, _ = build(['PORTAL'])
assert done.returncode == 0 and 'the Wi-Fi login page in the menu bar tool did NOT compile' in done.stdout and "Windows and the programs' pictures" in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 2 and 'portal.swift' not in calls[1] and 'pictures.swift' in calls[1]
done, files, calls, _ = build(['OPERATORS'])
assert done.returncode == 0 and 'the choice of network in the menu bar tool did NOT compile' in done.stdout and 'Menu bar tool: with the screen sizes\n' in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 5 and 'operators.swift' not in calls[4] and 'sizes.swift' in calls[4]
done, files, calls, _ = build(['OPERATORS', 'DISPLAY_SIZES'])
assert done.returncode == 0 and 'the screen sizes in the menu bar tool did NOT compile' in done.stdout and 'Menu bar tool: by itself' in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 6 and calls[5].count('.swift') == 1
done, files, calls, _ = build(['swiftc'])
assert done.returncode == 0 and 'the 5G menu bar tool was NOT built' in done.stdout and len(calls) == 6
assert files == ['Library/LaunchAgents/org.surface.cell.apply.plist', 'etc/cell/apply.sh'], files


def start(script, notes, refusals=0, connection=True, old=None, user=501):
    """Runs the job. notes: what `defaults read` has for the user; old: what root's notes from before round 81 have. refusals: how many
    times the driver refuses a network before it takes one."""
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'left').write_text(str(refusals))
        cases = ' '.join([f'org.surface.cell:{name}) echo "{value}";;' for name, value in notes.items()] +
                         [f'/Library/Preferences/org.surface.cell:{name}) echo "{value}";;' for name, value in (old or {}).items()])
        (work / 'defaults').write_text('#!/bin/sh\n[ "$1" = read ] || exit 9\ncase "$2:$3" in %s *) exit 1;; esac\n' % cases)
        (work / 'id').write_text('#!/bin/sh\necho %d\n' % user)
        (work / 'sysctl').write_text('#!/bin/sh\n[ "$1" = -n ] && { %s; }\necho "$1" >> "%s"\n'
                                     'case "$1" in *operator=*) left=$(cat "%s"); [ "$left" -gt 0 ] && { echo $((left - 1)) > "%s"; exit 1; };; esac\nexit 0\n' % (
                                         'exit 0' if connection else 'exit 1', work / 'set', work / 'left', work / 'left'))
        (work / 'sleep').write_text('#!/bin/sh\necho s >> "%s"\n' % (work / 'slept'))
        for name in ('defaults', 'sysctl', 'sleep', 'id'):
            (work / name).chmod(stat.S_IRWXU)
        here = script.replace('/usr/bin/defaults', str(work / 'defaults')).replace('/usr/bin/id', str(work / 'id')).replace('/usr/sbin/sysctl', str(work / 'sysctl')).replace('    sleep 5', f'    "{work}/sleep" 5')
        done = subprocess.run(['sh', '-c', here], capture_output=True, text=True)
        said = (work / 'set').read_text().split() if (work / 'set').exists() else []
        slept = len((work / 'slept').read_text().split()) if (work / 'slept').exists() else 0
        return done.returncode, said, slept


assert subprocess.run(['sh', '-n', '-c', apply]).returncode == 0
assert start(apply, {}) == (0, [], 0)                                                       # nothing noted: nothing set
assert start(apply, {'data': '1', 'roaming': '0'}) == (0, ['kern.surface_cell_data=1', 'kern.surface_cell_roaming=0'], 0)
code, said, slept = start(apply, {'roaming': '1', 'operator': '46000'}, refusals=2)       # the driver is not ready twice: asked again, then once and no more
assert code == 0 and slept == 2 and said.count('kern.surface_cell_operator=46000') == 3 and said[-1] == 'kern.surface_cell_operator=46000', said
assert start(apply, {'operator': '310260'})[1] == ['kern.surface_cell_operator=310260']
for bad in ('auto', '1234', '1234567', '46000; reboot', '4600a', ''):
    assert start(apply, {'operator': bad})[1] == [], bad
assert start(apply, {'data': '1', 'operator': '46000'}, connection=False) == (0, [], 0)    # a start without 5G
# Round 81: the user's own notes; root's from before only where the user has none; as root (a job left over) nothing at all.
assert start(apply, {}, old={'roaming': '1', 'data': '1'})[1] == ['kern.surface_cell_data=1', 'kern.surface_cell_roaming=1']
assert start(apply, {'roaming': '0'}, old={'roaming': '1', 'operator': '46000'})[1] == ['kern.surface_cell_roaming=0', 'kern.surface_cell_operator=46000']
assert start(apply, {'operator': 'auto'}, old={'operator': '46000'})[1] == []              # automatic chosen since: the old note is not used
assert start(apply, {'data': '1', 'roaming': '1', 'operator': '46000'}, old={'data': '0'}, user=0) == (0, [], 0)
assert "'UserName'" not in (root / 'tools/build-cell-menu.py').read_text() and 'with administrator privileges' not in ''.join(
    (root / 'package/cell-menu' / name).read_text() for name in ('main.swift', 'operators.swift', 'sizes.swift'))
print('PASS: menu bar tool build: three steps down to the tool by itself, each with its warning; the start-up job: the user\'s switches without a password, root\'s old notes where there is none, a network chosen by hand once, nothing that is not a number, nothing as root')
