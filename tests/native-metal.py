#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Do the pieces that choose the native Metal plugin name the same things?

The kernel publishes a bundle name and a class name for metal:1; the build script checks the bundle against the same two
and builds one pinned revision without a830-direct; the start under test names metal:1 in its list and no menu entry does; the note in
patches/native-metal names the revision the script builds. Host only; nothing is built here.

    python3 tests/native-metal.py
"""
import importlib.util
from pathlib import Path
import re
import tomllib

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('build_native_metal', root / 'tools/build-native-metal.py')
tool = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tool)

kernel = (root / 'package/yoga-usb/YogaAdrenoRuntime.cpp').read_text()
name = re.search(r'setProperty\("MetalPluginName", nativeMetal \? "(\w+)" : "(\w+)"\)', kernel)
cls = re.search(r'setProperty\("MetalPluginClassName", nativeMetal \? "(\w+)" : "(\w+)"\)', kernel)
assert name and cls, 'the kernel no longer chooses the plugin by the switch'
assert (name[1], cls[1]) == (tool.PLUGIN_NAME, tool.PLUGIN_CLASS), (name[1], cls[1])
assert (name[2], cls[2]) == ('NativeAdrenoMetal', 'NativeAdrenoMetalDevice'), 'the everyday plugin\'s names changed'
assert 'surfaceSwitch("metal") == 1u' in kernel, 'only the value 1 chooses the native plugin'
assert tool.BUNDLE == tool.PLUGIN_NAME + '.bundle'

assert re.fullmatch(r'[0-9a-f]{40}', tool.PIN['commit']) and tool.PIN['repository'].endswith('olunx/NativeMetal.git')
source = (root / 'tools/build-native-metal.py').read_text()
assert "NM_FFI_FEATURES=''" in source and "record.get('ffi_features') != 'none'" in source, 'the build must leave a830-direct out and check it'
note = (root / 'patches/native-metal/README.md').read_text()
assert tool.PIN['commit'] in note, 'patches/native-metal/README.md names another revision than the build script'

menu = tomllib.loads((root / 'boot-menu.toml').read_text())['variant']
# Since 2026-12-29 the start under test (no key) names it, in its own list; since 2026-12-31 (three builds on the device with nothing
# garbled, the owner: everything tested goes into the everyday entry) the everyday entry does too, once and in its list.
with_metal = [v['id'] for v in menu if any('metal:1' in a or 'surface-metal=1' in a for a in v.get('add', []))]
assert with_metal == ['day'] and [v['id'] for v in menu] == ['day'] and sum('metal:1' in a for a in menu[0]['add']) == 1 and menu[0]['add'][0].startswith('surface-on='), with_metal
board = tomllib.loads((root / 'board.toml').read_text())['payload']['kernel_args']
assert sum('metal:1' in a for a in board) == 1 and [a for a in board if 'metal:1' in a][0].startswith('surface-on=') and not any('surface-metal' in a for a in board), 'the start under test names the native plugin once, in its list'
local = (root / 'tools/build-local.sh').read_text()
assert '--native-metal "$WORK/cache/native-metal"' in local
# Built after the Turnip plugin, whose steps bring the tools it needs. Both entries draw with it now, so a build where it fails ends, and one
# that leaves it out on purpose is refused while a list asks for it.
addon = (root / 'tools/build-surface-gpu-addon-ci.py').read_text()
assert addon.index('build_plugin(tree, plugin)') < addon.index('tools/build-native-metal.py\'') < addon.index("script('make-gpu-addon.py'") and "sys.exit('the native Metal plugin was NOT built" in addon and 'WARNING: the native Metal plugin' not in addon
assert 'SURFACE_NATIVE_METAL=0 leaves the native Metal plugin out, and the menu entries ask for it' in local
print(f'PASS: native Metal is in the list of the start under test and in the everyday entry, a build without it ends, bundle {tool.BUNDLE}, class {tool.PLUGIN_CLASS}, revision {tool.PIN["commit"][:7]} without a830-direct')
