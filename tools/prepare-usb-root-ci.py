#!/usr/bin/env python3
"""Prepare verified policy inputs from the pinned IPSW on the macOS runner."""
import hashlib
from pathlib import Path
import re
import runpy
import struct
import shutil
import subprocess
import sys
import tomllib


# IM4P SHA-256 pins for the k114cap Erase identity of 26C91, checked
# against the SHA-384 entries in the original BuildManifest. Static goes first.
TRUST_INPUTS = (
    ('StaticTrustCache', '24f64ad4ac053b40ed244c3db3f40dd0e86254f24448c67351f910b39feb50e8'),
    ('Cryptex1,SystemTrustCache', '3cbee5c51211d7da87dd1aafd4b8988501ffa38ff81b004677cdeec7396a7996'),
    ('Cryptex1,AppTrustCache', '96c0c299ed764814e1c5a3c526105ff9691c36058411edc9e2eddefc9bfe1165'),
)


def fetch(component):
    output = subprocess.check_output(['./unixnu', 'ipsw', 'fetch', component], text=True)
    return Path(output.strip().splitlines()[-1]).resolve()


def prepare_trust(work):
    inputs = []
    for component, expected in TRUST_INPUTS:
        path = fetch(component)
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise ValueError(f'{component}: unexpected 26C91 trust cache')
        inputs.append(path)
    subprocess.run([sys.executable, 'scripts/bundle-ipsw-trust.py',
                    work / 'yoga.trustcache', *inputs], check=True)


def cache_index(bundle):
    # The pinned framework packs three exact v2 modules, each containing
    # 24-byte records starting with the 20-byte CodeDirectory hash.
    count, *starts = struct.unpack_from('<4I', bundle)
    if count != 3 or starts[0] != 16:
        raise ValueError('invalid TrustCache module directory')
    result = {}
    for name, start, end in zip(('Static', 'System', 'App'), starts, starts[1:] + [len(bundle)]):
        version, entries = struct.unpack_from('<I16xI', bundle, start)
        if version != 2 or not entries or start + 24 * (1 + entries) != end:
            raise ValueError('invalid TrustCache module ' + name)
        for pos in range(start + 24, end, 24):
            result[bundle[pos:pos + 20].hex()] = name
    return result


def signature_cache(component, index):
    for arch in ('arm64e', 'arm64'):
        info = subprocess.run(['/usr/bin/codesign', '--display', '--verbose=4', '--arch', arch,
                               component], capture_output=True, text=True)
        match = re.search(r'^CDHash=([a-fA-F0-9]{40})$', info.stderr, re.MULTILINE)
        if not info.returncode and match:
            return arch, index.get(match[1].lower())
    return 'unknown', None


def audit_boot_signatures(system, index):
    # Use the framework's read-only attachment. Never follow an absolute
    # image symlink into the host filesystem, or execute guest programs.
    mount = runpy.run_path('scripts/make-macos-data-seed.py')['os_mount']
    paths = ('sbin/launchd', 'sbin/mount', 'usr/lib/dyld',
             'System/Library/Filesystems/apfs.fs/Contents/Resources/apfs_boot_util',
             'System/Library/CoreServices/loginwindow.app/Contents/MacOS/loginwindow',
             'System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/WindowServer')
    with mount(system) as root:
        root = root.resolve()
        for rel in paths:
            component = (root / rel).resolve()
            if not component.is_relative_to(root) or not component.is_file():
                if rel == 'sbin/launchd':
                    raise ValueError('missing launchd on verified OS image')
                print('Yoga signature: not in base image', rel)
                continue
            arch, cache = signature_cache(component, index)
            print('Yoga signature membership:', rel, arch, cache or 'no match')
            result = subprocess.run(['/usr/bin/codesign', '--verify', '--strict',
                                     '--all-architectures', component], capture_output=True, text=True)
            print('Yoga signature:', rel, 'codesign rc', result.returncode, result.stderr.strip()[:256])
            if result.returncode:
                if (rel.endswith('/loginwindow') and
                        'resource envelope is obsolete (custom omit rules)' in result.stderr):
                    # Report both results for this stock OS bundle. Never re-sign
                    # or relax guest policy, even on a host-only strict warning.
                    baseline = subprocess.run(['/usr/bin/codesign', '--verify', '--all-architectures',
                                               component], capture_output=True, text=True)
                    print('Yoga signature: loginwindow standard verification rc', baseline.returncode,
                          baseline.stderr.strip()[:256])
                    legacy = 'resource envelope is obsolete (custom omit rules)'
                    if cache and (not baseline.returncode or legacy in baseline.stderr):
                        print('::warning::loginwindow bundle resource policy unresolved. '
                              'Pinned OS digest and original TrustCache CDHash matched. '
                              'Runtime launch is unverified.')
                        continue
                raise ValueError('signature verification failed for ' + rel)


