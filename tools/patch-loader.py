#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Put this repository's changes into the framework's UEFI loader before it is built.

    tools/patch-loader.py <framework checkout>

patches/loader/dual-boot.patch changes files of the framework's package/; the files of ADDED go beside them. The
package/ directory of the checkout is first put back as its pinned revision has it, so that a second build does not patch a patched tree.
"""
import shutil
import subprocess
import sys
from pathlib import Path

ADDED = ('Windows.c', 'BootOption.h', 'Notes.h', 'Once.c', 'First.c', 'Shim.c')
here = Path(__file__).resolve().parent.parent / 'patches/loader'
framework = Path(sys.argv[1]).resolve()
library = framework / 'package/UniXNUPkg/Library/UniXNULib'
if not (framework / '.git').exists() or not (library / 'Boot.c').is_file():
    sys.exit(f'{framework} is not a checkout of the framework')


def git(*arguments):
    subprocess.run(['git', '-C', str(framework), *arguments], check=True)


git('checkout', '--quiet', '--', 'package')
for name in ADDED:
    (library / name).unlink(missing_ok=True)
git('apply', '--whitespace=nowarn', str(here / 'dual-boot.patch'))
for name in ADDED:
    shutil.copyfile(here / name, library / name)
print('The loader has the quiet start, the Windows entry and the note from macOS')
