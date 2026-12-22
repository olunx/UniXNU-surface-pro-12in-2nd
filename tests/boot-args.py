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
added = len(' ' + disk['storage_arguments'](big, (10 ** 9 - 1) * 512, '0' * 32))
longest = (0, '')
for variant in [{'id': 'xnu'}] + tomllib.loads((root / 'boot-menu.toml').read_text())['variant']:
    drop = set(variant.get('remove', []))
    line = [a for a in main.split() if a.lstrip('-').split('=', 1)[0] not in drop] + variant.get('add', []) + ['surface-entry=' + variant['id']]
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
    names = ('cover', 'touch', 'perf', 'wifi', 'bt', 'probe', 'ufs')
    assert ask(entry['all'], *names) == ['1', '1', '1', '3', '1', '1', '0'] and ask(entry['wifi'], *names) == ['0', '0', '0', '3', '1', '0', '0']
    assert ask(entry['ufs'], *names) == ['0'] * 6 + ['1'] and ask('-v', *names) == ['0'] * 7
    assert ask('surface-on=covers,cov,wifi:x,perf:2 surface-bt=1 surface-touch=0', *names) == ['0', '0', '2', '0', '1', '0', '0']
print(f'PASS: boot arguments, longest {longest[1]} with {longest[0]} of 1023')
