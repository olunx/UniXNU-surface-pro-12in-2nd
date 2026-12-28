#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Give the framework's checkout the description of macOS 27.3.1 (26C91), which it does not have at the revision this port pins.

    add-os-profile.py UNIXNU [--tables DIR]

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
    'systemos_volume_uuid': '',                             # tools/read-new-system.py
    'systemos_image_sha256': 'fb1c25bc24936addb7dbf524db6d57fb552abf5fdb4598d2631bbd28d5d2c4fc',
    'app_volume_uuid': '',                                  # tools/read-new-system.py
    'app_image_sha256': 'dce4486e4d8e380b32fff4500e10c60cd97ede2dccfa8a5e2b63f7a85d31a326',
}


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
    now = tomllib.loads(text)
    if now['root'] != ROOT or (now['ipsw']['version'], now['ipsw']['build']) != (VERSION, BUILD):
        raise SystemExit('the converted description does not read back as written')
    return text


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('unixnu', type=Path)
    parser.add_argument('--tables', type=Path, default=Path(__file__).resolve().parents[1] / 'abi' / BUILD)
    args = parser.parse_args()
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
