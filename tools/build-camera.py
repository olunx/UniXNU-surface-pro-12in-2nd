#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the cameras' extension for macOS and its job for the add-on archive (the layout tools/build-wifi-service.py uses).

    build-camera.py OUTPUT_DIRECTORY

camera/SurfaceCamera.systemextension   package/camera/SurfaceCameraExtension.mm with package/yoga-usb/surface_colour.c: a CoreMediaIO
                                       camera extension, signed ad hoc for 4 KiB pages with the rights it needs (below)
Library/LaunchAgents/org.surface.camera.plist
                                       names the extension to CoreMediaIO's register assistant for the logged-in user

The way macOS comes to use the extension is the OPPO Pad Mini port's (GuangYiDing/OPPO-Pad-Mini-macOS-Release,
tools/tablet/OPDCamera/build_and_install.sh, BSD-2-Clause-Patent), which runs under the same macOS 27.3. The rights are in the
extension's own signature; the bundle's builder puts its code hash into the owner's trust record like every other program of the
archive, and that is what makes them count. They are: to be a camera extension without the system-extension activation, to ask
macOS whether the person has allowed the camera to the program that wants pictures, to open this port's camera service (and the
surfaces pictures travel in), and to show the camera's indicator. No program of Apple's is changed.

The kernel's side is off unless the start has the switch camera (boot-menu.toml, the entry under test): without it the extension finds
no service and offers no camera. Written without a Mac to compile it on: when it does not compile or its signature does not
pass, the build goes on without it and says so. SURFACE_CAMERA=0 leaves it out outright. A job of an earlier build stays on the
Data volume, so one marked Disabled is written whenever the extension is not built.
"""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

IDENTIFIER = 'org.surface.camera'
PROGRAM = 'camera/SurfaceCamera.systemextension/Contents/MacOS/SurfaceCamera'
RIGHTS = {
    'com.apple.private.cmio.extension.configuration': True,
    'com.apple.private.tcc.manager.check-by-audit-token': ['kTCCServiceCamera'],
    'com.apple.security.exception.iokit-user-client-class': ['SurfaceCameraClient', 'IOSurfaceRootUserClient'],
    'com.apple.systemstatus.publisher.domains': ['media'],
}
INFO = {
    'CFBundleDevelopmentRegion': 'en', 'CFBundleDisplayName': 'Surface Cameras', 'CFBundleExecutable': 'SurfaceCamera',
    'CFBundleIdentifier': IDENTIFIER, 'CFBundleInfoDictionaryVersion': '6.0', 'CFBundleName': 'SurfaceCamera',
    'CFBundlePackageType': 'SYSX', 'CFBundleShortVersionString': '1.0', 'CFBundleVersion': '1', 'LSMinimumSystemVersion': '14.0',
    'NSSystemExtensionUsageDescription': 'The Surface Pro 12-inch\'s front and rear cameras',
    'CMIOExtension': {'CMIOExtensionMachServiceName': IDENTIFIER},
}
JOB = {
    'Label': IDENTIFIER, 'EnablePressuredExit': True, 'EnableTransactions': True, 'POSIXSpawnType': 'Interactive',
    'LaunchEvents': {'com.apple.cmio.registerassistantservice.system-extensions.matching': {IDENTIFIER: {'CMIOExtensionBundleIdentifier': IDENTIFIER}}},
    'MachServices': {IDENTIFIER: True},
    'ProgramArguments': [f'/private/var/ngpu/{PROGRAM}'],
}

device, out = Path(__file__).resolve().parents[1], Path(sys.argv[1]).resolve()
shutil.rmtree(out, ignore_errors=True)
(out / 'Library/LaunchAgents').mkdir(parents=True)


def said(*command):
    done = subprocess.run([str(c) for c in command], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(done.stdout, end='')
    return done.returncode == 0


def build():
    bundle = out / 'camera/SurfaceCamera.systemextension'
    program = out / PROGRAM
    program.parent.mkdir(parents=True)
    work = out.parent / f'{out.name}-objects'
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    target = ['-target', 'arm64-apple-macos14.0']
    if not said('xcrun', '--sdk', 'macosx', 'clang', *target, '-std=c11', '-O2', '-Wall', '-Wextra', '-I', device / 'package/yoga-usb',
                '-c', device / 'package/yoga-usb/surface_colour.c', '-o', work / 'surface_colour.o'):
        print('Camera: the colour conversion did not compile')
        return False
    if not said('xcrun', '--sdk', 'macosx', 'clang++', *target, '-std=c++17', '-O2', '-fobjc-arc', '-Wall', '-Wextra', '-Wno-unused-parameter',
                '-I', device / 'package/yoga-usb', device / 'package/camera/SurfaceCameraExtension.mm', work / 'surface_colour.o',
                '-framework', 'Foundation', '-framework', 'CoreMedia', '-framework', 'CoreMediaIO', '-framework', 'CoreVideo', '-framework', 'IOKit',
                '-o', program) or not program.is_file():
        print('Camera: the extension did not compile')
        return False
    program.chmod(0o755)
    (bundle / 'Contents/Info.plist').write_bytes(plistlib.dumps(INFO))
    rights = work / 'rights.plist'
    rights.write_bytes(plistlib.dumps(RIGHTS))
    # The same check the bundle's builder makes (tools/build-yoga-gpu-addon-ci.py, verified_cdhash), here, where a failure costs
    # this extension alone; and the rights must be in the signature, or the kernel's service refuses the extension.
    if not said('codesign', '--force', '--sign', '-', '--pagesize', '4096', '--entitlements', rights, bundle) or not said('codesign', '--verify', '--strict', program):
        print('Camera: the signature did not pass')
        return False
    shown = subprocess.run(['codesign', '--display', '--verbose=4', '--entitlements', '-', '--xml', str(program)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if shown.returncode or 'Page size=4096' not in shown.stdout.splitlines() or 'com.apple.private.cmio.extension.configuration' not in shown.stdout:
        print(shown.stdout, end='')
        print('Camera: not signed for 4 KiB pages, or the rights are not in the signature')
        return False
    shutil.rmtree(work, ignore_errors=True)
    return True


built = False
if os.environ.get('SURFACE_CAMERA', '1') == '0':
    print('Camera: left out, as asked (SURFACE_CAMERA=0)')
else:
    try:
        built = build()
    except Exception as error:                                      # whatever goes wrong here costs the cameras for macOS and nothing else
        print(f'Camera: {type(error).__name__}: {error}')
    if not built:
        print('WARNING: the cameras\' extension for macOS was NOT built (the words above say why). The build goes on without it;\n'
              '         the cameras\' test runs (sysctl kern.surface_camera) are as before. Tell Claude.')
if not built:
    shutil.rmtree(out / 'camera', ignore_errors=True)
(out / 'Library/LaunchAgents' / f'{IDENTIFIER}.plist').write_bytes(plistlib.dumps(
    JOB if built else {'Label': IDENTIFIER, 'ProgramArguments': ['/usr/bin/true'], 'Disabled': True}))
if built:
    print(f'Camera: {out / PROGRAM}')
