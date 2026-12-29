#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Every driver file whose classes the driver registers itself is taken out of the kernel's own start-up list by the build.

    late-classes.py [UNIXNU_CHECKOUT]

A file's classes are made by the function the compiler names __GLOBAL__sub_I_<file>. The kernel runs every such function by
itself as it starts, unless the build removes the file from that list (objcopy --remove-section=__DATA,__mod_init_func) and
makes the function callable. A driver here that calls the function itself, between OSMetaClass::preModLoad and postModLoad,
needs exactly that: otherwise the classes are made twice, the second time over the first's objects, and the machine dies at
that moment. That is what stopped the entry with the cameras for macOS three times (boots 31, 34 and 37 of 2026-12-27:
SurfaceCameraService.cpp was compiled with the others and was not in the list); nothing on the host noticed, because the
name is found inside the file itself and the kernel links either way.

Checked: each name asked for in package/yoga-usb with __asm__("__GLOBAL__sub_I_<file>") is handled by one of this port's build
scripts, or, for a file that is the framework's and not this port's, by the framework's (when its checkout is given).
"""
import re
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
package = root / 'package/yoga-usb'
asked = {}
for source in sorted(package.glob('*.cpp')) + sorted((root / 'scripts').glob('*.py')):
    for name in re.findall(r'__asm__\("__GLOBAL__sub_I_([A-Za-z0-9_]+\.cpp)"\)', source.read_text()):
        asked.setdefault(name, []).append(source.name)
assert len(asked) >= 10 and 'SurfaceCameraService.cpp' in asked and 'SurfaceBacklight.cpp' in asked, sorted(asked)

handled = set()
storage = (root / 'scripts/build-yoga-usb-storage.py').read_text()
found = re.findall(r'replace\(script, "\'NativeRamBlock\.cpp\'\):", "([^"]+)\):"\)', storage)
assert len(found) == 1, found                                   # the framework's list, extended by this port's files
handled |= set(re.findall(r"'([A-Za-z0-9_]+\.cpp)'", found[0]))
for script in sorted((root / 'scripts').glob('*.py')):
    text = script.read_text()
    for name in re.findall(r"--globalize-symbol=__GLOBAL__sub_I_([A-Za-z0-9_]+\.cpp)", text):
        at = text.index('--globalize-symbol=__GLOBAL__sub_I_' + name)
        assert '--remove-section=__DATA,__mod_init_func' in text[max(0, at - 200):at], (script.name, name)
        handled.add(name)
theirs = set()
if len(sys.argv) > 1:
    for script in sorted((Path(sys.argv[1]) / 'scripts').glob('*.py')):
        text = script.read_text()
        if '__mod_init_func' in text:
            theirs |= set(re.findall(r"([A-Za-z0-9_]+\.cpp)", text))
        theirs |= {stem + '.cpp' for stem in re.findall(r"([A-Za-z0-9_]+)\.late\.(?:o|a)", text)} | {stem[3:] + '.cpp' for stem in re.findall(r"(lib[A-Za-z0-9_]+)\.late\.a", text)}
missing = []
for name, users in sorted(asked.items()):
    own = (package / name).exists()
    if name in handled or (not own and (name in theirs or len(sys.argv) == 1)):
        continue
    missing.append(f'{name} (asked for in {", ".join(sorted(set(users)))})')
assert not missing, 'classes would be made twice: not taken out of the start-up list: ' + '; '.join(missing)
# Every one of this port's own files in the list is compiled by that script, so the list names no file that is not there.
for name in sorted(handled):
    assert not (package / name).exists() or name in storage or name in (root / 'scripts/build-yoga-display.py').read_text(), name
# The name comes from the file the compiler is given: a changed copy under another name leaves the kernel without the function
# (build a77a731 of 2026-12-29 stopped at the link: ShengEthernet.surface.cpp).
display = (root / 'scripts/build-yoga-display.py').read_text()
checked = 0
for name, made in re.findall(r"--globalize-symbol=__GLOBAL__sub_I_([A-Za-z0-9_]+\.cpp)', (\w+ / '[^']+\.o')", display):
    given = re.findall(r"compile_cpp\(\s*([^,]+),\s*" + re.escape(made), display)
    assert given, (name, made)
    for one in given:
        source = one.strip()
        if re.fullmatch(r'\w+', source):
            source = re.findall(r'^\s*' + source + r" = (.+)$", display, re.M)[-1]
        source = re.findall(r"([A-Za-z0-9_.]+)'", source)[-1]
        assert source == name, f'{made} is compiled from {source}: its function is not __GLOBAL__sub_I_{name}'
        checked += 1
assert checked >= 5, checked
print(f'PASS: late classes: {len(asked)} files register their classes themselves, and the build takes each out of the kernel\'s own list')
