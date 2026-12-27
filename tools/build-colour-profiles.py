#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The panel's colour profiles from the owner's own export of Windows's drivers, into the bundle.
    build-colour-profiles.py DRIVERS_DIRECTORY OUTPUT_DIRECTORY
Windows gives this panel two profiles, "sRGB" and "Enhanced", in its panel customisation package (SurfacesRGB.icm and
SurfaceEnhanced.icm; the same two files in each of the three packages of the owner's export, 2026-12-27). They are ICC profiles,
which macOS reads from /Library/ColorSync/Profiles and offers under System Settings > Displays > Colour profile. Nothing chooses one:
the owner does, there. The per-machine calibration Windows also has (DisplayCalibration*.bin) is in a format of Microsoft's and is
not used.

The files are Microsoft's: they are copied on the owner's Mac from the owner's export into the owner's bundle and are in no
repository. Output: <out>/Library/ColorSync/Profiles/<name>.icc, the layout of tools/build-surface-gpu-addon-ci.py --extra (the
kernel writes the bundle's Library/ files to the Data volume's /Library). Without the export, or with files that are no ICC
profiles, the directory stays empty, a line says so and the build goes on. Exit status 0 either way.
"""
from pathlib import Path
import shutil
import sys

NAMES = {'SurfacesRGB.icm': 'Surface-sRGB.icc', 'SurfaceEnhanced.icm': 'Surface-Enhanced.icc'}
MOST = 4 << 20


def profile(path):
    """The file's bytes if it is an ICC profile of a sane size, else None."""
    try:
        data = path.read_bytes()
    except OSError:
        return None
    if not 128 <= len(data) <= MOST or data[36:40] != b'acsp' or int.from_bytes(data[:4], 'big') != len(data):
        return None
    return data


def main():
    if len(sys.argv) != 3:
        raise SystemExit('usage: build-colour-profiles.py <drivers directory> <output directory>')
    drivers, out = Path(sys.argv[1]), Path(sys.argv[2])
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    found = {}
    packages = sorted(p for p in drivers.glob('surfaceoempanelcustomization*') if p.is_dir()) if drivers.is_dir() else []
    for package in packages:
        for source in NAMES:
            data = profile(package / source)
            if data is not None:
                found.setdefault(source, data)
    if not found:
        print(f'colour profiles: none in {drivers} (the panel customisation package of the exported Windows drivers); '
              'macOS keeps its own profile for the panel')
        return
    to = out / 'Library/ColorSync/Profiles'
    to.mkdir(parents=True)
    for source, data in sorted(found.items()):
        (to / NAMES[source]).write_bytes(data)
        print(f'colour profiles: {NAMES[source]}, {len(data)} bytes')
    print('colour profiles: to choose one, System Settings > Displays > Colour profile')


if __name__ == '__main__':
    main()
