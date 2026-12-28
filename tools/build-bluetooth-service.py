#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the Bluetooth service for this board's controller, on the owner's Mac, for the owner's bundle.

    build-bluetooth-service.py COMPONENT OUTPUT [--os-image FILE]

macOS's own Bluetooth daemon takes a controller that is not Apple's for a Broadcom part and never opens this board's (boots 16 to 29:
the daemon runs, /dev/cu.BLTH is never opened). UniXNU's QcaBluetooth component (COMPONENT, a checkout at the revision tools/build-local.sh
pins) has the answer UniXNU-sheng uses on the same macOS build: a copy of the system's daemon with its controller routing changed, a small
library that copy loads, and a BlueTool that powers the controller through this kernel's sysctl (package/qbt/qbt_tty.c, already in the
kernel). The component's tools/build-userland.py makes the three from the daemon of the pinned system image and refuses any other file by
its SHA-256; it keeps the daemon's identifier and entitlements and signs ad hoc.

The component knows the daemon of 26C5035r. For the release this port runs now a copy of the component gets that release's places
(ADAPTER, made by tools/carry-bluetooth-adapter.py) and its checksum, so it refuses every other daemon just the same, and each of its own
checks of the words it is about to change holds as before.

This changes a copy of one of Apple's programs. The repository's rule is not to; the owner made this one exception on 2026-12-22
(porting.toml, area network). The changed copy is made on the owner's Mac from the owner's system image and goes into the owner's bundle
only: it is not in this repository and must not be passed on, like the bundle.

