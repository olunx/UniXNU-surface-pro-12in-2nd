#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One macOS release everywhere: the profile that is made for the framework, the disk tool, the trust caches, the tables and board.toml name the
same system, and the disk tool refuses a disk with another one. Argument: the framework's checkout (as it is pinned)."""
import json
import re
import runpy
import struct
import sys
import tomllib
from pathlib import Path

root = Path(__file__).resolve().parents[1]
profile, disk = (runpy.run_path(str(root / 'tools' / f), run_name='test') for f in ('add-os-profile.py', 'make-surface-usb-disk.py'))
board = tomllib.loads((root / 'board.toml').read_text())
assert board['board']['os_profile'] == profile['NEW'] and list(board['package']['defconfig']) == [profile['NEW']] and board['payload']['runtime']['build'] == profile['BUILD']
windows = {name: digest for name, _, digest in disk['WINDOWS']}
assert windows == {'OS': profile['ROOT']['os_image_sha256'], 'SystemOS': profile['ROOT']['systemos_image_sha256'], 'App': profile['ROOT']['app_image_sha256']}
display = (root / 'scripts/build-yoga-display.py').read_text()
assert f"BUILD, KERNELCACHE = '{profile['BUILD']}', '{profile['KERNELCACHE']}'" in display
bundles = {re.search(r"TRUST_SHA256 = '([0-9a-f]{64})'", (root / 'tools' / f).read_text())[1] for f in ('pack-stage1-esp.py', 'build-yoga-gpu-addon-ci.py')}
assert len(bundles) == 1

def header(digests):
    out = bytearray(disk['HEADER_SIZE'])
    struct.pack_into('<8sIIQ', out, 0, b'SHNGROOT', 1, len(digests), 1 << 30)
    for index, (name, digest) in enumerate(digests.items()):
        struct.pack_into('<32sQQII32s40x', out, 24 + 128 * index, name.encode(), index << 20, 1 << 20, 512, 1, bytes.fromhex(digest))
    return bytes(out)

disk['check_system'](header(windows))
for other in ({**windows, 'OS': '40d8282eb8650da9b4d7437a981764c48d47ee4bdc5b8b362248f25ecbce0e70'}, {'OS': windows['OS']}, {}):
    try:
        disk['check_system'](header(other))
    except disk['Refused']:
        continue
    raise SystemExit('a disk with another system was accepted')

pending = [key for key, value in profile['ROOT'].items() if not value]
tables = root / 'abi' / profile['BUILD']
if pending or bundles == {'002db2e6ee9000c891bad43247bfa9c55ad6d3b2ee62e6c0b9e1965e78926da6'} or not tables.is_dir() or not any(tables.glob('*.json')):
    raise SystemExit(f'NOT READY TO BUILD: tools/read-new-system.py has not been run for {profile["BUILD"]} yet (volume numbers {pending}, trust bundle, tables)')
for name in ('legacy-display', 'software-aes', 'net-ether', 'hid-device', 'hid-event', 'ioaccelerator-base-abi'):
    assert json.loads((tables / f'{name}-{profile["BUILD"]}.json').read_text())['kernelcache_sha256'] == profile['KERNELCACHE'], name
# The prelink step's reviewed pointers. Without FairPlay's two the step ends; without AMFI's it does not, and the system panics as launchd starts.
pointers = json.loads((tables / f'fileset-{profile["BUILD"]}-symbols.json').read_text())
assert pointers['inputs'] == {'kernelcache_sha256': profile['KERNELCACHE'], 'entry': 'com.apple.kernel'}
assert sorted((s['native_symbol'], s.get('addend', 0)) for s in pointers['sites']) == [('_ipc_kernel_map', 4), ('_kernel_map', 4), ('_unixnu_kernel_stack_shift', 0)]
assert len({s['site'] for s in pointers['sites']}) == 3 and all(s['evidence'] for s in pointers['sites'])
for recipe in ('tools/build-local.sh', '.github/workflows/stage1-kernel.yml'):
    lines = (root / recipe).read_text()
    assert 0 < lines.index('./unixnu fetch\n') < lines.index('--pointers\n') < lines.index('./unixnu build prelink'), recipe
if len(sys.argv) > 1:
    source = (Path(sys.argv[1]) / 'profiles/os' / profile['OLD'] / 'profile.toml').read_text()
    made = tomllib.loads(profile['convert'](source))
    assert made['payload']['adt']['root_match_volume_uuid'] == profile['ROOT']['os_volume_uuid']
    # Apple's driver for USB sound (a display's speakers and microphone) is in the image, and what would bring the rest of an Apple machine stays out.
    assert set(profile['USB']) <= set(made['kernel']['prelink']['roots']) and {'!com.apple.driver.AppleOnboardSerial', '!com.apple.driver.AppleSMC', '!com.apple.driver.AppleSEPManager'} <= set(made['kernel']['prelink']['roots'])
print(f'PASS: one system everywhere: macOS {profile["VERSION"]} ({profile["BUILD"]}); a disk with another one is refused')
