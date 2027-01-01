#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Give the framework's checkout the description of macOS 27.3.1 (26C91), which it does not have at the revision this port pins.

    add-os-profile.py UNIXNU [--tables DIR]
    add-os-profile.py UNIXNU --pointers        once the framework has fetched its components: the prelink step's reviewed pointers

Apple's kernel of 27.3.1 is the one of 27.3 (26C62), and that differs from the beta this port started with (26C5035r) in where things
are, not in what they are. So the framework's own description of 26C5035r is taken as it stands in the checkout, its kernel patches with
it, and only what names the release is put in: the image's address, checksums, volume numbers and one address in the kernel collection.
Each of them must be found exactly as often as here, so that a framework that has changed is seen and not half converted.

Where the values are from. The checksums of the images, of the collection and the trust caches: pins/apple.lock.toml and
kernel-build.lock.toml of yzddmr6/onepluspad-2pro-macos (BSD-2-Clause-Patent, commit 5b9963c), whose values for 26C5035r and 26C62 are the
same as the framework's and myendless1/UniXNU's for those two. The number of the system volume: mzakamin-hub/UniXNU-iceland. The numbers of
the other two volumes and the tables: tools/read-new-system.py, from the owner's own image. The build checks all of them against the image.
"""
import argparse
import json
import re
import shutil
import sys
import tomllib
from pathlib import Path

OLD, NEW = 'macos-27.3-26C5035r', 'macos-27.3.1-26C91'
VERSION, BUILD = '27.3.1', '26C91'
URL = 'https://updates.cdn-apple.com/2026FallFCS/b4fd2908-58c9-4027-b19b-0a631089ba22/UniversalMac_27.3.1_26C91_Restore.ipsw'
KERNELCACHE = '0c825660283362c6cfaf03a042f4d3e819d1c83d75b9d8fef980db0965157b87'
AMFI = 'com.apple.driver.AppleMobileFileIntegrity=0xfffffe00098497a8'
ROOT = {
    'os_volume_uuid': 'F0E48403-5DA1-4FCB-9A47-9ECA8B7D9D5A',
    'os_image_sha256': 'efda5932e82e16be774cc93f6fb75072dfc8033f44f2c4a7bcfd0ebc90679f02',
    'systemos_volume_uuid': '5D539B86-239C-47DB-AF3B-814AC7D54482',
    'systemos_image_sha256': 'fb1c25bc24936addb7dbf524db6d57fb552abf5fdb4598d2631bbd28d5d2c4fc',
    'app_volume_uuid': '8954AB8F-1EC7-4520-B41C-D1739B3E5597',
    'app_image_sha256': 'dce4486e4d8e380b32fff4500e10c60cd97ede2dccfa8a5e2b63f7a85d31a326',
}

# Apple's own drivers for what is plugged into USB and is no disk, camera or input device (2027-01-01, build 41acc4f on the device: the owner's
# display gave its camera, and neither its speakers nor its microphone: the driver for USB sound was not in the image, and there is no
# second collection on this system to load one from). With these seven the image has eleven more, their own dependencies with them
# (IOAudioFamily, usb.cdc, usb.networking, usb.serial): sound, and the network plugs of docks. None of them needs a name this kernel lacks.
# onepluspad-2pro-macos (github.com/yzddmr6, 1.0.0, 4c19514f) keeps the sound driver in its collection too (kernel/config/desktop-kc-keep.txt).
USB = ['com.apple.driver.AppleUSBAudio', 'com.apple.driver.usb.cdc.ncm', 'com.apple.driver.usb.cdc.ecm', 'com.apple.driver.usb.cdc.acm',
       'com.apple.driver.usb.realtek8153patcher', 'com.apple.driver.usb.ethernet.asix', 'com.apple.driver.usb.AppleUSBHostiOSDevice']


def swap(text, old, new, times):
    if text.count(old) != times:
        raise SystemExit(f'the framework has {old!r} {text.count(old)} times where {times} were expected: its description of {OLD} has changed')
    return text.replace(old, new)


def convert(text):
    was = tomllib.loads(text)
    text = swap(text, f'"name" = "{OLD}"', f'"name" = "{NEW}"', 1)
    text = swap(text, was['ipsw']['url'], URL, 1)
    text = swap(text, '"version" = "27.3"', f'"version" = "{VERSION}"', 1)
    text = swap(text, '"build" = "26C5035r"', f'"build" = "{BUILD}"', 1)
    text = swap(text, was['kernel']['prelink']['kernelcache_sha256'], KERNELCACHE, 1)
    text = swap(text, was['kernel']['prelink']['early_security_init'], AMFI, 1)
    text = swap(text, was['root']['os_volume_uuid'], ROOT['os_volume_uuid'], 4)
    for key, value in ROOT.items():
        if key != 'os_volume_uuid':
            text = swap(text, was['root'][key], value, 1)
    first = '"!com.apple.driver.AppleOnboardSerial"'
    text = swap(text, first, ', '.join(f'"{name}"' for name in USB) + ', ' + first, 1)
    now = tomllib.loads(text)
    if sorted(now['kernel']['prelink']['roots']) != sorted(was['kernel']['prelink']['roots'] + USB) or len(set(now['kernel']['prelink']['roots'])) != len(now['kernel']['prelink']['roots']):
        raise SystemExit('the drivers for USB sound and network are not in the image once each: the framework\'s list has changed')
    if now['root'] != ROOT or (now['ipsw']['version'], now['ipsw']['build']) != (VERSION, BUILD):
        raise SystemExit('the converted description does not read back as written')
    return text


def pointers(framework, tables):
    """XnuPrelink pairs an extension's pointers into the kernel by name. Three are reviewed one by one, per release: two of FairPlay's that
    point into the middle of a variable, without which the step ends (2026-12-28), and AMFI's page shift, without which it does not end:
    the system then panics when it starts launchd. So the list for the release must be there, and have what the old one has."""
    fixtures = framework / 'kits/XnuPrelink/fixtures'
    old, table = fixtures / f'fileset-{OLD.rsplit("-", 1)[1]}-symbols.json', tables / f'fileset-{BUILD}-symbols.json'
    if not old.is_file():
        raise SystemExit(f'{old} is missing: the framework has not fetched its components, or keeps the reviewed pointers elsewhere')
    was, now = json.loads(old.read_text()), json.loads(table.read_text())

    def kinds(record):
        return sorted((s['native_symbol'], s.get('addend', 0)) for s in record['sites'])
    if now['inputs'] != {'kernelcache_sha256': KERNELCACHE, 'entry': 'com.apple.kernel'}:
        raise SystemExit(f'{table} is of another kernel collection')
    if kinds(was) != kinds(now) or set(was) != set(now):
        raise SystemExit(f'the framework has other reviewed pointers for {OLD} than {table.name}: tools/read-new-system.py has to run again')
    target = fixtures / table.name
    if target.exists() and json.loads(target.read_text())['inputs'] != now['inputs']:
        raise SystemExit(f'{target} is of another kernel collection')
    shutil.copyfile(table, target)
    print(f'{NEW}: {len(now["sites"])} reviewed pointers for the prelink step')


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('unixnu', type=Path)
    parser.add_argument('--tables', type=Path, default=Path(__file__).resolve().parents[1] / 'abi' / BUILD)
    parser.add_argument('--pointers', action='store_true', help='only the prelink step\'s reviewed pointers')
    args = parser.parse_args()
    if args.pointers:
        return pointers(args.unixnu, args.tables)
    missing = [key for key, value in ROOT.items() if not value]
    if missing:
        raise SystemExit(f'not known yet: {", ".join(missing)} (tools/read-new-system.py)')
    source, target = args.unixnu / 'profiles/os' / OLD, args.unixnu / 'profiles/os' / NEW
    text = convert((source / 'profile.toml').read_text())
    shutil.rmtree(target, ignore_errors=True)
    shutil.copytree(source, target)
    (target / 'profile.toml').write_text(text)

    # The components say which systems they were made for; what holds for 26C5035r holds here, the interfaces are the same.
    path = args.unixnu / 'components.toml'
    text = path.read_text()
    if f'"{NEW}"' not in text:
        text = re.sub(rf'^(os_abi = \[.*"{re.escape(OLD)}")', rf'\1, "{NEW}"', text, flags=re.M)
        path.write_text(text)
    if tomllib.loads(text) and text.count(f'"{NEW}"') != text.count(f'"{OLD}"'):
        raise SystemExit('components.toml names the present system outside the lists this tool knows')

    # The GPU's kernel class: the framework's builder knows macOS by the one build number.
    path = args.unixnu / 'scripts/build-adreno740-accelerator.py'
    text = path.read_text()
    if BUILD not in text:
        path.write_text(swap(text, "BUILD == '26C5035r'", f"BUILD in ('26C5035r', '{BUILD}')", 2))
    table = args.tables / f'ioaccelerator-base-abi-{BUILD}.json'
    if json.loads(table.read_text())['kernelcache_sha256'] != KERNELCACHE:
        raise SystemExit(f'{table} is of another kernel collection')
    shutil.copyfile(table, args.unixnu / 'scripts/data' / table.name)
    print(f'{NEW}: made from {OLD}, {len(list((target / "patches/xnu-12377").glob("*.patch")))} kernel patches unchanged')


if __name__ == '__main__':
    sys.exit(main())