OUTPUT gets sbin/bluetoothd, sbin/BlueTool and lib/QcaBTType0.dylib, the layout tools/build-surface-gpu-addon-ci.py --extra packs. On the
device they land in /private/var/ngpu/sbin and lib, which the kernel shows over /usr/sbin and /usr/lib in a boot whose menu entry passes
every boot except one with surface-sbin=0 (the framework's macos-addon-sbin.patch, patches/xnu/surface-addon-sbin-switch.patch): the system's own launchd jobs then
start these builds by their usual paths.

The system image is attached read-only and detached again; nothing else is touched. Anything missing (no Xcode, no image, another macOS
build) is said and leaves OUTPUT empty: the build goes on without the service, and Bluetooth stays as it was. Exit status 0 either way.
"""
import argparse
import json
import plistlib
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
FRAMEWORK = DEVICE.parent / 'UniXNU'
ADAPTER = DEVICE / 'abi/26C91/bluetooth-adapter.json'
FILES = (('bin/bluetoothd', 'sbin/bluetoothd'), ('bin/BlueTool', 'sbin/BlueTool'), ('lib/QcaBTType0.dylib', 'lib/QcaBTType0.dylib'))


def os_images():
    """Candidate OS images of the pinned release, newest first: what the build's own fetch left. The daemon inside is checked by the component."""
    found = [p for p in (FRAMEWORK / 'out/ipsw').glob('**/*') if p.is_file() and p.suffix in ('.dmg', '.img', '.raw') and p.stat().st_size > 1 << 30]
    try:                                                    # the member the disk tool writes as the OS window comes first
        member = next(member for name, member, _ in runpy.run_path(str(DEVICE / 'tools/make-surface-usb-disk.py'))['WINDOWS'] if name == 'OS')
    except (OSError, KeyError, StopIteration, ValueError):
        member = ''
    return sorted(found, key=lambda p: (not (member and p.name.startswith(member)), -p.stat().st_mtime))


def attach(image, mount, sudo):
    """Attaches IMAGE read-only at MOUNT. Returns the device to detach, or None."""
    raw = [] if image.suffix == '.dmg' else ['-imagekey', 'diskimage-class=CRawDiskImage']
    command = (['sudo', '-n'] if sudo else []) + ['hdiutil', 'attach', '-readonly', '-nobrowse', *raw, '-mountpoint', str(mount), '-plist', str(image)]
    result = subprocess.run(command, capture_output=True)
    if result.returncode:
        return None
    try:
        return plistlib.loads(result.stdout)['system-entities'][0]['dev-entry']
    except (plistlib.InvalidFileException, KeyError, IndexError):
        return None


def daemon_of(image, work):
    """A copy of usr/sbin/bluetoothd of IMAGE, or None."""
    for sudo in (False, True):
        mount = work / ('mount-root' if sudo else 'mount')
        mount.mkdir()
        device = attach(image, mount, sudo)
        if not device:
            continue
        try:
            source = mount / 'usr/sbin/bluetoothd'
            if source.is_file():
                target = work / 'bluetoothd'
                shutil.copyfile(source, target)
                return target
        finally:
            subprocess.run((['sudo', '-n'] if sudo else []) + ['hdiutil', 'detach', device], capture_output=True)
    return None


def adapted(component, target):
    """A copy of the component whose macOS adapter names the places of ADAPTER's daemon. Every place it names must be there."""
    places = json.loads(ADAPTER.read_text())
    shutil.copytree(component, target, ignore=shutil.ignore_patterns('.git', 'out', '__pycache__'))
    path = target / 'tools/native_macos27.py'
    lines, used = [], set()
    for line in path.read_text().splitlines(keepends=True):
        if not line.startswith('#'):                        # a comment of the component names one place it does not use
            used |= set(re.findall(r'\b0x100[0-9a-f]{6}\b', line))
            line = re.sub(r'\b0x100[0-9a-f]{6}\b', lambda place: places['addresses'][place[0]], line)
        lines.append(line)
    text = ''.join(lines)
    if used != set(places['addresses']):
        raise ValueError(f'{ADAPTER.name} and the component do not name the same places')
    for name, value in (('ORIGINAL_SHA256', places['input_sha256']), ('ORIGINAL_UUID', places['input_uuid'])):
        text, times = re.subn(rf"^{name} = '[^']*'$", f"{name} = '{value}'", text, flags=re.M)
        if times != 1:
            raise ValueError(f'the component\'s {name} is not where it was')
    path.write_text(text)
    return target


def build(component, output, image):
    if not (component / 'tools/build-userland.py').is_file() or not (component / 'tools/native_macos27.py').is_file():
        return f'{component} is not a QcaBluetooth checkout with the macOS 27 adapter'
    for tool in ('xcrun', 'codesign', 'lipo', 'hdiutil'):
        if not shutil.which(tool):
            return f'{tool} is not on this machine (Xcode and macOS are needed)'
    images = [image] if image else os_images()
    if not images:
        return f'no system image under {FRAMEWORK}/out/ipsw (the build fetches it before this step)'
    with tempfile.TemporaryDirectory() as temporary:
        work = Path(temporary)
        daemon = None
        for number, candidate in enumerate(images):
            place = work / f'image{number}'
            place.mkdir()
            daemon = daemon_of(candidate, place)
            if daemon:
                break
        if not daemon:
            return 'no system image could be attached read-only, or none has usr/sbin/bluetoothd'
        userland = work / 'userland'
        result = subprocess.run([sys.executable, str(adapted(component, work / 'component') / 'tools/build-userland.py'), str(userland), '--bluetoothd', str(daemon),
                                 '--os', 'macos27', '--pagesize', '4096'], capture_output=True, text=True)
        if result.returncode:
            return 'the component could not build it: ' + (result.stderr or result.stdout).strip().splitlines()[-1][:300]
        report = json.loads((userland / 'report.json').read_text())
        if not report.get('built') or not report.get('native_entitlements_preserved'):
            return 'the component reports an incomplete build'
        for source, target in FILES:
            (output / target).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(userland / source, output / target)
            (output / target).chmod(0o755)
            # The copy must still carry the signature the component gave it: the trust cache takes its hash from it.
            if subprocess.run(['codesign', '--verify', '--strict', str(output / target)], capture_output=True).returncode:
                return f'{target} lost its signature'
        (output.parent / (output.name + '.json')).write_text(json.dumps(dict(
            component=subprocess.run(['git', '-C', str(component), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip(),
            daemon_sha256=report['native_input_sha256'], files=report['files']), indent=2) + '\n')
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('component', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--os-image', type=Path, help='the decrypted OS image of the pinned release (default: the build\'s own, under UniXNU/out/ipsw)')
    args = parser.parse_args()
    output = args.output.resolve()
    shutil.rmtree(output, ignore_errors=True)
    output.mkdir(parents=True)
    try:
        problem = build(args.component.resolve(), output, args.os_image)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        problem = f'{type(error).__name__}: {error}'
    if problem:
        shutil.rmtree(output, ignore_errors=True)
        output.mkdir(parents=True)
        print(f'Bluetooth service: NOT built ({problem}). The bundle is made without it; Bluetooth stays as it was.')
        return
    print('Bluetooth service: built, ' + ', '.join(target for _, target in FILES) + ' (for the owner\'s bundle only: a changed copy of the system\'s daemon)')


if __name__ == '__main__':
    main()
