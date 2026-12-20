#!/usr/bin/env python3
"""Print the nearest kernel symbol for each address of a device panic.

Usage: symbolize.py <nm -n output> <address list>

The address list holds one hexadecimal address per line; text after '#' is a
comment. The build prints this for the kernel it has just linked, so the
output is in the CI log next to the artifact that was booted.
"""

import bisect
import sys


def main():
    symbols = []
    with open(sys.argv[1], errors='replace') as stream:
        for line in stream:
            parts = line.split(None, 2)
            if len(parts) != 3 or parts[1] in 'Uu':
                continue
            try:
                symbols.append((int(parts[0], 16), parts[2].strip()))
            except ValueError:
                continue
    symbols.sort()
    starts = [address for address, _ in symbols]
    print(f'symbolize: {len(symbols)} symbols')
    with open(sys.argv[2]) as stream:
        for line in stream:
            text, _, note = line.partition('#')
            text = text.strip()
            if not text:
                continue
            address = int(text, 16)
            index = bisect.bisect_right(starts, address) - 1
            if index < 0:
                print(f'symbolize: {address:#x} below the first symbol  {note.strip()}')
                continue
            base, name = symbols[index]
            print(f'symbolize: {address:#x} = {name} + {address - base:#x}  {note.strip()}')


if __name__ == '__main__':
    main()
