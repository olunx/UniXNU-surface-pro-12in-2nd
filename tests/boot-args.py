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
    # The packing adds the entry's name to every entry but the main one (tools/pack-stage1-esp.py).
    line = [a for a in main.split() if a.lstrip('-').split('=', 1)[0] not in drop] + variant.get('add', []) + (['surface-entry=' + variant['id']] if variant['id'] != 'xnu' else [])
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
    menu = tomllib.loads((root / 'boot-menu.toml').read_text())
    names = ('perf', 'wifi', 'bt', 'probe', 'ufs', '5g')
    # 2026-12-27, the owner: no key is everything under test, key 2 the everyday start and the way back, key 3 Windows; nothing else.
    # 2026-12-28 to 29 there was one entry more, native Metal on the everyday start; it ran, and is a switch of the start under test now.
    assert [v['id'] for v in menu['variant']] == ['day'] and menu['windows'].startswith('3  ') and menu['variant'][0]['remove'] == ['surface-on']
    day = entry['day']
    assert day == 'surface-on=wifi:4,5g:3,audio:9,id,perf:6,metal:1' and ask(day, *names) == ['6', '4', '0', '0', '0', '3'] and ask(day, 'audio', 'wifi-ref', 'dp') == ['9', '0', '0']
    # The everyday start has nothing that has not run on the device: none of the switches under test. AirDrop ran (build 8d4626a, files both
    # ways) and is every day's since: the entry leaves awdl=1 in; the entry for native Metal has no room for it.
    # 5gx and id ran on the device (build aa133c7) and are in both; perf:6 is the governor on this chip's own speed controller.
    # vol and perf:6 ran there too (build e40043d, boots 46 and 47).
    # The cameras, both volume buttons, the on-screen keyboard, the screen stopped over a sleep and the disk's new way of reading ran on
    # build 4ee52ed: they are what the drivers do by default now, named in no entry (the list of the start under test lost 9 characters).
    # 2026-12-31: the sensors, the other port's fast lanes, level 3 of the sleep, 6 GHz, both volume buttons and 5G's name ran and are the
    # drivers' defaults, named in no list (a name would be 0 here: the list has it not); native Metal is every day's by its name. What is
    # under test is in the start without a key alone: dp:5 (stages 1 and 2 ran on builds fc58fa2 and 166b8a6, stage 3, the test picture,
    # on build 82584c4, stage 4's two parts on builds 8f9c9e2 and 47be918; stage 5, the display as a second screen of macOS, on 85d1f10 to 41acc4f).
    # 2027-01-01: that ran, so it is the drivers' default too, the other port under macOS's own USB driver with it. Both lists are the same now.
    every_day, by_default = ('id', 'metal'), ('nap', 'ss', 'sens', 'vol', '5gx', 'wifi6', 'x', 'dp', 'ua')
    assert ask(day, *every_day) == ['1'] * 2 and ask(day, 'camera') == ['0'] and 'awdl' not in day and 'awdl=1' in main.split()
    assert ask(day, *by_default) == ['0'] * 9 and ask(main, *by_default) == ['0'] * 9
    source = {n: (root / 'package/yoga-usb' / n).read_text() for n in ('SurfaceAudio.cpp', 'SurfaceUsbInput.cpp', 'SurfaceSleep.cpp', 'SurfaceModem.cpp')}
    assert 'surfaceSwitch("sens", 1) == 1u' in source['SurfaceAudio.cpp'] and '!surfaceSwitch("sens", 1)' in source['SurfaceAudio.cpp'] and 'surfaceSwitch("sens")' not in source['SurfaceAudio.cpp']
    assert 'surfaceSwitch("dp", 5)' in (root / 'package/yoga-usb/SurfaceDp.cpp').read_text() and 'surfaceSwitch("ua", surfaceSwitch("dp", 5) >= 5u ? 1u : 0u)' in source['SurfaceUsbInput.cpp']
    assert not any('surfaceSwitch("dp")' in f.read_text() for f in (root / 'package/yoga-usb').glob('*.cpp'))
    assert 'surface_screen_sizes < 0 ? !PE_parse_boot_argn("surface-entry"' in (root / 'package/yoga-usb/SurfaceExternalDisplay.cpp').read_text()
    assert 'surfaceSwitch("ss", 1) == 1u' in source['SurfaceUsbInput.cpp'] and 'surfaceSwitch("5gx", 1) == 1u' in source['SurfaceModem.cpp']
    assert source['SurfaceSleep.cpp'].count('surface_switch_get("nap", 1u)') == 2 and 'surface_switch_get("vol", 1u)' in source['SurfaceSleep.cpp'] and '"nap", 0u' not in source['SurfaceSleep.cpp']
    assert 'surface_switch_get("wifi6", 1) != 0u' in (root / 'scripts/surface-wifi-net.py').read_text()
    # The looks of the start without a key stay there: an entry of the menu (surface-entry=) runs neither the GPU's self-check nor the plugin's log.
    looks = (root / 'tools/build-wifi-log.py').read_text()
    assert looks.count('in *surface-entry=*) ;; *metal:1*)') == 2 and looks.count('in *metal:1*)') == 0
    # The start without a key: the everyday ones, and every switch under test, each by its own name (surface-<name>=0 leaves one
    # out without a rebuild), and AirDrop's own argument. No switch for what is not written yet.
    assert main.split('surface-on=')[1].split()[0] == 'wifi:4,5g:3,audio:9,id,perf:6,metal:1' and ' awdl=1 ' in f' {main} '
    assert ask(main, *names) == ['6', '4', '0', '0', '0', '3'] and ask(main, *every_day, 'audio') == ['1', '1', '9'] and ask(main + ' surface-metal=0 surface-dp=1', 'metal', 'dp') == ['0', '1']
    assert ask(main + ' surface-perf=0', 'perf') == ['0'] and ask(main, 'peek') == ['0'] and ask(main + ' surface-peek=1', 'peek') == ['1'] and ask(day, 'peek') == ['0']
    assert ask(main + ' surface-nap=0 surface-vol=3', 'nap', 'vol') == ['0', '3'] and ask(main + ' surface-nap=2 surface-sens=0', 'nap', 'sens') == ['2', '0']
    # What the drivers do by default since build 9acee5b ran (sound with all the memory, the place in Maps, the retention state, the
    # Wi-Fi thread's rest), and since build e534c46 ran (the GPU's share of the system cache, the upright display size), is named in no
    # entry: a name there would only be a way to switch one off, as surface-gc=0 and surface-turn=0 do.
    assert all(ask(l, 'snd', 'idle', 'rest', 'loc', 'gc', 'turn') == ['0'] * 6 for l in [main, day])
    assert ask(day + ' surface-gc=0 surface-turn=0', 'gc', 'turn') == ['0', '0'] and ask(day + ' surface-gc=2', 'gc') == ['2']
    assert ask('surface-on=wifi-ref', 'wifi', 'wifi-ref') == ['0', '1'] and ask('surface-wifi-ref=0 surface-on=wifi-ref,wifi:4', 'wifi-ref', 'wifi') == ['0', '4']
    assert ask('surface-on=ufs', *names) == ['0', '0', '0', '0', '1', '0'] and ask('-v', *names) == ['0'] * 6
    names = ('cover', 'touch', 'perf', 'wifi', 'bt', 'probe', 'ufs', '5g')
    assert ask('surface-on=covers,cov,wifi:x,perf:2 surface-bt=1 surface-touch=0', *names) == ['0', '0', '2', '0', '1', '0', '0', '0']
print(f'PASS: boot arguments, longest {longest[1]} with {longest[0]} of 1023')
