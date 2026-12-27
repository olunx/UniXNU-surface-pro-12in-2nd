#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Before a long build: does every menu entry fit the 1023 characters DarwinBoot and the kernel hold, with what the packing and the disk tool add, and does
the switch list read as package/yoga-usb/SurfaceSwitch.h does? Python 3.11 or later."""
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import tomllib

root = Path(__file__).resolve().parents[1]
disk = runpy.run_path(str(root / 'tools/make-surface-usb-disk.py'))
main = ' '.join(tomllib.loads((root / 'board.toml').read_text())['payload']['kernel_args']) + ' native-source-storage=1 yoga-usb-root=1'
big = {n: (10 ** 9 - 1, 10 ** 9 - 1) for n in range(1, 6)}                    # nine digits, more than a 400 GB offset has
added = len(' ' + disk['storage_arguments'](big, (10 ** 9 - 1) * 512, '0' * 32)) + len(' rtc=1798000000')   # the boot program's (patch-darwinboot-el2.py), dropped without room
longest = (0, '')
# The packing refuses an id that is no identifier, at the end of the build; the menu's number keys count the entries, the main one first.
for number, variant in enumerate(tomllib.loads((root / 'boot-menu.toml').read_text())['variant'], 2):
    assert variant['id'].isidentifier(), variant['id']
    assert variant['title'].startswith(f'{number}  ' if number < 10 else '-  '), variant['title']
for variant in [{'id': 'xnu'}] + tomllib.loads((root / 'boot-menu.toml').read_text())['variant']:
    drop = set(variant.get('remove', []))
    line = [a for a in main.split() if a.lstrip('-').split('=', 1)[0] not in drop] + variant.get('add', []) + ['surface-entry=' + variant['id']]
    assert sum(a.startswith('surface-on=') for a in line) <= 1, variant['id']          # one list: the first is the one that is read
    size = len(' '.join(line)) + added
    longest = max(longest, (size, variant['id']))
    assert size <= 1023, f'{variant["id"]}: {size} characters, 1023 fit'
CODE = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
static std::string line;
static bool find(const char *name, std::string *out) { const std::string k = " " + std::string(name) + "="; const size_t at = (" " + line).find(k);
    if (at == std::string::npos) return false; const std::string s = " " + line + " "; *out = s.substr(at + k.size(), s.find(' ', at + k.size()) - at - k.size()); return true; }
extern "C" bool PE_parse_boot_argn(const char *n, void *v, unsigned) { std::string s; if (!find(n, &s)) return false; *(unsigned *)v = atoi(s.c_str()); return true; }
extern "C" bool PE_parse_boot_arg_str(const char *n, char *v, unsigned size) { std::string s; if (!find(n, &s) || s.size() >= size) return false; strcpy(v, s.c_str()); return true; }
#include "SurfaceSwitch.h"
int main(int argc, char **argv) { line = argv[1]; for (int i = 2; i < argc; ++i) printf("%u ", surfaceSwitch(argv[i])); }
'''
with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    (work / 'pexpert').mkdir()
    (work / 'pexpert/pexpert.h').touch()
    (work / 'main.cpp').write_text(CODE)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-I', str(work), '-I', str(root / 'package/yoga-usb'), str(work / 'main.cpp'), '-o', str(work / 'main')], check=True)

    def ask(line, *names):
        return subprocess.check_output([str(work / 'main'), line, *names], text=True).split()

    entry = {v['id']: ' '.join(v.get('add', [])) for v in tomllib.loads((root / 'boot-menu.toml').read_text())['variant']}
    names = ('perf', 'wifi', 'bt', 'probe', 'ufs', '5g')
    assert ask(entry['quiet'], *names) == ['0', '0', '0', '0', '0', '0'] and ask(main, *names) == ['0', '4', '0', '0', '0', '3']
    # Round 85: the main entry is the everyday one with 5G, Wi-Fi and sound; the ways back have none of them.
    # 2026-12-25: what has not run on the device is not in the main entry (it is what the installer puts on the internal disk): the
    # processor's speed by load and the external display are the entry "tune", which is the main entry with those two.
    # 2026-12-26: "tune" restarted the machine twice; the display's part is an entry of its own, the speed's part is in none.
    assert ask(main, 'dp') == ['0'] and ask(entry['quiet'], 'dp', 'perf') == ['0', '0']
    assert ask(entry['look'], 'perf', 'dp', 'wifi', '5g', 'audio') == ['4', '0', '4', '3', '9']          # only looks
    # Branch native-metal: one entry names the native Metal plugin; it is the main entry otherwise, and no other entry asks for it.
    assert ask(entry['metal'], 'metal', 'wifi', '5g', 'audio', 'perf', 'dp') == ['1', '4', '3', '9', '0', '0']
    assert ask(main, 'metal') == ['0'] and all(ask(line, 'metal') == ['0'] for name, line in entry.items() if name != 'metal')
    assert ask(main, 'wifi-ref', 'audio', 'wifi') == ['0', '9', '4'] and ask(entry['plain'], 'wifi-ref', 'audio') == ['0', '0']
    assert 'surface-on' in tomllib.loads((root / 'boot-menu.toml').read_text())['variant'][1]['remove'] and ask(entry['quiet'], 'wifi', 'audio', '5g') == ['0', '0', '0']
    assert ask('surface-on=wifi-ref', 'wifi', 'wifi-ref') == ['0', '1'] and ask('surface-wifi-ref=0 surface-on=wifi-ref,wifi:4', 'wifi-ref', 'wifi') == ['0', '4']
    # A data connection, and one when roaming, only where the entry's title says so.
    for name, line in entry.items():
        assert ask(line, '5g')[0] == {'look': '3', 'camera': '3', 'account': '3', 'metal': '3', 'cellold': '3', 'modemlook': '2', 'modemroam': '4'}.get(name, '0'), name
    # 2026-12-27: the cameras for macOS are in their own entry and nowhere else.
    assert ask(entry['camera'], 'camera', 'wifi', 'audio', 'perf') == ['1', '4', '9', '0'] and ask(main, 'camera') == ['0'] and ask(entry['look'], 'camera') == ['0']
    # 2026-12-27: the entry under test names its switches without a number (that is 1) for room; what it tries is in no other entry.
    assert ask(entry['camera'], '5gx', 'loc', 'turn', 'id') == ['1', '1', '0', '0']
    for name in ('look', 'quiet', 'plain'):
        assert ask(entry[name], 'camera', '5gx', 'loc', 'turn', 'id') == ['0', '0', '0', '0', '0'], name
    assert ask(main, '5gx', 'loc', 'turn', 'id') == ['0', '0', '0', '0']
    # The machine's own identity changes what the kernel makes its NVRAM from, before anything else runs: an entry of its own, which is the
    # everyday entry with that switch and nothing else under test, so that a start that fails there takes no other trial with it.
    assert ask(entry['account'], 'id', 'wifi', '5g', 'audio', 'camera', '5gx', 'loc', 'perf') == ['1', '4', '3', '9', '0', '0', '0', '0']
    assert entry['account'] == main.split('surface-on=')[1].split()[0].join(['surface-on=', ',id'])
    assert ask('surface-on=ufs', *names) == ['0', '0', '0', '0', '1', '0'] and ask('-v', *names) == ['0'] * 6
    names = ('cover', 'touch', 'perf', 'wifi', 'bt', 'probe', 'ufs', '5g')
    assert ask('surface-on=covers,cov,wifi:x,perf:2 surface-bt=1 surface-touch=0', *names) == ['0', '0', '2', '0', '1', '0', '0', '0']
print(f'PASS: boot arguments, longest {longest[1]} with {longest[0]} of 1023')
