#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""This machine's own identity for macOS, made once on the owner's computer.

    make-identity.py FILE            make FILE if it is not there; a file that is there is kept, never changed
    make-identity.py --check FILE    say whether FILE is well-formed (lengths only)
    make-identity.py --new-chip FILE give a FILE made before 2026-12-28 a chip number of its own (see below; the old file is kept)

macOS on this machine has no serial number, no board number and no network identifier, which Apple's account services ask
for. The values made here are random and only have the right form; they belong to no real device and are registered
nowhere. They are the owner's: the file is written for the owner alone (mode 600) into the build's private directory, goes
into the owner's own bundle and into no repository, log or message. Nothing here prints a value.

    SERIAL   10 characters of the alphabet Apple's randomised serial numbers use (since 2021)
    MLB      17 characters of Crockford's Base32, the board number
    ROM      6 bytes as 12 hexadecimal digits: a locally administered, unicast address
    CHIP     the chip's own number (ECID, /chosen/unique-chip-id), 16 hexadecimal digits, not zero

CHIP is what macOS makes the hardware UUID from, and this port's drivers the addresses of Wi-Fi and Bluetooth. Until 2026-12-28 every
build of this port had the same one (COMMON_CHIP), so every machine built from it had the same UUID and addresses. A file made now
has its own, and its ROM is the Wi-Fi address that follows from it, as on a Mac. A file made before has no CHIP: it stays as it is
and the build goes on with the common number, because a new one means a new hardware UUID, and with that the saved keychain, paired
Bluetooth devices and the Apple account signed in to are lost. --new-chip does it on purpose, best together with a new Data volume;
SERIAL and MLB stay. Unlike the other three, CHIP is used in every start, not only with the switch "id".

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
COMMON_CHIP = '0x1122334455667788'                       # every build before 2026-12-28, and a file without CHIP
HEAD = ("# This machine's own identity for macOS, made by tools/make-identity.py. Random values, registered nowhere.\n"
        '# Private: keep it, do not publish it, do not copy it to another machine. Deleting it means a new identity: an Apple\n'
        '# account signed in with the old one will see a different machine, and the saved keychain and Bluetooth pairings are lost.\n')


def address(chip):
    """The Wi-Fi address (en0) the drivers make from the chip number: deriveBoardMac in package/yoga-usb/YogaEthernet.cpp, ownAddress
    in SurfaceWifiStack.cpp. FNV-1a over its eight bytes, lowest first; locally administered, unicast."""
    value = 0xcbf29ce484222325
    for byte in bytes.fromhex(chip)[::-1]:
        value = (value ^ byte) * 0x100000001b3 & 0xffffffffffffffff
    out = bytearray(value.to_bytes(8, 'little')[:6])
    out[0] = out[0] & 0xfe | 0x02
    return bytes(out)


def make_chip():
    """CHIP and the ROM that goes with it."""
    chip = bytes(8)
    while not any(chip):
        chip = secrets.token_bytes(8)
    return {'ROM': address(chip.hex()).hex(), 'CHIP': chip.hex()}


def make():
    return {'SERIAL': ''.join(secrets.choice(SERIAL_ALPHABET) for _ in range(10)),
            'MLB': ''.join(secrets.choice(BOARD_ALPHABET) for _ in range(17)),
            **make_chip()}


def read(path):
    """The values of a file, checked; CHIP may be missing (see above). Raises ValueError naming what is wrong, never with a value."""
    values = {}
    for number, line in enumerate(Path(path).read_text().splitlines(), 1):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        key, mark, value = line.partition('=')
        if not mark or key not in (*KEYS, 'CHIP') or key in values:
            raise ValueError(f'line {number}: not one of {", ".join(KEYS)}, CHIP, or twice')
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
    if 'CHIP' in values:
        try:
            chip = bytes.fromhex(values['CHIP'])
        except ValueError:
            chip = b''
        if len(chip) != 8 or len(values['CHIP']) != 16 or not any(chip):
            raise ValueError('CHIP is not 16 hexadecimal digits, or is zero')
        if address(values['CHIP']) != rom:
            raise ValueError('ROM is not the Wi-Fi address that follows from CHIP')
    return values


def chip_id(values):
    """What tools/pack-stage1-esp.py hands to the device tree generator."""
    return '0x' + values['CHIP'] if 'CHIP' in values else COMMON_CHIP


def write(path, values):
    handle = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(handle, 'w') as out:
        out.write(HEAD + ''.join(f'{key}={values[key]}\n' for key in (*KEYS, 'CHIP') if key in values))
    read(path)


def new_chip(path):
    """A chip number of its own for a file without one. The file as it was stays beside it: putting it back undoes this."""
    try:
        values = read(path)
    except (OSError, ValueError) as error:
        raise SystemExit(f'identity: {path} is not usable ({error}); nothing was changed')
    if 'CHIP' in values:
        raise SystemExit(f'identity: {path} has a chip number of its own already; nothing was changed')
    before, fresh = path.with_name(path.name + '.before-new-chip'), path.with_name(path.name + '.new')
    for other in (before, fresh):
        if other.exists():
            raise SystemExit(f'identity: {other} is there already; nothing was changed. Move it away first')
    write(fresh, {**values, **make_chip()})
    os.link(path, before)
    os.replace(fresh, path)
    print(f'identity: {path} has a chip number of its own now, and the ROM that goes with it; SERIAL and MLB are as before.\n'
          'From the next bundle on (build-local.sh --repack is enough) macOS has another hardware UUID and other Wi-Fi and Bluetooth\n'
          'addresses: the saved keychain and Bluetooth pairings no longer fit, and the Apple account has to be signed in to again.\n'
          f'The way back is the old file: {before}')


def properties(values):
    """What the device tree carries, as board.toml's [adt] tables: hexadecimal strings under names of this port's."""
    return ({'surface-serial-number': values['SERIAL'].encode().ljust(32, b'\0').hex(),
             'surface-mlb-serial-number': (values['MLB'].encode() + b'\0').hex(),
             'surface-rom': bytes.fromhex(values['ROM']).hex()})


def main():
    arguments = sys.argv[1:]
    check = arguments[:1] == ['--check']
    renew = arguments[:1] == ['--new-chip']
    if check or renew:
        arguments = arguments[1:]
    if len(arguments) != 1:
        raise SystemExit(__doc__)
    path = Path(arguments[0])
    if renew:
        new_chip(path)
        return
    if path.exists() or check:
        try:
            values = read(path)
        except (OSError, ValueError) as error:
            raise SystemExit(f'identity: {path} is not usable ({error}); it is left as it is. Move it away to have a new one made')
        own = 'a chip number of its own' if 'CHIP' in values else 'the common chip number, as before; --new-chip gives it its own'
        print(f'identity: {path} is kept (well-formed; {own})')
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    write(path, make())
    print(f'identity: made {path} (four values, with a chip number of its own; private, mode 600). A Data volume saved with another\n'
          'identity keeps its files, but its keychain and Bluetooth pairings do not fit this one')


if __name__ == '__main__':
    main()
