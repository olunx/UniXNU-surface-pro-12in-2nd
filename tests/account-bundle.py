#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/add-macos-account.py without a Mac: the generated seed builder, the language it writes, and the bundle with the Data volume
replaced, checked with the disk tool's own bundle check. Usage: tests/account-bundle.py <UniXNU checkout>"""
import ast
import hashlib
import json
import os
import plistlib
from pathlib import Path
import runpy
import shutil
import sys
import tempfile
import zipfile

root = Path(__file__).resolve().parents[1]
upstream = Path(sys.argv[1]).resolve() / 'scripts/make-macos-data-seed.py'
tool = runpy.run_path(str(root / 'tools/add-macos-account.py'))
disk = runpy.run_path(str(root / 'tools/make-surface-usb-disk.py'))
here = os.getcwd()
with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    (work / 'UniXNU/scripts').mkdir(parents=True)
    shutil.copyfile(upstream, work / 'UniXNU/scripts' / upstream.name)
    tool['seed_builder'].__globals__['FRAMEWORK'] = work / 'UniXNU'
    text = tool['seed_builder']('zh-Hans-CN', 'zh_CN').read_text()
    os.chdir(here)
    order = [text.index(x) for x in ('add_auto_login(scratch,', 'yoga_watchdog_policy(scratch, False)', 'surface_language(scratch)\n',
                                     'remove_volume_logs(scratch)', 'with new_volume(raw,')]
    assert order == sorted(order)
    module = ast.parse(text)
    module.body = [n for n in module.body if isinstance(n, ast.FunctionDef) and n.name in ('surface_language', 'write_root')]
    calls = []
    context = dict(os=type('os', (), dict(chown=lambda *a: calls.append(a[1:]))), plistlib=plistlib, LANGUAGE='zh-Hans-CN', LOCALE='zh_CN')
    exec(compile(module, 'seed', 'exec'), context)
    prefs = work / 'volume/Library/Preferences/.GlobalPreferences.plist'
    prefs.parent.mkdir(parents=True)
    prefs.write_bytes(plistlib.dumps({'kept': 1}))
    context['surface_language'](work / 'volume')
    assert plistlib.loads(prefs.read_bytes()) == {'kept': 1, 'AppleLanguages': ['zh-Hans-CN', 'en-US'], 'AppleLocale': 'zh_CN'}
    assert calls == [(0, 0)]

    seed_name = tool['SEED']
    menu = 'args = "-v a=1"\nargs = "-v a=2"\n'
    files = {seed_name: b'DBRDISK1' + bytes(5000), 'esp/EFI/UniXNU/unixnu.toml': menu.encode(), 'FONT-NOTICE.txt': b'x'}
    manifest = dict(usb_root_extent_required=True, boot_args='-v a=1', boot_args_variants={'b': '-v a=2'},
                    files={n: len(d) for n, d in files.items()}, sha256={n: hashlib.sha256(d).hexdigest() for n, d in files.items()})
    old, new, seed = work / 'old.zip', work / 'new.zip', work / 'seed.dbr'
    with zipfile.ZipFile(old, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('manifest.json', json.dumps(manifest))
        for name, data in files.items():
            z.writestr(name, data)
    seed.write_bytes(b'DBRDISK1' + os.urandom(9000))
    tool['replace_seed'](old, seed, new)
    assert new.stat().st_mode & 0o777 == 0o600
    (work / 'scratch').mkdir()
    checked = disk['check_bundle'](disk['open_bundle'](new, work / 'scratch'))
    assert checked[1][seed_name] == hashlib.sha256(seed.read_bytes()).hexdigest() and len(checked[1]) == 2
    with zipfile.ZipFile(new) as z:
        assert sorted(z.namelist()) == sorted(['manifest.json', *files]) and z.read(seed_name) == seed.read_bytes()
        assert z.read('esp/EFI/UniXNU/unixnu.toml') == menu.encode()
print('PASS: account seed builder, language preferences and replaced bundle')
