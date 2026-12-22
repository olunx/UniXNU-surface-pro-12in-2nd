#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""More sharp sizes in System Settings > Displays, if macOS takes them: a display override for this port's panel.

macOS reads per-display overrides from /Library/Displays/Contents/Resources/Overrides/DisplayVendorID-<hex>/DisplayProductID-<hex>
(a property list; the place third-party display tools write to). Its scale-resolutions array lists sizes to draw at, each
four big-endian 32-bit words: width, height, 1 for "two pixels a point", 0x00200000. A size of 2928 x 1952 is then offered as
"1464 x 976", drawn at 2928 x 1952; the display driver gets a frame larger than the panel and this port's copy reduces it
(package/yoga-usb/SurfaceScale.h), as it does for the size macOS is told with surface-looks.

Whether this macOS honours the file for this display is not known (round 58, 2026-12-22, not on the device): if it does not,
the list in System Settings stays as it is and nothing else changes. The file is plain data in the Data volume's /Library;
no program of Apple's is touched.

Output: <out>/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-55d8/DisplayProductID-{0,1}, the layout of
tools/build-surface-gpu-addon-ci.py --extra. The vendor is "UNX" as the pinned GopFramebuffer publishes it (EDID bytes 0x55 0xd8);
the product is 0 in its display attributes and 1 in its EDID, so both names are written.
"""
import plistlib
import struct
import sys
from pathlib import Path

PANEL = (2196, 1464)
VENDOR = 0x55d8
# Points across. Round 59, at the owner's wish: the sizes Windows gives this panel. Windows keeps the panel's 2196 x 1464 and scales
# what is drawn by 200, 175, 150 or 125 percent, which is 1098, 1254, 1464 and 1756 points across (even numbers, as looks() wants);
# 1280 is the size the owner chose on the machine and the port's default. At least half the panel's width, at most the whole.
POINTS = (1098, 1254, 1280, 1464)       # not 1756: larger than the size macOS starts with, which lost part of the picture (boot 36)


def sizes(panel=PANEL, points=POINTS):
    """(width, height) to draw at for each entry: twice the points, the panel's shape, rounded as SurfaceScale.h's looks() does."""
    width, height = panel
    out = []
    for p in points:
        if p % 2 or not width // 2 <= p <= width:
            raise SystemExit(f'{p} points across does not fit a panel of {width}')
        out.append((2 * p, 2 * ((p * height + width // 2) // width)))
    return out


def override(product):
    return plistlib.dumps({
        'DisplayProductName': 'Surface Pro panel',
        'DisplayVendorID': VENDOR,
        'DisplayProductID': product,
        'scale-resolutions': [struct.pack('>IIII', w, h, 1, 0x00200000) for w, h in sizes()],
    }, fmt=plistlib.FMT_XML)


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: build-display-sizes.py <output directory>')
    folder = Path(sys.argv[1]) / f'Library/Displays/Contents/Resources/Overrides/DisplayVendorID-{VENDOR:x}'
    folder.mkdir(parents=True, exist_ok=True)
    for product in (0, 1):
        (folder / f'DisplayProductID-{product:x}').write_bytes(override(product))
    print('Display sizes offered to macOS (drawn at):', ', '.join(f'{w // 2}x{h // 2} ({w}x{h})' for w, h in sizes()))


if __name__ == '__main__':
    main()
