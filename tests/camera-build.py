#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-camera.py on a host with made-up compilers, and the rules of the cameras' path to macOS that a host can hold:
what the build puts where, that a failure costs the extension alone, who may open the kernel's service, and that it is off
unless a start asks for it. The extension and the service themselves have not been compiled for or run on the machine."""
import re
import os, plistlib, re, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]


def build(fails=(), unsigned=False, env=None):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'bin').mkdir()
        (work / 'bin/xcrun').write_text('#!/bin/sh\nout=; for a in "$@"; do [ "$prev" = -o ] && out=$a; prev=$a; done\necho "$*" >> "%s"\ncase "$*" in %s esac\necho program > "$out"\n' % (
            work / 'calls', ' '.join(f'*{word}*) echo "error: made up"; exit 1;;' for word in fails)))
        (work / 'bin/codesign').write_text('#!/bin/sh\necho "$*" >> "%s"\ncase "$*" in *--display*) echo "Page size=%s" >&2; %s;; esac\nexit 0\n' % (
            work / 'signed', '16384' if unsigned else '4096', 'echo com.apple.private.cmio.extension.configuration'))
        for name in ('xcrun', 'codesign'):
            (work / 'bin' / name).chmod(0o755)
        done = subprocess.run([sys.executable, str(root / 'tools/build-camera.py'), str(work / 'out')], capture_output=True, text=True,
                              env=dict(os.environ, PATH=str(work / 'bin') + os.pathsep + os.environ['PATH'], **(env or {})))
        files = sorted(p.relative_to(work / 'out').as_posix() for p in (work / 'out').rglob('*') if p.is_file())
        calls = (work / 'calls').read_text().splitlines() if (work / 'calls').exists() else []
        signed = (work / 'signed').read_text().splitlines() if (work / 'signed').exists() else []
        job = plistlib.loads((work / 'out/Library/LaunchAgents/org.surface.camera.plist').read_bytes())
        info = plistlib.loads((work / 'out/camera/SurfaceCamera.systemextension/Contents/Info.plist').read_bytes()) if 'camera/SurfaceCamera.systemextension/Contents/Info.plist' in files else None
        return done, files, calls, signed, job, info


PROGRAM = 'camera/SurfaceCamera.systemextension/Contents/MacOS/SurfaceCamera'
done, files, calls, signed, job, info = build()
assert done.returncode == 0 and 'WARNING' not in done.stdout and 'Camera: ' in done.stdout, done.stdout + done.stderr
assert files == ['Library/LaunchAgents/org.surface.camera.plist', 'camera/SurfaceCamera.systemextension/Contents/Info.plist', PROGRAM], files
assert len(calls) == 2 and ' clang ' in calls[0] and 'surface_colour.c' in calls[0] and ' clang++ ' in calls[1] and 'SurfaceCameraExtension.mm' in calls[1]
assert all('arm64-apple-macos14.0' in call for call in calls) and '-framework CoreMediaIO' in calls[1] and '-fobjc-arc' in calls[1] and '-Werror' not in calls[1]
assert any('--pagesize 4096' in line and '--entitlements' in line and line.endswith('SurfaceCamera.systemextension') for line in signed), signed
# The job names the extension to CoreMediaIO's register assistant and starts the program where the kernel puts it.
assert job['ProgramArguments'] == ['/private/var/ngpu/' + PROGRAM] and job['MachServices'] == {'org.surface.camera': True} and 'Disabled' not in job
assert job['LaunchEvents'] == {'com.apple.cmio.registerassistantservice.system-extensions.matching': {'org.surface.camera': {'CMIOExtensionBundleIdentifier': 'org.surface.camera'}}}
assert info['CMIOExtension'] == {'CMIOExtensionMachServiceName': 'org.surface.camera'} and info['CFBundleIdentifier'] == 'org.surface.camera' and info['CFBundlePackageType'] == 'SYSX'
assert max(len(name) for name in files) <= 150

# What does not compile, or is not signed for this machine's pages, costs the extension alone; an earlier build's job is switched off.
for broken in (dict(fails=['SurfaceCameraExtension.mm']), dict(fails=['surface_colour.c']), dict(unsigned=True)):
    done, files, calls, signed, job, info = build(**broken)
    assert done.returncode == 0 and "the cameras' extension for macOS was NOT built" in done.stdout, done.stdout
    assert files == ['Library/LaunchAgents/org.surface.camera.plist'] and job.get('Disabled') is True and job['ProgramArguments'] == ['/usr/bin/true'], (files, job)
done, files, calls, signed, job, info = build(env={'SURFACE_CAMERA': '0'})
assert done.returncode == 0 and 'WARNING' not in done.stdout and not calls and job.get('Disabled') is True and len(files) == 1

script = (root / 'tools/build-camera.py').read_text()
service = (root / 'package/yoga-usb/SurfaceCameraService.cpp').read_text()
camera = (root / 'package/yoga-usb/SurfaceCamera.cpp').read_text()
extension = (root / 'package/camera/SurfaceCameraExtension.mm').read_text()
# The rights the extension is signed with are the ones the kernel's service asks for, and the service asks for both.
assert "'com.apple.private.cmio.extension.configuration': True" in script and "'SurfaceCameraClient'" in script
assert 'extension == kOSBooleanTrue && named' in service and 'kClientClass[] = "SurfaceCameraClient"' in service
assert 'IOServiceMatching("SurfaceCamera")' in extension and 'service->setName("SurfaceCamera")' in service
# Off unless asked for, and published once; the pictures' memory goes out read-only.
assert 'surfaceSwitch("camera", 1) != 1u' in service and 'kIOMapReadOnly | kIOMapWriteCombineCache' in service
# One client; when it goes, the stream stops: every way out of the client calls let().
assert len(re.findall(r'\blet\(\);', service)) >= 4 and 'if (streaming_) surface_camera_stream_stop();' in service
# The kernel's stream: sensor and light off and the memory wiped when it ends, by any way; an end after five silent seconds.
body = camera[camera.index('void streamBody('):camera.index('void streamSleep(')]
assert body.index('cam_sensor_off(') < body.index('cam_receive_stop(') < body.index('cam_down(') < body.rindex('streamWipe();') and 'no picture for five seconds' in body
assert body.count('IOLog(') == 6 and 'gMemory +' not in body                                   # counts in the log, never a picture's content
# 2026-12-28: what the extension took of the pictures, and its own count of where a picture's time went (eight numbers, given before the
# stop); the kernel divides by the pictures handed on and never by nothing.
assert 'the extension took %llu pictures and %llu passed it by' in body and 'const uint64_t n = said[0] ? said[0] : 1;' in body
assert 'gKernel.tell(_said);' in extension and extension.index('gKernel.tell(_said);') < extension.index('gKernel.stop();\n    gTaken = false;')
# Later that day, after build aa133c7 (a picture's copy took 36 ms, and the colours were wrong): the copy is made by six threads, in
# whole cache lines and all of the picture; the sensor's window is set as Linux's driver sets it when a stream starts; the pattern can
# be given by hand and is the port's own without that; and the last picture's colour goes to the log as numbers (call 5).
assert 'constexpr size_t kCopies = 6;' in extension and 'dispatch_apply(kCopies,' in extension and 'part + 1 == kCopies ? pictureBytes' in extension
assert extension.index('surface_colour_pattern pattern();') < extension.index('class Kernel {') and 'shape->pattern = pattern();' in extension
assert 'read < 1 || read > 4) return SURFACE_COLOUR_GRBG;' in extension and 'int surface_camera_pattern = 0;' in (root / 'package/yoga-usb/surface_optim_ctl.c').read_text()
sensor = (root / 'package/yoga-usb/surface_camera.c').read_text()
start = sensor[sensor.index('int cam_sensor_start('):]
assert start.index('cam_ov02c10_2lane))') < start.index('0x3810, 1, 2);') < start.index('0x3812, 1, 2);') < start.index('cam_sensor_light(io, which')
assert "read as pattern %llu" in body and 'gKernel.show(_seen);' in extension and extension.index('gKernel.show(_seen);') < extension.index('gKernel.stop();\n    gTaken = false;')
# Every camera has a legacy name; none is described as built in unless kern.surface_camera_way says so (3), and the kernel has it at 0 (Photo Booth
# stayed with the first picture of the one that was, build 9086de5).
# 2026-12-28, as the OnePlus Pad 2 Pro port's extension tells it, with which Photo Booth runs: the legacy name is the identifier's own
# text, a camera is not suspended, a stream says its longest frame duration.
assert 'legacyDeviceID:nil' not in extension and 'legacyDeviceID:identifier.UUIDString' in extension and 'legacyID' not in extension
assert 'sysctlbyname("kern.surface_camera_way"' in extension and 'way() == 1 ? kIOAudioDeviceTransportTypeVirtual : _first && way() == 3 ? kIOAudioDeviceTransportTypeBuiltIn : kIOAudioDeviceTransportTypeOther' in extension
assert extension.count('CMIOExtensionPropertyDeviceIsSuspended') == 2 and 'answer.suspended = @NO;' in extension
assert extension.count('CMIOExtensionPropertyStreamMaxFrameDuration') == 2 and 'answer.maxFrameDuration = ' in extension
assert 'manufacturer = @"UniXNU Surface Pro 12-inch"' in extension and 'Apple Inc' not in extension
assert 'int surface_camera_way = 0;' in (root / 'package/yoga-usb/surface_optim_ctl.c').read_text()
# 2026-12-28, after build e40043d (a recording stopped as it began): an encoder may keep more pictures than are made at the start; and the
# front camera's picture is turned round only for who asks for it.
assert 'constexpr int kMostBuffers = 48;' in extension and 'AllocationThresholdKey : @(kMostBuffers)' in extension and 'MinimumBufferCountKey : @(kBuffers)' in extension
assert 'const int turned = _which == 0 ? mirror() : rear();' in extension and 'read >= 0 && read <= 3 ? read : 3;' in extension and 'int surface_camera_rear = 3;' in (root / 'package/yoga-usb/surface_optim_ctl.c').read_text() and '&& read == 1;' in extension and 'int surface_camera_mirror = 0;' in (root / 'package/yoga-usb/surface_optim_ctl.c').read_text()
# The extension keeps no picture: no file, no picture in a log line, and its copy is cleared.
assert not re.search(r'fopen|NSFileHandle|NSFileManager|writeToFile|writeToURL|NSData|ofstream', extension) and 'memset(raw.data(), 0, raw.size());' in extension
assert all('%{public}@' in line or 'camera %u' in line or 'cameras from' in line or 'a camera was' in line for line in extension.splitlines() if 'os_log' in line and 'os_log_create' not in line and 'os_log_t' not in line and '#import' not in line)
# The calls and their counts are the same on both sides.
for selector, inputs, outputs in ((0, 0, 3), (1, 1, 4), (2, 0, 0), (3, 2, 3), (4, 8, 0), (5, 8, 0)):
    assert f'selector == {selector} && a->scalarInputCount == {inputs} && a->scalarOutputCount == {outputs}' in service
assert 'IOConnectCallScalarMethod(connection_, 0, nullptr, 0, out, &count)' in extension and 'IOConnectCallScalarMethod(connection_, 1, in, 1, out, &count)' in extension
assert 'IOConnectCallScalarMethod(connection_, 2, nullptr, 0, nullptr, nullptr)' in extension and 'IOConnectCallScalarMethod(connection_, 3, in, 2, out, &count)' in extension and 'IOConnectCallScalarMethod(connection_, 4, said, 8, nullptr, nullptr)' in extension and 'IOConnectCallScalarMethod(connection_, 5, seen, 8, nullptr, nullptr)' in extension
# 2026-12-29: the largest picture can be left out (kern.surface_camera_wide=0): the formats offered are numbered by themselves, each knows its
# shape, and the program ends itself for the new setting only when no camera runs.
assert 'int surface_camera_wide = 1;' in (root / 'package/yoga-usb/surface_optim_ctl.c').read_text() and 'bool offered(size_t n) { return gWide || kShapes[n].width != 1920; }' in extension
assert '_shapeOf[_offered++] = static_cast<uint32_t>(n);' in extension and 'index.unsignedIntegerValue < _offered' in extension and extension.count('if (!offered(n)) continue;') == 1
assert 'if (wideNow() != gWide && gRunning.load() == 0) exit(0);' in extension and extension.count('++gRunning;') == 1 and extension.count('--gRunning;') == 1
# The shapes of 3:2 (Photo Booth's view) come out of the middle 1620 of the width: nothing wider than the sensor's cut, all even.
shapes = [tuple(map(int, t)) for t in re.findall(r'\{(\d+), (\d+), ([01])\}', extension[extension.index('constexpr Shape kShapes[]'):extension.index('constexpr size_t kShapeCount')])]
assert shapes[:2] == [(1280, 720, 1), (1920, 1080, 0)] and (1620, 1080, 0) in shapes and (1080, 720, 1) in shapes
assert all(w % 2 == 0 and h % 2 == 0 and (w // 2 * 3 if t else w) <= 1920 and (h // 2 * 3 if t else h) == 1080 for w, h, t in shapes)
assert max((w * h, w, h) for w, h, t in shapes if w != 1920)[1:] == (1620, 1080)
assert 'kShapes[_chosen.load()]' not in extension and '_pools[_chosen' not in extension and '_descriptions[_chosen' not in extension
print('PASS: cameras for macOS: the build and its three ways to fail, the job and the rights, on unless switched off, one client, sensor off and memory wiped at the end')
