#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the Adreno740 kernel GPU runtime + ArmSmmu4K + AdrenoPM4 + Yoga X1-85 live
runtime glue into build/adreno740/libAdreno740.a (before build-adreno740-accelerator.py).
No SM8550/sheng GMU or ZAP firmware inputs are compiled or embedded.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
DEVICE = Path(os.environ['UNIXNU_DEVICE']).resolve()
sys.path.insert(0, str(ROOT / 'scripts'))
from kernel_target import TRIPLE

c_recipe = json.loads(
    (ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json')
    .read_text().strip().rstrip(',')
)
cxx_recipe = json.loads(
    (ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json')
    .read_text().strip().rstrip(',')
)

out = ROOT / 'build/adreno740'
out.mkdir(parents=True, exist_ok=True)

fw_header = os.environ.get('YOGA_GPU_FW_HEADER')
if not fw_header or not Path(fw_header).is_file():
    sys.exit('YOGA_GPU_FW_HEADER must point to the fetched gen70500 firmware header')
fw_include = str(Path(fw_header).resolve().parent)

# Board-independent Adreno740 kernel runtime (excludes SM8550 GMU/Service and staged Accelerator).
ADRENO_CPP = (
    'NativeAdrenoCpInit.cpp',
    'NativeAdrenoCpu.cpp',
    'NativeAdrenoGpu.cpp',
    'NativeAdrenoGpuContext.cpp',
    'NativeAdrenoIrq.cpp',
    'NativeAdrenoKernelTime.cpp',
    'NativeAdrenoMemory.cpp',
    'NativeAdrenoPool.cpp',
    'NativeAdrenoPreempt.cpp',
    'NativeAdrenoPublish.cpp',
    'NativeAdrenoPwrup.cpp',
    'NativeAdrenoRing.cpp',
    'NativeAdrenoSha256.cpp',
    'NativeAdrenoSmmuContext.cpp',
    'NativeAdrenoSmmuMemory.cpp',
    'NativeAdrenoSubmit.cpp',
    'NativeAdrenoTimer.cpp',
    'NativeAdrenoUserClient.cpp',
    'NativeAdrenoVm.cpp',
)

# Surface: the driver is fetched at the revision the framework pins; its generation-8 (A8xx) backend is a
# patch of this repository on top of that revision. Apply it once, in place, before anything reads the sources
# (the accelerator build that follows compiles against the same headers).
adreno_dir = ROOT / 'drivers/Adreno740'
# The patches touch different files, so each can be told applied or not on its own, in a fresh checkout and in one an
# earlier run already patched.
for adreno_patch in ('0001-gen8-backend.patch', '0002-import-maintenance-switch.patch', '0003-submit-phase-timing.patch',
                     '0004-hang-patience-and-record.patch'):
    def _git_apply(*flags, patch=DEVICE / 'patches/adreno740' / adreno_patch):
        return subprocess.run(['git', 'apply', *flags, str(patch)], cwd=adreno_dir, capture_output=True, text=True)
    if _git_apply('--check').returncode == 0:
        applied = _git_apply()
        if applied.returncode:
            sys.exit(f'{adreno_patch} failed to apply:\n{applied.stderr[-2000:]}')
        print(f'Applied patches/adreno740/{adreno_patch} to drivers/Adreno740')
    elif _git_apply('--reverse', '--check').returncode == 0:
        print(f'patches/adreno740/{adreno_patch} is already applied')
    else:
        sys.exit(f'{adreno_patch} neither applies nor is applied: the pinned Adreno740 revision changed\n'
                 + _git_apply('--check').stderr[-2000:])

sources = sorted(p for p in (ROOT / 'kits/ArmSmmu4K').glob('ArmSmmu4K*.c'))
sources += [ROOT / 'kits/AdrenoPM4/AdrenoPM4.c']
sources += [ROOT / 'drivers/Adreno740' / name for name in ADRENO_CPP]
sources += [DEVICE / 'package/yoga-usb/YogaAdrenoRuntime.cpp']

trace_hash = hashlib.sha256()
for path in sorted((ROOT / 'drivers/Adreno740').glob('Native*')):
    if path.is_file():
        trace_hash.update(path.name.encode())
        trace_hash.update(path.read_bytes())
trace_id = trace_hash.hexdigest()[:16]
(out / 'gpu-trace-build.json').write_text(json.dumps({
    'source_sha256': trace_hash.hexdigest(),
    'trace_source_id': trace_id,
    'target': TRIPLE,
}, indent=2) + '\n')

objects = []
for source in sources:
    if not source.is_file():
        sys.exit(f'Missing Adreno runtime source: {source}')
    recipe = c_recipe if source.suffix == '.c' else cxx_recipe
    obj = out / (source.stem + ('.kit.o' if source.suffix == '.c' else '.o'))
    command, i = [], 0
    args = recipe['arguments']
    while i < len(args):
        value = args[i]
        if value == recipe['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(obj)]
            i += 1
        elif value in ('-MF', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W') and value not in ('-MD', '-MP'):
            command.append(value)
        i += 1
    command += [
        '-I', str(ROOT / 'kits/ArmSmmu4K'),
        '-I', str(ROOT / 'kits/AdrenoPM4'),
        '-I', str(ROOT / 'kits/Sm8550Platform'),
        '-I', str(ROOT / 'kits/AdrenoFirmware'),
        '-I', str(ROOT / 'drivers/Adreno740'),
        '-I', str(ROOT / 'build/adreno740/include'),
        '-I', str(ROOT / '.cache/xnu-work/osfmk'),
        '-I', str(DEVICE / 'package/yoga-usb'),
        '-I', fw_include,
        '-DNATIVE_GPU_BUILD_ID=0x' + trace_id + 'ULL',
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter',
        '-Wno-incompatible-sysroot',
        '-Wno-c99-designator',
        '-Wno-reorder-init-list',
        '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
    ]
    result = subprocess.run(command, cwd=recipe['directory'], capture_output=True, text=True)
    if result.returncode:
        sys.exit(f'{source}:\n{result.stderr[-3000:]}')
    objects.append(obj)

archive = out / 'libAdreno740.a'
archive.unlink(missing_ok=True)
subprocess.run(['xcrun', 'ar', 'rcs', archive, *objects], check=True)

defined = subprocess.run(['xcrun', 'nm', '-g', archive], capture_output=True, text=True, check=True).stdout
required = (
    '_ArmSmmu4KBindMmio',
    '_ArmSmmu4KAttachStreams',
    '_AdrenoPM4Type7',
    '_NativeAdrenoGpuContextBringup',
    '_native_adreno_publish',
    '_yoga_gpu_live_bringup',
    '_yoga_gpu_live_status_report',
    '_yoga_gpu_live_is_active',
    '_surface_gpu_live_bringup',
    '_NativeAdrenoGpuContextBringupGen8',
)
missing = [s for s in required if (' T ' + s) not in defined and (' S ' + s) not in defined]
if missing:
    sys.exit('Missing required Yoga Adreno archive symbols: ' + ', '.join(missing))

print(f'PASS: Yoga Adreno740 archive built ({len(objects)} objects, {archive.stat().st_size} bytes)')
