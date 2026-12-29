#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-cell-menu.py with a made-up compiler and codesign, and the start-up job it writes with made-up defaults and sysctl.

The build: with every part compiling the tool has the sizes and the choice of network; when the networks' part does not compile the
tool is built with the sizes alone, when the sizes do not either by itself, and when nothing compiles the build goes on without the
tool (each with its warning, none an error). The job (etc/cell/apply.sh): the two switches as the owner left them and, when there is a
note of a network chosen by hand, that network, once, when the driver takes it; a note that is not 5 or 6 digits is never passed on;
without the connection it ends at once."""
import os, plistlib, stat, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]


def build(fails, menu='old', unsigned=False):
    """menu: SURFACE_MENU. fails: words; a compiler call with one of them fails. unsigned: codesign shows no 4 KiB pages."""
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'bin').mkdir()
        (work / 'bin/xcrun').write_text('#!/bin/sh\nout=; for a in "$@"; do [ "$prev" = -o ] && out=$a; prev=$a; done\n'
                                        'echo "$*" >> "%s"\ncase "$*" in %s esac\necho program > "$out"\n' % (
                                            work / 'calls', ' '.join(f'*{word}*) echo "error: made up"; exit 1;;' for word in fails)))
        (work / 'bin/codesign').write_text('#!/bin/sh\necho "$*" >> "%s"\ncase "$*" in *--display*) echo "Page size=%s" >&2;; esac\nexit 0\n' % (
            work / 'signed', '16384' if unsigned else '4096'))
        for name in ('xcrun', 'codesign'):
            (work / 'bin' / name).chmod(0o755)
        # A made-up checkout of the fork: what tools/build-cell-menu.py takes from it.
        fork = work / 'fork'
        for name in ('src', 'resources/en.lproj', 'docs/examples'):
            (fork / name).mkdir(parents=True)
        (fork / 'build.py').write_text("NAME = 'ErhaiStatus'\nMIN_MACOS = '14.0'\nLANGUAGES = ('en',)\nSOURCES = ('Profile', 'Cellular', 'main')\n"
                                       "FRAMEWORKS = ('AppKit', 'IOKit')\ndef info_plist(version, commit):\n    return {'CFBundleExecutable': NAME, 'ErhaiStatusCommit': commit}\n")
        for name in ('Profile', 'Cellular', 'main'):
            (fork / 'src' / f'{name}.m').write_text('')
        (fork / 'resources/AppIcon.icns').write_bytes(b'icns')
        (fork / 'resources/en.lproj/Localizable.strings').write_text('"a.b" = "c";\n')
        (fork / 'docs/examples/surface-pro-12in-2nd.json5').write_text('{ schema: 1 }\n')
        done = subprocess.run([sys.executable, str(root / 'tools/build-cell-menu.py'), str(work / 'out'), str(work / 'cache')], capture_output=True, text=True,
                              env=dict(os.environ, PATH=str(work / 'bin') + os.pathsep + os.environ['PATH'], SURFACE_MENU=menu,
                                       SURFACE_ERHAI_SOURCE=str(fork)))
        files = sorted(p.relative_to(work / 'out').as_posix() for p in (work / 'out').rglob('*') if p.is_file())
        calls = (work / 'calls').read_text().splitlines() if (work / 'calls').exists() else []
        apply = (work / 'out/etc/cell/apply.sh').read_text()
        jobs = {p.name: plistlib.loads(p.read_bytes()) for p in (work / 'out/Library/LaunchAgents').glob('*.plist')}
        build.jobs, build.signed = jobs, (work / 'signed').read_text().splitlines() if (work / 'signed').exists() else []
        return done, files, calls, apply


done, files, calls, apply = build([])
assert done.returncode == 0 and 'WARNING' not in done.stdout and "with the screen sizes, the choice of network, the restart to Windows, the programs' pictures, the Wi-Fi login page and the turning picture" in done.stdout, done.stdout + done.stderr
assert 'bin/surface-cell-menu' in files and 'Library/LaunchAgents/org.surface.cell.menu.plist' in files and len(calls) == 1
assert '-D DISPLAY_SIZES -D OPERATORS -D WINDOWS -D PICTURES -D PORTAL -D TURN' in calls[0] and calls[0].count('.swift') == 7 and 'windows.swift' in calls[0]
done, files, calls, _ = build(['TURN'])
assert done.returncode == 0 and 'the picture that turns with the tablet did NOT compile' in done.stdout and "the programs' pictures and the Wi-Fi login page" in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 2 and 'turn.swift' not in calls[1] and 'portal.swift' in calls[1]
done, files, calls, _ = build(['WINDOWS'])
assert done.returncode == 0 and '"restart to Windows" in the menu bar tool did NOT compile' in done.stdout and 'with the screen sizes and the choice of network' in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 5 and calls[4].count('.swift') == 3 and 'operators.swift' in calls[4]
done, files, calls, _ = build(['PICTURES'])
assert done.returncode == 0 and "the programs' pictures in the menu bar tool did NOT compile" in done.stdout and 'network and the restart to Windows' in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 4 and 'pictures.swift' not in calls[3] and 'windows.swift' in calls[3]
done, files, calls, _ = build(['PORTAL'])
assert done.returncode == 0 and 'the Wi-Fi login page in the menu bar tool did NOT compile' in done.stdout and "Windows and the programs' pictures" in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 3 and 'portal.swift' not in calls[2] and 'pictures.swift' in calls[2]
done, files, calls, _ = build(['OPERATORS'])
assert done.returncode == 0 and 'the choice of network in the menu bar tool did NOT compile' in done.stdout and 'Menu bar tool: with the screen sizes\n' in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 6 and 'operators.swift' not in calls[5] and 'sizes.swift' in calls[5]
done, files, calls, _ = build(['OPERATORS', 'DISPLAY_SIZES'])
assert done.returncode == 0 and 'the screen sizes in the menu bar tool did NOT compile' in done.stdout and 'Menu bar tool: by itself' in done.stdout
assert 'bin/surface-cell-menu' in files and len(calls) == 7 and calls[6].count('.swift') == 1
done, files, calls, _ = build(['swiftc'])
assert done.returncode == 0 and 'the 5G menu bar tool was NOT built' in done.stdout and len(calls) == 7
assert files == ['Library/LaunchAgents/org.erhai.status.plist', 'Library/LaunchAgents/org.surface.cell.apply.plist', 'etc/cell/apply.sh'], files
assert build.jobs['org.erhai.status.plist'].get('Disabled') is True                     # an earlier build's job does not start a tool that is not there

# ErhaiStatus (the owner's fork, 2026-12-27) with the earlier tool beside it, without a menu.
APP = 'apps/ErhaiStatus.app/Contents/'
done, files, calls, _ = build([], menu='erhai')
assert done.returncode == 0 and 'WARNING' not in done.stdout and 'ErhaiStatus: ' in done.stdout and "without a menu, with the programs' pictures, the Wi-Fi login page and the turning picture" in done.stdout, done.stdout
assert {APP + 'MacOS/ErhaiStatus', APP + 'Info.plist', APP + 'Resources/AppIcon.icns', APP + 'Resources/en.lproj/Localizable.strings',
        'etc/erhai/profile.json5', 'bin/surface-cell-menu', 'etc/cell/apply.sh'} <= set(files), files
assert len(calls) == 5 and all(' clang ' in call and ' -c ' in call and '-Werror' not in call and 'arm64-apple-macos14.0' in call for call in calls[:3])
assert '-framework AppKit -framework IOKit' in calls[3] and calls[3].count('.o ') == 3 and '-D HELPER -D PICTURES -D PORTAL -D TURN' in calls[4] and 'turn.swift' in calls[4]
assert 'sizes.swift' not in calls[4] and 'operators.swift' not in calls[4] and 'windows.swift' not in calls[4]
job = build.jobs['org.erhai.status.plist']
assert job['ProgramArguments'] == ['/private/var/ngpu/' + APP + 'MacOS/ErhaiStatus', '-ProfilePath', '/private/var/ngpu/etc/erhai/profile.json5'] and 'Disabled' not in job
assert 'Disabled' not in build.jobs['org.surface.cell.menu.plist'] and any('--pagesize 4096' in line and line.endswith('ErhaiStatus.app') for line in build.signed)
# What does not compile there, or is not signed for this machine's pages, costs ErhaiStatus alone: the earlier tool, complete.
for broken in (dict(fails=['Cellular.m']), dict(fails=['-framework']), dict(fails=[], unsigned=True)):
    done, files, calls, _ = build(menu='erhai', **broken)
    assert done.returncode == 0 and 'ErhaiStatus was NOT built' in done.stdout and 'with the screen sizes, the choice of network, the restart to Windows' in done.stdout, done.stdout
    assert not any(name.startswith(('apps/', 'etc/erhai')) for name in files) and 'bin/surface-cell-menu' in files, files
    assert build.jobs['org.erhai.status.plist'].get('Disabled') is True and 'Disabled' not in build.jobs['org.surface.cell.menu.plist']
    assert '-D DISPLAY_SIZES -D OPERATORS -D WINDOWS -D PICTURES -D PORTAL' in calls[-1] and '-D HELPER' not in calls[-1]
# The background tool's parts are left out one at a time; without it altogether, the earlier build's menu does not start beside ErhaiStatus.
done, files, calls, _ = build(['PORTAL'], menu='erhai')
assert done.returncode == 0 and 'the Wi-Fi login page in the background tool did NOT compile' in done.stdout and '-D HELPER -D PICTURES' in calls[-1] and 'portal.swift' not in calls[-1]
done, files, calls, _ = build(['swiftc'], menu='erhai')
assert done.returncode == 0 and 'the background tool beside ErhaiStatus was NOT built' in done.stdout and APP + 'MacOS/ErhaiStatus' in files and 'bin/surface-cell-menu' not in files
assert build.jobs['org.surface.cell.menu.plist'].get('Disabled') is True and 'Disabled' not in build.jobs['org.erhai.status.plist']
# The earlier tool, beside ErhaiStatus, has no menu and does not count: main.swift's HELPER part.
main = (root / 'package/cell-menu/main.swift').read_text()
helper = main[main.index('#if HELPER'):main.index('#else')]
assert 'item.isVisible = false' in helper and 'watchScreen()' in helper and 'look()' not in helper and 'kern.surface_display_draws' in main[main.index('func watchScreen'):main.index('func menuNeedsUpdate')]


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
# The picture that turns with the tablet: an upright size chosen by hand is never put back, and only a change of side does anything.
turning = (root / 'package/cell-menu/turn.swift').read_text()
assert 'Turner.shared.start()' in main and 'wanted != side' in turning and 'if let old = before' in turning and 'write("kern.surface_turn", wanted == 2 ? 0 : 1)' in turning and '.forSession' in turning
print('PASS: menu bar tool build: three steps down to the tool by itself, each with its warning; the start-up job: the user\'s switches without a password, root\'s old notes where there is none, a network chosen by hand once, nothing that is not a number, nothing as root')
