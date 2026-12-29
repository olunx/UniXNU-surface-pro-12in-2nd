#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the status tool in the menu bar and its launchd jobs for the add-on archive (the layout tools/build-wifi-service.py uses).

    build-cell-menu.py OUTPUT_DIRECTORY [CACHE_DIRECTORY]

apps/ErhaiStatus.app           the owner's fork of ErhaiStatus (olunx/ErhaiStatus, branch surface, the commit pinned below): CPU, memory,
                               network and power in the menu bar, and for this machine the 5G switches, usage and choice of network,
                               the restart to Windows, the copy of the logs to the D500 and (the owner, 2026-12-27) the screen's
                               sharp sizes. Started for the logged-in user.
etc/erhai/profile.json5        that fork's profile of this machine (docs/examples/surface-pro-12in-2nd.json5), given with -ProfilePath
bin/surface-cell-menu          package/cell-menu/main.swift, signed ad hoc. Beside ErhaiStatus it is built without a menu (-D HELPER)
                               and only does what works in the background: every program's picture, a Wi-Fi network's login page,
                               and the note to the display driver when a size is chosen in System Settings.
etc/cell/apply.sh              sets the owner's switches again after a start, as the logged-in user (Library/LaunchAgents)

The owner asked for the merge on 2026-12-27. The fork's new parts were written without a Mac to compile them on, so this script tries:
when ErhaiStatus does not compile or its signature does not pass, the build goes on with the earlier menu bar tool as it was, complete
(the compiler's words stay in the build log). SURFACE_MENU=old asks for the earlier tool outright. SURFACE_ERHAI_SOURCE names a
checkout to build in place of the pinned one (for the host test).

The earlier tool was new once too, and written without a Mac at hand. If the compiler refuses it, the build goes on without it: this
script says so, keeps the compiler's words in the build log and still writes the switch job, which needs no compiling.
"""
import importlib.util
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

device, out = Path(__file__).resolve().parents[1], Path(sys.argv[1]).resolve()
cache = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else out.parent / 'erhai-status-cache'
shutil.rmtree(out, ignore_errors=True)
for name in ('bin', 'etc/cell', 'Library/LaunchAgents'):
    (out / name).mkdir(parents=True)

ERHAI = {'repository': 'https://github.com/olunx/ErhaiStatus.git', 'commit': 'bb08887d6a685d83d0780324f9a5ec5a85d082dc',
         'profile': 'docs/examples/surface-pro-12in-2nd.json5'}
ERHAI_PROGRAM = 'apps/ErhaiStatus.app/Contents/MacOS/ErhaiStatus'


def said(*command):
    """Runs a command, shows what it said, and returns whether it succeeded."""
    done = subprocess.run([str(c) for c in command], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(done.stdout, end='')
    return done.returncode == 0


def erhai_source():
    given = os.environ.get('SURFACE_ERHAI_SOURCE')
    if given:
        return Path(given)
    source = cache / 'ErhaiStatus'
    if not (source / '.git').is_dir():
        source.mkdir(parents=True, exist_ok=True)
        if not said('git', 'init', '--quiet', source):
            return None
    head = subprocess.run(['git', '-C', str(source), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip()
    if head != ERHAI['commit']:
        if not (said('git', '-C', source, 'fetch', '--quiet', '--depth', '1', ERHAI['repository'], ERHAI['commit']) and
                said('git', '-C', source, 'checkout', '--quiet', '--detach', 'FETCH_HEAD')):
            return None
        head = subprocess.run(['git', '-C', str(source), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip()
    if head != ERHAI['commit']:
        print(f'ErhaiStatus: the checkout is at {head}, not at the pinned {ERHAI["commit"]}')
        return None
    return source


def build_erhai():
    """apps/ErhaiStatus.app, its profile and its job. False, with the reason said, when any step does not pass; nothing of it is
    left in the output then."""
    source = erhai_source()
    if source is None or not (source / 'build.py').is_file() or not (source / ERHAI['profile']).is_file():
        print('ErhaiStatus: the sources are not there (the words above say why)')
        return False
    # The fork's own build.py names the sources, the frameworks and the Info.plist; compiling, linking and signing are done here,
    # for this machine: arm64 alone, warnings shown and not fatal, and a signature for 4 KiB pages (build.py signs with rcodesign).
    described = importlib.util.spec_from_file_location('erhai_build', source / 'build.py')
    recipe = importlib.util.module_from_spec(described)
    described.loader.exec_module(recipe)
    app = out / 'apps' / f'{recipe.NAME}.app'
    objects = out.parent / f'{out.name}-erhai-objects'
    shutil.rmtree(objects, ignore_errors=True)
    objects.mkdir(parents=True)
    clang = ['xcrun', '--sdk', 'macosx', 'clang', '-target', f'arm64-apple-macos{recipe.MIN_MACOS}']
    for name in recipe.SOURCES:
        if not said(*clang, '-Wall', '-Wextra', '-O2', '-fobjc-arc', '-fblocks', '-I', source / 'src',
                    '-c', source / 'src' / f'{name}.m', '-o', objects / f'{name}.o'):
            print(f'ErhaiStatus: src/{name}.m did not compile')
            return False
    (app / 'Contents/MacOS').mkdir(parents=True)
    program = app / 'Contents/MacOS' / recipe.NAME
    frameworks = [word for framework in recipe.FRAMEWORKS for word in ('-framework', framework)]
    if not said(*clang, '-o', program, *(objects / f'{name}.o' for name in recipe.SOURCES), *frameworks, '-lobjc') or not program.is_file():
        print('ErhaiStatus: the program did not link')
        return False
    program.chmod(0o755)
    (app / 'Contents/Info.plist').write_bytes(plistlib.dumps(recipe.info_plist('', ERHAI['commit'][:7])))
    (app / 'Contents/Resources').mkdir()
    shutil.copyfile(source / 'resources/AppIcon.icns', app / 'Contents/Resources/AppIcon.icns')
    for language in recipe.LANGUAGES:
        shutil.copytree(source / f'resources/{language}.lproj', app / 'Contents/Resources' / f'{language}.lproj', copy_function=shutil.copyfile)
    # The bundle's builder checks every program's signature and its 4 KiB pages and stops the whole build on a failure
    # (tools/build-yoga-gpu-addon-ci.py, verified_cdhash). The same check here, where a failure only costs this tool.
    if not said('codesign', '--force', '--sign', '-', '--pagesize', '4096', app) or not said('codesign', '--verify', '--strict', program):
        print('ErhaiStatus: the signature did not pass')
        return False
    shown = subprocess.run(['codesign', '--display', '--verbose=4', str(program)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if shown.returncode or 'Page size=4096' not in shown.stdout.splitlines():
        print(shown.stdout, end='')
        print('ErhaiStatus: not signed for 4 KiB pages')
        return False
    # The kernel takes names of 160 bytes at most.
    longest = max(len(path.relative_to(out).as_posix()) for path in (out / 'apps').rglob('*') if path.is_file())
    if longest > 150:
        print(f'ErhaiStatus: a file name of {longest} bytes is too long for the bundle')
        return False
    (out / 'etc/erhai').mkdir(parents=True)
    shutil.copyfile(source / ERHAI['profile'], out / 'etc/erhai/profile.json5')
    shutil.rmtree(objects, ignore_errors=True)
    return True


erhai = False
if os.environ.get('SURFACE_MENU', 'erhai') == 'old':
    print('Menu bar: the earlier tool by itself, as asked (SURFACE_MENU=old)')
else:
    try:
        erhai = build_erhai()
    except Exception as error:                                      # whatever goes wrong here costs this tool and nothing else
        print(f'ErhaiStatus: {type(error).__name__}: {error}')
    if not erhai:
        shutil.rmtree(out / 'apps', ignore_errors=True)
        shutil.rmtree(out / 'etc/erhai', ignore_errors=True)
        print('WARNING: ErhaiStatus was NOT built (the words above say why). The build goes on with the earlier menu bar tool,\n'
              '         complete: the 5G menu, the screen sizes, the restart to Windows. Tell Claude.')
# A job of an earlier build stays on the Data volume; one marked Disabled takes its place when this build has no such tool.
(out / 'Library/LaunchAgents/org.erhai.status.plist').write_bytes(plistlib.dumps({
    'Label': 'org.erhai.status',
    'ProgramArguments': [f'/private/var/ngpu/{ERHAI_PROGRAM}', '-ProfilePath', '/private/var/ngpu/etc/erhai/profile.json5'],
    'RunAtLoad': True, 'KeepAlive': {'SuccessfulExit': False}, 'ThrottleInterval': 30,
    'LimitLoadToSessionType': 'Aqua', 'ProcessType': 'Interactive'} if erhai else
    {'Label': 'org.erhai.status', 'ProgramArguments': ['/usr/bin/true'], 'Disabled': True}))
if erhai:
    print(f'ErhaiStatus: {out / ERHAI_PROGRAM} ({ERHAI["commit"][:7]})')

# The switches the owner set with the menu (the user's own preferences, org.surface.cell; until round 81 root's
# /Library/Preferences/org.surface.cell, written with the administrator's password, which is still read where the user has no note yet)
# go back into the kernel once the modem's driver takes them: it starts about a minute in. Nothing to do in a start without 5G.
# The job was root's (Library/LaunchDaemons) until round 81; a copy of that job left on a disk runs this script as root, where it
# does nothing, and tools/build-wifi-log.py's job removes it.
(out / 'etc/cell/apply.sh').write_text('''#!/bin/sh
# Generated by tools/build-cell-menu.py. Sets kern.surface_cell_data and kern.surface_cell_roaming as the owner left them,
# and registers with the network the owner chose by hand, if there is such a note. Runs at login as the user.
[ "$(/usr/bin/id -u)" = 0 ] && exit 0
note() {
    /usr/bin/defaults read org.surface.cell "$1" 2>/dev/null || /usr/bin/defaults read /Library/Preferences/org.surface.cell "$1" 2>/dev/null
}
tries=0
chosen=
while [ $tries -lt 120 ]; do
    /usr/sbin/sysctl -n kern.surface_cell_data >/dev/null 2>&1 || exit 0
    waiting=0
    for name in data roaming; do
        wanted=$(note $name) || continue
        case "$wanted" in 0|1) ;; *) continue ;; esac
        /usr/sbin/sysctl kern.surface_cell_$name=$wanted >/dev/null 2>&1 || waiting=1
    done
    # The network the owner chose by hand (its number, 5 or 6 digits); without a note the modem chooses, and nothing is sent.
    wanted=$(note operator)
    case "$wanted" in
        [0-9][0-9][0-9][0-9][0-9]|[0-9][0-9][0-9][0-9][0-9][0-9])
            if [ -z "$chosen" ]; then
                if /usr/sbin/sysctl kern.surface_cell_operator=$wanted >/dev/null 2>&1; then chosen=1; else waiting=1; fi
            fi ;;
    esac
    [ $waiting = 0 ] && exit 0
    tries=$((tries + 1))
    sleep 5
done
exit 0
''')
(out / 'Library/LaunchAgents/org.surface.cell.apply.plist').write_bytes(plistlib.dumps({
    'Label': 'org.surface.cell.apply', 'ProgramArguments': ['/bin/sh', '/private/var/ngpu/etc/cell/apply.sh'],
    'RunAtLoad': True, 'LimitLoadToSessionType': 'Aqua', 'ProcessType': 'Background'}))

binary = out / 'bin/surface-cell-menu'
swiftc = ['xcrun', '--sdk', 'macosx', 'swiftc', '-O', '-swift-version', '5', '-target', 'arm64-apple-macos13.0']
source = device / 'package/cell-menu'
try:
    # First with the screen sizes (sizes.swift, round 60; written without a Mac to compile it on), then without them, so that a
    # mistake there costs that part of the menu and nothing else.
    # Round 80 adds the networks (operators.swift, also written without a Mac): first with both parts, then with the sizes alone,
    # then the tool by itself; each step that fails costs its own part of the menu and nothing else.
    # Branch optim adds "restart to Windows" (windows.swift, written without a Mac too) in front of them, in the same way.
    # Round 89 adds the programs' pictures (pictures.swift), the first to be left out.
    # Round 91 adds a Wi-Fi network's login page (portal.swift, written without a Mac too), the first to be left out.
    # 2026-12-29 adds the picture that turns with the tablet (turn.swift, written without a Mac too), the first to be left out.
    lost = ('WARNING: the picture that turns with the tablet did NOT compile (the compiler\'s words are above). The tool is\n'
            '         built without it; the upright size is still in System Settings, Displays. Tell Claude.')
    steps = [(['-D', 'DISPLAY_SIZES', '-D', 'OPERATORS', '-D', 'WINDOWS', '-D', 'PICTURES', '-D', 'PORTAL', '-D', 'TURN'],
              ['main.swift', 'sizes.swift', 'operators.swift', 'windows.swift', 'pictures.swift', 'portal.swift', 'turn.swift'],
              'with the screen sizes, the choice of network, the restart to Windows, the programs\' pictures, the Wi-Fi login page and the turning picture', lost),
             (['-D', 'DISPLAY_SIZES', '-D', 'OPERATORS', '-D', 'WINDOWS', '-D', 'PICTURES', '-D', 'PORTAL'], ['main.swift', 'sizes.swift', 'operators.swift', 'windows.swift', 'pictures.swift', 'portal.swift'],
              'with the screen sizes, the choice of network, the restart to Windows, the programs\' pictures and the Wi-Fi login page',
              'WARNING: the Wi-Fi login page in the menu bar tool did NOT compile (the compiler\'s words are above). The tool is\n'
              '         built without it; everything else in the menu is as before. Tell Claude.'),
             (['-D', 'DISPLAY_SIZES', '-D', 'OPERATORS', '-D', 'WINDOWS', '-D', 'PICTURES'], ['main.swift', 'sizes.swift', 'operators.swift', 'windows.swift', 'pictures.swift'],
              'with the screen sizes, the choice of network, the restart to Windows and the programs\' pictures',
              'WARNING: the programs\' pictures in the menu bar tool did NOT compile (the compiler\'s words are above). The tool is\n'
              '         built without them; everything in the menu is as before. Tell Claude.'),
             (['-D', 'DISPLAY_SIZES', '-D', 'OPERATORS', '-D', 'WINDOWS'], ['main.swift', 'sizes.swift', 'operators.swift', 'windows.swift'],
              'with the screen sizes, the choice of network and the restart to Windows',
              'WARNING: "restart to Windows" in the menu bar tool did NOT compile (the compiler\'s words are above). The tool is\n'
              '         built without it; the switch is there in Terminal (sysctl kern.surface_windows=1, then restart). Tell Claude.'),
             (['-D', 'DISPLAY_SIZES', '-D', 'OPERATORS'], ['main.swift', 'sizes.swift', 'operators.swift'], 'with the screen sizes and the choice of network',
              'WARNING: the choice of network in the menu bar tool did NOT compile (the compiler\'s words are above). The tool is\n'
              '         built without it; everything else in the menu is as before. Tell Claude.'),
             (['-D', 'DISPLAY_SIZES'], ['main.swift', 'sizes.swift'], 'with the screen sizes',
              'WARNING: the screen sizes in the menu bar tool did NOT compile (the compiler\'s words are above). The tool is built\n'
              '         without them; sizes can still be chosen in System Settings or by the boot menu. Tell Claude.'),
             ([], ['main.swift'], 'by itself', '')]
    if erhai:
        # Beside ErhaiStatus: no menu (-D HELPER), only the background parts, each left out alone when it does not compile.
        steps = [(['-D', 'HELPER', '-D', 'PICTURES', '-D', 'PORTAL', '-D', 'TURN'], ['main.swift', 'pictures.swift', 'portal.swift', 'turn.swift'],
                  'without a menu, with the programs\' pictures, the Wi-Fi login page and the turning picture', lost),
                 (['-D', 'HELPER', '-D', 'PICTURES', '-D', 'PORTAL'], ['main.swift', 'pictures.swift', 'portal.swift'],
                  'without a menu, with the programs\' pictures and the Wi-Fi login page',
                  'WARNING: the Wi-Fi login page in the background tool did NOT compile (the compiler\'s words are above). The tool is\n'
                  '         built without it. Tell Claude.'),
                 (['-D', 'HELPER', '-D', 'PICTURES'], ['main.swift', 'pictures.swift'], 'without a menu, with the programs\' pictures',
                  'WARNING: the programs\' pictures in the background tool did NOT compile (the compiler\'s words are above). The tool is\n'
                  '         built without them. Tell Claude.'),
                 (['-D', 'HELPER'], ['main.swift'], 'without a menu, by itself', '')]
    built = False
    for defines, files, what, warning in steps:
        binary.unlink(missing_ok=True)
        compiled = subprocess.run(swiftc + defines + [str(source / name) for name in files] + ['-o', str(binary)],
                                  text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        print(compiled.stdout, end='')
        built = compiled.returncode == 0 and binary.is_file()
        if built:
            print(f'Menu bar tool: {what}')
            break
        if warning:
            print(warning)
except OSError as error:
    print(f'swiftc: {error}')
    built = False
if built:
    binary.chmod(0o755)
    signed = subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier', 'org.surface.cell.menu', str(binary)])
    verified = signed.returncode or subprocess.run(['codesign', '--verify', '--strict', str(binary)]).returncode
else:
    verified = 1
if verified:
    binary.unlink(missing_ok=True)
    (out / 'bin').rmdir()
    if erhai:
        # The earlier build's tool, with its menu, is still on the Data volume: its job is marked Disabled so that it does not
        # start beside ErhaiStatus.
        (out / 'Library/LaunchAgents/org.surface.cell.menu.plist').write_bytes(plistlib.dumps({
            'Label': 'org.surface.cell.menu', 'ProgramArguments': ['/usr/bin/true'], 'Disabled': True}))
        print('WARNING: the background tool beside ErhaiStatus was NOT built (see the compiler\'s words above). The build goes on\n'
              '         without it: no login page for a Wi-Fi network that asks for one, and after a size chosen in System Settings\n'
              '         the panel can show a part of the picture until the next start. Tell Claude.')
    else:
        print('WARNING: the 5G menu bar tool was NOT built (see the compiler\'s words above). The build goes on without it;\n'
              '         the switches still work from Terminal (sysctl kern.surface_cell_roaming=1). Tell Claude.')
else:
    (out / 'Library/LaunchAgents/org.surface.cell.menu.plist').write_bytes(plistlib.dumps({
        'Label': 'org.surface.cell.menu', 'ProgramArguments': ['/private/var/ngpu/bin/surface-cell-menu'],
        'RunAtLoad': True, 'KeepAlive': {'SuccessfulExit': False}, 'ThrottleInterval': 30,
        'LimitLoadToSessionType': 'Aqua', 'ProcessType': 'Interactive'}))
    print(f'5G menu bar tool: {binary}')
