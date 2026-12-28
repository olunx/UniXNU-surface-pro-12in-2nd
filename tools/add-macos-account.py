#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Put a local administrator into the loader bundle, so that macOS starts at the desktop instead of Setup Assistant.

    UniXNU-surface-pro-12in-2nd/tools/add-macos-account.py

Run it as yourself on the Mac that built the bundle, after a build; nothing is compiled, no disk is touched. It asks for the new
account's name and password (typed at the terminal, not shown), makes a first-install Data volume with the framework's own
seed builder (--skip-setup --interactive-user --auto-login, as its macOS guide describes), and replaces that one file in
bundles/surface-pro-12in-2nd-usb-root-esp.zip. The bundle as it was stays beside it as ...-no-account.zip. Then write the bundle to
the T7 with make-surface-usb-disk.py --update-loader, as always.

The Data volume is kept in <work>/private/account-data.dbr and build-local.sh uses it for later builds; delete that file to go back
to Setup Assistant. It, and every bundle with it, holds the account's password hash and, for the automatic login (this port has no
keyboard cover yet), the password itself in the reversible form macOS uses for that. So: a password used nowhere else, and never
upload or publish such a bundle. --no-auto-login leaves the reversible form out; a USB keyboard is then needed at the login window.
"""
import argparse
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
WORK = DEVICE.parent
FRAMEWORK = WORK / 'UniXNU'
BUNDLE = 'surface-pro-12in-2nd-usb-root-esp.zip'
SEED = 'esp/EFI/UniXNU/Payloads/scratch-data.img'
VOLUME_UUID = 'D6B9737F-DDF2-4D54-B58C-0C465914AA11'     # the Data volume the kernel mounts (tools/prepare-usb-root-ci.py)
GIB = '64'

LANGUAGE = '''
def surface_language(volume):
    """The system's language and region, which Setup Assistant would have asked for; a new user has these until it chooses."""
    path = volume / 'Library/Preferences/.GlobalPreferences.plist'
    prefs = plistlib.loads(path.read_bytes()) if path.is_file() and not path.is_symlink() else {}
    prefs.update(AppleLanguages=[LANGUAGE, 'en-US'], AppleLocale=LOCALE)
    write_root(path, plistlib.dumps(prefs, fmt=plistlib.FMT_BINARY), 0o644)
