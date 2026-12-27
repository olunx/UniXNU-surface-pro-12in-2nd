#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Fetch the Microsoft-signed shim for a start with Secure Boot on (tools/sign-boot.py says what it is for).

    fetch-shim.py OUTPUT_DIRECTORY [--cache DIRECTORY]

OUTPUT_DIRECTORY gets shimaa64.efi (shim 15.8 as Ubuntu ships it: signed by Microsoft's third-party UEFI CA of 2011, which
this machine's firmware trusts with the setting "Microsoft & 3rd party CA") and mmaa64.efi (shim's key manager, with which
the owner enrols his key once; signed by Canonical, whom this shim trusts). Both come out of one Ubuntu package, pinned by
its SHA-256 and each file's own; shim is BSD-2-Clause-Patent and redistributable, and neither file is committed here. A
package in --cache that matches is not fetched again.

Why Ubuntu's: a shim only starts a second program under the name its builder gave it (here grubaa64.efi) and only trusts
its builder's key besides the owner's; any distribution's signed shim would do, this one was tried in the emulator with
this port's loader (porting.toml, firmware area).
"""
import argparse
import hashlib
import io
import tarfile
import urllib.request
from pathlib import Path

PACKAGE = 'shim-signed_1.59+15.8-0ubuntu2_arm64.deb'
URLS = ('https://ports.ubuntu.com/ubuntu-ports/pool/main/s/shim-signed/' + PACKAGE,
        'http://ports.ubuntu.com/ubuntu-ports/pool/main/s/shim-signed/' + PACKAGE)
PACKAGE_SHA256 = '48f6301b173cf306cb2ae52aee0b290ded10d01c782fec4b29d73cd5621a5cc4'
FILES = {      # name here: (path in the package, SHA-256)
    'shimaa64.efi': ('./usr/lib/shim/shimaa64.efi.signed.latest', 'be7fc4a03dfba7b3f900b31f0f1ffd933b8639501816c04959c0c8f014e35422'),
    'mmaa64.efi': ('./usr/lib/shim/mmaa64.efi', '9736c90ebd7a7680419f8755f0e722c1c442225aa6dcea0612e65016a1588af0'),
}


def member(archive, name):
    """One member of an `ar` archive, which is what a .deb is."""
    if archive[:8] != b'!<arch>\n':
        raise SystemExit('the package is not an ar archive')
    at = 8
    while at + 60 <= len(archive):
        header = archive[at:at + 60]
        size = int(header[48:58].decode().strip())
        if header[:16].decode().strip().rstrip('/') == name:
            return archive[at + 60:at + 60 + size]
        at += 60 + size + (size & 1)
    raise SystemExit(f'the package has no {name}')


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('output', type=Path)
    parser.add_argument('--cache', type=Path)
    args = parser.parse_args()
    cached = (args.cache or args.output) / PACKAGE
    package = cached.read_bytes() if cached.is_file() else b''
    if hashlib.sha256(package).hexdigest() != PACKAGE_SHA256:
        problems = []
        for url in URLS:
            try:
                with urllib.request.urlopen(url, timeout=60) as answer:
                    package = answer.read()
            except OSError as error:
                problems.append(f'{url}: {error}')
                continue
            if hashlib.sha256(package).hexdigest() == PACKAGE_SHA256:
                break
            problems.append(f'{url}: not the pinned package (SHA-256 {hashlib.sha256(package).hexdigest()})')
        else:
            raise SystemExit('shim was not fetched:\n  ' + '\n  '.join(problems))
        cached.parent.mkdir(parents=True, exist_ok=True)
        cached.write_bytes(package)
    args.output.mkdir(parents=True, exist_ok=True)
    with tarfile.open(fileobj=io.BytesIO(member(package, 'data.tar.xz')), mode='r:xz') as data:
        for name, (inside, digest) in FILES.items():
            content = data.extractfile(inside).read()
            if hashlib.sha256(content).hexdigest() != digest:
                raise SystemExit(f'{inside} is not the pinned file')
            (args.output / name).write_bytes(content)
            print(f'{name}: {len(content)} bytes, SHA-256 {digest}')


if __name__ == '__main__':
    main()
