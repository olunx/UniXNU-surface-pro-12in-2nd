#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The Bluetooth component's adapter with the places of this release's daemon (tools/build-bluetooth-service.py, abi/26C91/bluetooth-adapter.json).

    bluetooth-adapter.py COMPONENT [SLICE]      COMPONENT: UniXNU/QcaBluetooth as tools/build-local.sh pins it
                                                SLICE: the arm64e slice of the release's bluetoothd, where there is one (never in this repository)

Every place the component names is carried over once, nothing of the component is changed in place, and a component that names other places
is refused. With SLICE the component's adapter is run on it: it checks every word it is about to change against what it expects there."""
import importlib
import re
import runpy
import sys
import tempfile
from pathlib import Path

root, component = Path(__file__).resolve().parents[1], Path(sys.argv[1]).resolve()
tool = runpy.run_path(str(root / 'tools/build-bluetooth-service.py'), run_name='test')
before = (component / 'tools/native_macos27.py').read_text()
with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    target = tool['adapted'](component, work / 'component')
    after = (target / 'tools/native_macos27.py').read_text()
    assert (component / 'tools/native_macos27.py').read_text() == before != after
    changed = [(a, b) for a, b in zip(before.splitlines(), after.splitlines()) if a != b]
    blank = lambda line: re.sub(r"0x100[0-9a-f]{6}|'[0-9a-fA-F-]{36,64}'", '*', line)
    assert len(before.splitlines()) == len(after.splitlines()) and all(blank(a) == blank(b) for a, b in changed) and len(changed) > 60
    other = work / 'other'
    (other / 'tools').mkdir(parents=True)
    (other / 'tools/native_macos27.py').write_text(before + 'ONE_MORE = 0x100123450\n')
    try:
        tool['adapted'](other, work / 'refused')
    except (KeyError, ValueError):
        pass
    else:
        raise SystemExit('a component that names another place was accepted')
    said = 'not run on the daemon: no slice given'
    if len(sys.argv) > 2:
        sys.path.insert(0, str(target / 'tools'))
        native = importlib.import_module('native_macos27')
        report = native.NativeImage(sys.argv[2]).vendor_routing().volatile_root_keys().h4_shutdown().capability_adapter().report()
        assert report['adapter_ready'] and len(report['patches']) == 52 and int(report['cave_end'], 16) < int('100b30000', 16)
        assert '0x61,0xe6,0x6c,0x3c' in native.layout_header()
        said = f'{len(report["patches"])} changes, each where the component expects it'
print(f'PASS: Bluetooth service for this release: {len(changed)} lines of the adapter carried over; {said}')