'''


def stop(text):
    sys.exit('STOPPED: ' + text)


def digest(path):
    value = hashlib.sha256()
    with open(path, 'rb') as stream:
        for block in iter(lambda: stream.read(8 << 20), b''):
            value.update(block)
    return value.hexdigest()


def system_image():
    """The decrypted OS image of the pinned release, from the last build or from making the disk."""
    windows = runpy.run_path(str(DEVICE / 'tools/make-surface-usb-disk.py'))['WINDOWS']
    member, expected = next((member, value) for name, member, value in windows if name == 'OS')
    found = []
    for place in (FRAMEWORK / 'out/ipsw', WORK, Path.home() / 'Downloads/surface', Path.home() / 'Downloads'):
        for path in sorted(place.glob('**/' + member + '*')) if place == FRAMEWORK / 'out/ipsw' else sorted(place.glob('*/' + member + '*')):
            if path.is_file() and path.suffix in ('.dmg', '.img', '.raw') and path.stat().st_size > 1 << 30 and path not in found:
                found.append(path)
    for path in found:
        print(f'Checking {path} (about half a minute)', flush=True)
        if digest(path) == expected:
            return path
    stop(f'no verified OS image {member}.dmg under {FRAMEWORK}/out/ipsw. Run tools/build-local.sh once; it leaves it there.')


def seed_builder(language, locale):
    """The build's own first-install seed builder (with this port's launchd policy), plus the language."""
    os.chdir(FRAMEWORK)
    script = Path(runpy.run_path(str(DEVICE / 'tools/prepare-usb-root-ci.py'))['yoga_seed_builder']())
    text = script.read_text()
    for anchor in ('def write_root(', '            remove_volume_logs(scratch)'):
        if text.count(anchor) != 1:
            stop('the seed builder does not look as expected')
    names = f'\nLANGUAGE, LOCALE = {language!r}, {locale!r}\n'
    text = text.replace('def write_root(', names + LANGUAGE + '\n\ndef write_root(')
    text = text.replace('            remove_volume_logs(scratch)',
                        '            surface_language(scratch)\n            remove_volume_logs(scratch)')
    target = script.with_name('make-surface-account-seed.py')
    compile(text, str(target), 'exec')
    target.write_text(text)
    return target


def replace_seed(source, seed, target):
    """The bundle SOURCE with SEED as its Data volume, written to TARGET and read back."""
    with zipfile.ZipFile(source) as old:
        manifest = json.loads(old.read('manifest.json'))
        if not manifest.get('usb_root_extent_required') or SEED not in manifest['sha256'] or SEED not in manifest['files']:
            stop(f'{source} is not a USB root bundle of this port')
        manifest['files'][SEED], manifest['sha256'][SEED] = seed.stat().st_size, digest(seed)
        with zipfile.ZipFile(target, 'w', compression=zipfile.ZIP_DEFLATED) as new:
            os.chmod(target, 0o600)
            for item in old.infolist():
                if item.filename == 'manifest.json':
                    new.writestr('manifest.json', json.dumps(manifest, indent=2) + '\n')
                elif item.filename == SEED:
                    new.write(seed, SEED)
                else:
                    with old.open(item) as reader, new.open(item.filename, 'w', force_zip64=True) as writer:
                        shutil.copyfileobj(reader, writer, 8 << 20)
    with zipfile.ZipFile(target) as new:
        for name, expected in manifest['sha256'].items():
            value = hashlib.sha256()
            with new.open(name) as stream:
                for block in iter(lambda: stream.read(8 << 20), b''):
                    value.update(block)
            if value.hexdigest() != expected:
                stop(f'{name} in the new bundle does not match its manifest')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--bundle', type=Path, default=WORK / 'bundles' / BUNDLE)
    parser.add_argument('--no-auto-login', action='store_true', help='stop at the login window (needs a USB keyboard)')
    parser.add_argument('--language', default='zh-Hans-CN')
    parser.add_argument('--locale', default='zh_CN')
    args = parser.parse_args()
    if sys.version_info < (3, 11):
        for prefix in ('/opt/homebrew', '/usr/local'):
            python = Path(prefix) / 'opt/python@3.13/libexec/bin/python3'
            if python.is_file():
                os.execv(python, [str(python), str(Path(__file__).resolve()), *sys.argv[1:]])
        stop('this needs Python 3.11 or later (tools/build-local.sh --install-tools)')
    if sys.platform != 'darwin':
        stop('this runs on the Mac that built the bundle')
    if os.geteuid() == 0:
        stop('run it without sudo; it asks for the administrator password itself')
    if not re.fullmatch(r'[A-Za-z]+(-[A-Za-z0-9]+)*', args.language) or not re.fullmatch(r'[A-Za-z_]+', args.locale):
        stop('--language and --locale are plain identifiers such as zh-Hans-CN and zh_CN')
    bundle = args.bundle.resolve()
    if not bundle.is_file():
        stop(f'no bundle at {bundle}: run tools/build-local.sh first')
    system = system_image()
    private = WORK / 'private'
    private.mkdir(mode=0o700, exist_ok=True)
    private.chmod(0o700)
    fresh, kept = private / 'account-data.new.dbr', private / 'account-data.dbr'
    fresh.unlink(missing_ok=True)
    script = seed_builder(args.language, args.locale)
    print('\nTwo passwords are asked for: first this Mac\'s administrator password (sudo, to keep file owners on a disk image\n'
          'file), then name and password of the NEW account on the Surface. Use a password you use nowhere else.\n', flush=True)
    command = ['sudo', 'env', 'PYTHONDONTWRITEBYTECODE=1', sys.executable, str(script), str(system), str(fresh), '--gib', GIB, '--volume-uuid', VOLUME_UUID,
               '--skip-setup', '--interactive-user', *([] if args.no_auto_login else ['--auto-login'])]
    result = subprocess.run(command)
    if result.returncode or not fresh.is_file():
        stop(f'the Data volume was not made (exit {result.returncode}); the bundle is unchanged')
    fresh.chmod(0o600)
    print('Replacing the Data volume in the bundle and reading it back', flush=True)
    candidate = bundle.with_name(bundle.stem + '.new.zip')
    replace_seed(bundle, fresh, candidate)
    before = bundle.with_name(bundle.stem + '-no-account.zip')
    if not kept.exists():                       # the bundle in place still has Setup Assistant: keep it as the way back
        bundle.replace(before)
    candidate.replace(bundle)
    fresh.replace(kept)
    print(f'\nDone: {bundle}\nIt holds the new account; do not upload or share it.\n\nNext, with the T7 attached:\n'
          f'  sudo python3 {DEVICE}/tools/make-surface-usb-disk.py --update-loader --bundle {bundle}')


if __name__ == '__main__':
    main()
