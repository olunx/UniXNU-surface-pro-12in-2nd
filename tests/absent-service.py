#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-absent-service.py with a made-up framework checkout: the framework's builder is run with its output directory and
'macos27', its program lands in bin/ of the extra directory and nothing else of its output does; a builder that fails or makes
nothing leaves the directory empty and the tool still ends well (the build goes on without the stand-in)."""
import subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]


def run(body):
    with tempfile.TemporaryDirectory() as work:
        tree, out = Path(work) / 'UniXNU', Path(work) / 'out'
        (tree / 'scripts/absent-service').mkdir(parents=True)
        (tree / 'scripts/absent-service/build.py').write_text(body)
        done = subprocess.run([sys.executable, str(root / 'tools/build-absent-service.py'), str(tree), str(out)], capture_output=True, text=True)
        return done.returncode, done.stdout, sorted(p.relative_to(out).as_posix() for p in out.rglob('*') if p.is_file()), \
            (out / 'bin/unixnu-absentd').stat().st_mode & 0o777 if (out / 'bin/unixnu-absentd').is_file() else 0


good = ("import sys\nfrom pathlib import Path\nassert sys.argv[2] == 'macos27'\no = Path(sys.argv[1])\n(o / 'bin').mkdir(parents=True, exist_ok=True)\n"
        "(o / 'bin/unixnu-absentd').write_bytes(b'program')\n(o / 'report.json').write_text('{}')\nprint('made it')\n")
code, said, files, mode = run(good)
assert code == 0 and files == ['bin/unixnu-absentd'] and mode == 0o755 and 'made it' in said and 'WARNING' not in said, (code, said, files)
code, said, files, mode = run("import sys\nprint('no compiler')\nsys.exit(3)\n")
assert code == 0 and files == [] and 'no compiler' in said and 'WARNING' in said and 'NOT built' in said
code, said, files, mode = run("print('nothing written')\n")
assert code == 0 and files == [] and 'WARNING' in said
assert subprocess.run([sys.executable, str(root / 'tools/build-absent-service.py')], capture_output=True).returncode != 0
print('PASS: stand-in for refused services: the framework\'s builder run, its program alone taken into bin/; a failed build leaves the bundle without it')
