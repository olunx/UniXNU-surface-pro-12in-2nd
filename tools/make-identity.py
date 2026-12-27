#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""This machine's own identity for macOS, made once on the owner's computer.

    make-identity.py FILE            make FILE if it is not there; a file that is there is kept, never changed
    make-identity.py --check FILE    say whether FILE is well-formed (lengths only)

macOS on this machine has no serial number, no board number and no network identifier, which Apple's account services ask
for. The three values made here are random and only have the right form; they belong to no real device and are registered
nowhere. They are the owner's: the file is written for the owner alone (mode 600) into the build's private directory, goes
into the owner's own bundle and into no repository, log or message. Nothing here prints a value.

    SERIAL   10 characters of the alphabet Apple's randomised serial numbers use (since 2021)
    MLB      17 characters of Crockford's Base32, the board number
    ROM      6 bytes as 12 hexadecimal digits: a locally administered, unicast address

The forms are those of mccding/Snapdragon8Elite-Hackintosh's tools/gen-identity.py (MIT; itself after
sqlsec/Snapdragon-Hackintosh), which this is written after; the copyright notice of that file:
    Copyright (c) 2026 sqlsec and the Snapdragon Hackintosh contributors
    Copyright (c) 2026 mccding and the Snapdragon8Elite-Hackintosh contributors
The kernel uses them only with the switch "id" (patches/xnu/surface-own-identity.patch); tools/pack-stage1-esp.py --identity
puts them into the device tree with properties().
"""
import os
import secrets
import sys
from pathlib import Path

SERIAL_ALPHABET = 'CDFGHJKLMNPQRTVWXY0123456789'
BOARD_ALPHABET = '0123456789ABCDEFGHJKMNPQRSTVWXYZ'
KEYS = ('SERIAL', 'MLB', 'ROM')


def make():
    rom = bytearray(secrets.token_bytes(6))
    rom[0] = (rom[0] | 0x02) & 0xfe                      # locally administered, unicast
    return {'SERIAL': ''.join(secrets.choice(SERIAL_ALPHABET) for _ in range(10)),
            'MLB': ''.join(secrets.choice(BOARD_ALPHABET) for _ in range(17)),
            'ROM': rom.hex()}


def read(path):
    """The three values of a file, checked. Raises ValueError naming what is wrong, never with a value."""
    values = {}
    for number, line in enumerate(Path(path).read_text().splitlines(), 1):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        key, mark, value = line.partition('=')
        if not mark or key not in KEYS or key in values:
            raise ValueError(f'line {number}: not one of {", ".join(KEYS)}, or twice')
        values[key] = value.strip()
    missing = [key for key in KEYS if key not in values]
    if missing:
        raise ValueError('missing: ' + ', '.join(missing))
    if len(values['SERIAL']) != 10 or any(c not in SERIAL_ALPHABET for c in values['SERIAL']):
        raise ValueError('SERIAL is not 10 characters of the serial alphabet')
    if len(values['MLB']) != 17 or any(c not in BOARD_ALPHABET for c in values['MLB']):
        raise ValueError('MLB is not 17 characters of Crockford Base32')
    try:
        rom = bytes.fromhex(values['ROM'])
    except ValueError:
        rom = b''
    if len(rom) != 6 or rom[0] & 1 or not rom[0] & 2 or len(values['ROM']) != 12:
        raise ValueError('ROM is not six bytes of a locally administered unicast address')
    return values


def properties(values):
    """What the device tree carries, as board.toml's [adt] tables: hexadecimal strings under names of this port's."""
    return ({'surface-serial-number': values['SERIAL'].encode().ljust(32, b'\0').hex(),
             'surface-mlb-serial-number': (values['MLB'].encode() + b'\0').hex(),
             'surface-rom': bytes.fromhex(values['ROM']).hex()})


def main():
    arguments = sys.argv[1:]
    check = arguments[:1] == ['--check']
    if check:
        arguments = arguments[1:]
    if len(arguments) != 1:
        raise SystemExit(__doc__)
    path = Path(arguments[0])
    if path.exists() or check:
        try:
            read(path)
        except (OSError, ValueError) as error:
            raise SystemExit(f'identity: {path} is not usable ({error}); it is left as it is. Move it away to have a new one made')
        print(f'identity: {path} is kept (three values, well-formed)')
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    values = make()
    text = ("# This machine's own identity for macOS, made by tools/make-identity.py. Random values, registered nowhere.\n"
            '# Private: keep it, do not publish it, do not copy it to another machine. Deleting it means a new identity,\n'
            '# and an Apple account signed in with the old one will see a different machine.\n'
            + ''.join(f'{key}={values[key]}\n' for key in KEYS))
    handle = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(handle, 'w') as out:
        out.write(text)
    read(path)
    print(f'identity: made {path} (three values; private, mode 600)')


if __name__ == '__main__':
    main()