def yoga_seed_builder():
    """Use stock watchdogd launch policy on new Data volumes."""
    source = Path('scripts/make-macos-data-seed.py')
    script = source.read_text()
    helper = """
def yoga_watchdog_policy(volume, verify):
    path = volume / 'private/var/db/com.apple.xpc.launchd/disabled.plist'
    # Same first-install layout as sheng 00ba909 BootWatchdogPolicy.c.
    # Leave watchdogd to the OS now that a status provider exists.
    marker = path.with_name('disabled.migrated')
    for parent in path.relative_to(volume).parents:
        if (volume / parent).is_symlink():
            raise SystemExit('Unexpected Data policy directory symlink')
    for item in (path, marker):
        if item.is_symlink() or (item.exists() and (not item.is_file() or item.stat().st_nlink != 1)):
            raise SystemExit('Unexpected Data policy target')
    if marker.exists() and marker.stat().st_size:
        raise SystemExit('Unexpected nonempty launchd migration marker')
    policy = plistlib.loads(path.read_bytes()) if path.exists() else {}
    if not isinstance(policy, dict):
        raise SystemExit('Expected a launchd disabled dictionary')
    if not verify:
        policy.pop('com.apple.watchdogd', None)
        write_root(path, plistlib.dumps(policy, fmt=plistlib.FMT_XML), 0o644)
        if not marker.exists():
            write_root(marker, b'', 0o644)
    for item in (path, marker):
        if not item.is_file():
            raise SystemExit('Missing launchd policy file: ' + item.name)
        info = item.stat()
        if info.st_uid or info.st_gid or info.st_mode & 0o7777 != 0o644 or info.st_nlink != 1:
            raise SystemExit('Wrong launchd policy metadata: ' + item.name)
    if marker.stat().st_size or 'com.apple.watchdogd' in plistlib.loads(path.read_bytes()):
        raise SystemExit('Development launch policy readback failed')
    print('Yoga development Data: stock watchdogd policy and migration marker checked', verify)
"""
    for volume, indent, verify in [('scratch', 12, False), ('mount', 16, True)]:
        anchor = ' ' * indent + f'remove_volume_logs({volume})'
        if script.count(anchor) != 1:
            raise SystemExit('Unexpected seed builder layout')
        script = script.replace(anchor, ' ' * indent + f'yoga_watchdog_policy({volume}, {verify})\n' + anchor)
    anchor = 'def write_root('
    if script.count(anchor) != 1:
        raise SystemExit('Unexpected seed writer layout')
    target = source.with_name('make-yoga-data-seed.py')
    script = script.replace(anchor, helper + '\n' + anchor)
    compile(script, str(target), 'exec')
    target.write_text(script)
    return str(target)


def main(tree, work):
    sys.path.insert(0, str(Path.cwd() / 'scripts'))
    from unixnu.ipsw import decrypt_aea

    with Path('profiles/os/macos-27.3.1-26C91/profile.toml').open('rb') as profile:
        pins = tomllib.load(profile)['root']
    prepare_trust(work)
    windows = []
    for name, component in (('OS', 'OS'), ('SystemOS', 'Cryptex1,SystemOS'), ('App', 'Cryptex1,AppOS')):
        image = fetch(component)
        if image.suffix == '.aea':
            image = decrypt_aea(image)
        with image.open('rb') as data:
            sha256 = hashlib.file_digest(data, 'sha256').hexdigest()
        key = name.lower()
        if sha256 != pins[f'{key}_image_sha256']:
            raise ValueError(f'{name}: IPSW image digest differs from the pinned Yoga profile')
        windows += ['--window', f'{name}={image}:{pins[f"{key}_volume_uuid"]}']
        if name == 'OS':
            system = image

    audit_boot_signatures(system, cache_index((work / 'yoga.trustcache').read_bytes()))
    policies = work / 'yoga-root-policies'
    subprocess.run([sys.executable, str(tree / 'scripts/make-root-policies.py'), '--tree', str(tree),
                    '--output', str(policies), *windows], check=True)
    for name in ('OS', 'SystemOS', 'App'):
        manifest = tree / f'build/verified-root-{name}/manifest.bin'
        shutil.copyfile(manifest, policies / name / manifest.name)

    subprocess.run(['sudo', 'env', 'PYTHONDONTWRITEBYTECODE=1', sys.executable, yoga_seed_builder(), str(system),
                    str(work / 'yoga-data.dbr'), '--gib', '64',
                    '--volume-uuid', 'D6B9737F-DDF2-4D54-B58C-0C465914AA11'], check=True)


if __name__ == '__main__':
    main(*(Path(path).resolve() for path in sys.argv[1:]))
