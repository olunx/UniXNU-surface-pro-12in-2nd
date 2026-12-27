#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-colour-profiles.py: takes ICC profiles only, from the panel packages only, and never stops the build."""
from pathlib import Path
import subprocess
import sys
import tempfile

TOOL = Path(__file__).resolve().parents[1] / 'tools/build-colour-profiles.py'


def icc(size=400):
    data = bytearray(size)
    data[:4] = size.to_bytes(4, 'big')
    data[36:40] = b'acsp'
    return bytes(data)


def run(drivers, out):
    done = subprocess.run([sys.executable, str(TOOL), str(drivers), str(out)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    assert done.returncode == 0, done.stdout
    return done.stdout, sorted(str(p.relative_to(out)) for p in out.rglob('*') if p.is_file())


with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    # No export at all, and an export without the package: nothing, and a line that says so.
    text, files = run(work / 'absent', work / 'o1')
    assert not files and 'none in' in text, text
    (work / 'd/qcdx8480.inf_arm64_1').mkdir(parents=True)
    (work / 'd/qcdx8480.inf_arm64_1/SurfacesRGB.icm').write_bytes(icc())       # not the panel's package
    text, files = run(work / 'd', work / 'o2')
    assert not files and 'none in' in text, text
    # The package twice, as in the owner's export; one copy broken; a file that is no profile; one too long for its header.
    a, b = work / 'd/surfaceoempanelcustomization.inf_arm64_a', work / 'd/surfaceoempanelcustomizationlgd.inf_arm64_b'
    a.mkdir(); b.mkdir()
    (a / 'SurfacesRGB.icm').write_bytes(b'not a profile' * 20)
    (b / 'SurfacesRGB.icm').write_bytes(icc(512))
    (a / 'SurfaceEnhanced.icm').write_bytes(icc(600))
    (b / 'SurfaceEnhanced.icm').write_bytes(icc(700))
    (a / 'DisplayCalibrationConfig.bin').write_bytes(icc())                     # another name: left alone
    text, files = run(work / 'd', work / 'o3')
    assert files == ['Library/ColorSync/Profiles/Surface-Enhanced.icc', 'Library/ColorSync/Profiles/Surface-sRGB.icc'], files
    assert (work / 'o3/Library/ColorSync/Profiles/Surface-sRGB.icc').stat().st_size == 512
    assert (work / 'o3/Library/ColorSync/Profiles/Surface-Enhanced.icc').stat().st_size == 600   # the first good one
    wrong = bytearray(icc(300)); wrong[:4] = (999).to_bytes(4, 'big')
    (a / 'SurfaceEnhanced.icm').write_bytes(bytes(wrong)); (b / 'SurfaceEnhanced.icm').unlink()
    text, files = run(work / 'd', work / 'o4')
    assert files == ['Library/ColorSync/Profiles/Surface-sRGB.icc'], files
print('PASS: colour profiles: only ICC files of the panel packages, the first good copy of each, nothing without them, never a failure')
