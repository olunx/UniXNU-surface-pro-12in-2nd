#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Do the changes scripts/build-yoga-display.py makes to the display driver fit the revision at hand?

    display-fit.py GOPFRAMEBUFFER_CHECKOUT [OUTPUT.cpp]

The display step is far into the kernel build, and a change that no longer fits stops it there ("Unexpected Yoga display source").
This runs the same chain of changes on NativeLegacyDisplay.cpp without building anything and names every one that does not fit,
in a second. The script serves two revisions of the driver (2bb3503, which every device run so far used, and the framework's
c24022f); which one it is, is read from the source as the script does. With OUTPUT the changed source is written there, for a
syntax check on a host that has the kernel's headers. tools/build-local.sh runs it after it has put the driver at its revision.
"""
import inspect
from pathlib import Path
import re
import sys

device = Path(__file__).resolve().parents[1]
component = Path(sys.argv[1]).resolve()
source = component / 'NativeLegacyDisplay.cpp'
if not source.is_file():
    raise SystemExit(f'FAIL: no NativeLegacyDisplay.cpp in {component}')
lines = (device / 'scripts/build-yoga-display.py').read_text().split('\n')
first = next(i for i, line in enumerate(lines) if line.startswith('gop = '))
start = next(i for i, line in enumerate(lines) if line.startswith('def once('))
end = next(i for i, line in enumerate(lines) if line.startswith('staged.write_text(body)'))
# The chain alone, at its own line numbers: what comes before it needs the build tree, and `once` is replaced by one that goes on.
kept = [''] * first + [line if line.startswith(('gop = ', 'scale_header')) else '' for line in lines[first:start]] + lines[start:end]
code = '\n'.join(kept).replace('def once(source, old, new):', 'def _once_of_the_script(source, old, new):', 1)
misses = []


def once(text, old, new):
    found = text.count(old)
    if found != 1:
        misses.append((inspect.stack()[1].lineno, f'found {found} times: {old.strip()[:150]!r}'))
        return text
    return text.replace(old, new)


class Stop(Exception):
    pass


def stop(message):
    misses.append((inspect.stack()[1].lineno, str(message)))


class Tree:
    """Stands in for the build tree: only the display source is asked of it."""
    def __truediv__(self, name):
        if name != 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp':
            raise SystemExit(f'FAIL: the chain reads {name} from the build tree, which this check does not have')
        return source


code = re.sub(r'\braise SystemExit\(', 'stop(', code)
context = dict(once=once, stop=stop, re=re, Path=Path, tree=Tree(), device=device, print=lambda *a, **k: None)
exec(compile(code, 'scripts/build-yoga-display.py', 'exec'), context)
kind = 'c24022f-style' if context['gop_new'] else '2bb3503-style'
if misses:
    for line, what in misses:
        print(f'  scripts/build-yoga-display.py line {line}: {what}')
    raise SystemExit(f'FAIL: {len(misses)} change(s) do not fit this revision of the display driver ({kind})')
# The kernel's link cannot leave a weak import undefined (the first build of the newer revision stopped there, at its last step): what is left
# open is what this port defines, and no use of a hook answered with no still takes its address, which a pointer always has.
open_names = set(re.findall(r'(\w+)\s*(?:\((?:[^()]|\([^()]*\))*\))?\s*__attribute__\(\(weak_import\)\)', context['body']))
if context['gop_new']:
    assert open_names <= context['HAVE'], open_names - context['HAVE']
    assert len(context['absent']) == 21
    for name in context['absent']:
        assert not re.search(rf'(?<!&)&\s*{name}\b', context['body']) and len(re.findall(rf'\(\*const {name}\)', context['body'])) == 1, name
if len(sys.argv) > 2:
    Path(sys.argv[2]).write_text(context['body'])
print(f'PASS: every display change fits this revision ({kind}; {len(context["body"].splitlines())} lines after the changes)')
