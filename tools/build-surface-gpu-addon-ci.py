#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the macOS 27.3 Metal plugin for the Adreno X2-45 and pack it as the boot payload's GPU addon.

The inherited build (tools/build-yoga-gpu-addon-ci.py) produces UniXNU/NativeMetal V2, whose command emitter is
written for the A7xx register layout and cannot drive an A8xx core. This script builds the framework's other
macOS path instead, the one scripts/build-boot-runtime.py build_plugin('macos27') takes: the Metal frontend of
drivers/AdrenoMetal over the pinned metal2vulkan runtime and Mesa Turnip with the Darwin kernel backend. The
pinned Mesa already has the A8xx generation; this repository adds one device entry for the two-slice X2-45
(patches/mesa-surface/x2-45.patch), registered in the tree's patch list so the framework's own patch
validation covers it.

Output: the NGPUADD2 addon (bundle below GPUBundles/, publish marker) and the base trust cache extended by one
module with the bundle's code-directory hashes. Nothing here runs on a GPU.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import zlib

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parent
X2_SOURCE = 'patches/mesa-surface/x2-45.patch'
X2_PATCH = 'patches/mesa/surface-x2-45.patch'

_spec = importlib.util.spec_from_file_location('yoga_gpu_addon', HERE / 'build-yoga-gpu-addon-ci.py')
yoga = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(yoga)
run, checkout = yoga.run, yoga.checkout


OUTLINER_OFF = '-Cllvm-args=-enable-machine-outliner=never'


def run_logged(command, env=None):
    """Run a command, echo its output and return (exit status, output)."""
    print('+', ' '.join(str(c) for c in command), flush=True)
    process = subprocess.Popen([str(c) for c in command], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    lines = []
    for line in process.stdout:
        sys.stdout.write(line)
        lines.append(line)
    sys.stdout.flush()
    return process.wait(), ''.join(lines)


def describe_rejected_branch(image, output):
    """Print the code the framework's pointer-authentication rewriter refused to classify, and its callers.

    The image is this build's own plugin (Rust bridge and Objective-C frontend); nothing of the system is read."""
    match = re.search(r'unclassified br x(\d+) at (0x[0-9a-f]+) in (\S+) \[(0x[0-9a-f]+)\.\.(0x[0-9a-f]+)\)', output)
    if not match or not image.is_file():
        return
    start, end = int(match[4], 16), int(match[5], 16)
    text = subprocess.run(['xcrun', 'llvm-objdump', '-d', '--no-show-raw-insn', str(image)], capture_output=True, text=True).stdout
    if not text:
        text = subprocess.run(['xcrun', 'otool', '-tV', str(image)], capture_output=True, text=True).stdout
    listing = text.splitlines()
    address = re.compile(r'^\s*([0-9a-f]+)[:\s]')

    def at(line):
        found = address.match(line)
        return int(found[1], 16) if found else None

    print(f'--- rejected branch: br x{match[1]} at {match[2]} in {match[3]} ---', flush=True)
    for line in listing:
        where = at(line)
        if where is not None and start - 8 <= where < end + 8:
            print('   ', line.strip())
    target = re.compile(r'\b(bl?|b\.\w+|cbn?z|tbn?z)\b.*\b0x%x\b' % start)
    callers = [index for index, line in enumerate(listing) if target.search(line)]
    print(f'--- {len(callers)} references to {start:#x}; context of the first 6 ---', flush=True)
    for index in callers[:6]:
        low = index
        while low > 0 and index - low < 400 and not listing[low].rstrip().endswith(':'):
            low -= 1
        print('   in', listing[low].strip())
        for line in listing[max(low + 1, index - 28):index + 3]:
            print('   ', line.strip())
        print('    ...', flush=True)


def build_plugin(tree, plugin):
    """build-adreno-metal-plugin.py for macOS 27, with the Rust machine outliner off.

    The framework's rust-pac-rewrite.py refuses any indirect branch it cannot prove to be a jump table or an
    inter-procedural call (it fails closed). With the outliner on, an indirect call of the standard library's
    panic path ends up in a shared three-instruction fragment whose origin the rewriter cannot see (CI run
    50729346638). With the outliner off the same call sits in its own function and the unchanged rewriter
    classifies every branch. Only code generation changes."""
    command = [sys.executable, tree / 'scripts/build-adreno-metal-plugin.py', '--target', 'macos27', '--no-replay']
    image = plugin / 'NativeAdrenoMetal.bundle/Contents/MacOS/NativeAdrenoMetal'
    flags = (os.environ.get('RUSTFLAGS', '') + ' ' + OUTLINER_OFF).strip()
    status, output = run_logged(command, env=dict(os.environ, RUSTFLAGS=flags))
    if status:
        if 'FAIL-CLOSED' in output:
            describe_rejected_branch(image, output)
        raise SystemExit(f'build-adreno-metal-plugin.py failed ({status})')
    print(f'Plugin built with {OUTLINER_OFF}', flush=True)


def add_files(addon, directory):
    """The files of a directory at the end of an NGPUADD2 archive (scripts/make-gpu-addon.py has the layout); the configuration is for root alone."""
    data = addon.read_bytes()
    count, total = struct.unpack_from('<I', data, 8)[0], struct.unpack_from('<Q', data, 16)[0]
    if data[:8] != b'NGPUADD2' or total != len(data):
        raise SystemExit('Not an NGPUADD2 archive')
    padded = lambda b: b + bytes(-len(b) % 8)
    body = data[24:]
    for path in sorted(p for p in directory.rglob('*') if p.is_file()):
        name = path.relative_to(directory).as_posix().encode() + b'\0'
        content = path.read_bytes()
        packed = zlib.compress(content, 9)
        mode = 0o755 if path.parent.name in ('bin', 'sbin', 'MacOS') or path.suffix == '.dylib' else 0o600 if path.suffix == '.conf' else 0o644
        body += struct.pack('<IIQQ', len(name), mode, len(content), len(packed)) + padded(name) + padded(packed)
        count += 1
        print(f'{mode:o} {len(content):>10} {name[:-1].decode()}')
    addon.write_bytes(b'NGPUADD2' + struct.pack('<IIQ', count, 0, 24 + len(body)) + body)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', required=True, type=Path, help='Resolved UniXNU tree directory')
    parser.add_argument('--base-trust', required=True, type=Path, help='Verified 3-module 26C91 trustcache')
    parser.add_argument('--gpu-addon', required=True, type=Path, help='Output NGPUADD2 gpuaddon path')
    parser.add_argument('--wifi-service', type=Path, help='Directory of tools/build-wifi-service.py, added to the addon')
    parser.add_argument('--extra', type=Path, action='append', default=[], help='Another directory in the same layout (tools/build-cell-menu.py)')
    parser.add_argument('--native-metal', type=Path, help='Cache directory: build the native Metal plugin too (tools/build-native-metal.py) and add it')
    parser.add_argument('--out-trust', required=True, type=Path, help='Output 4-module extended trustcache path')
    args = parser.parse_args()

    tree = args.tree.resolve()
    if hashlib.sha256(args.base_trust.read_bytes()).hexdigest() != yoga.BASE_TRUST_SHA256:
        raise SystemExit('Base 26C91 TrustCache digest mismatch')
    sys.path.insert(0, str(tree / 'scripts'))
    from mesa_patch_identity import validate_recorded_patches

    def script(name, *arguments, **kwargs):
        run(sys.executable, tree / 'scripts' / name, *arguments, **kwargs)

    # 0. This repository's patch to the plugin frontend (the render server's telemetry rows, problem rows first).
    # and what Core Image needs of a compile of source text (0003; Photo Booth ended by itself without it).
    frontend = tree / 'drivers/AdrenoMetal'
    # A checkout an earlier build patched goes back to its pinned revision first: a patch edited since would fit neither way, and a file one of
    # them adds would be in its way.
    top = subprocess.run(['git', '-C', str(frontend), 'rev-parse', '--show-toplevel'], capture_output=True, text=True).stdout.strip()
    if top and Path(top).resolve() == frontend.resolve():
        run('git', '-C', frontend, 'checkout', '--quiet', '--', '.')
        run('git', '-C', frontend, 'clean', '--quiet', '-fd')
    for patch in sorted((DEVICE / 'patches/adreno-metal').glob('*.patch')):
        if subprocess.run(['git', '-C', str(frontend), 'apply', '--check', str(patch)], capture_output=True).returncode == 0:
            run('git', '-C', frontend, 'apply', patch)
        elif subprocess.run(['git', '-C', str(frontend), 'apply', '--reverse', '--check', str(patch)], capture_output=True).returncode:
            raise SystemExit(f'{patch.name} does not apply to drivers/AdrenoMetal')
    if 'metal-rows=1' not in (frontend / 'NativeAdrenoMetalPlugin.mm').read_text():
        raise SystemExit('The render-server rows patch is missing from drivers/AdrenoMetal')
    if 'compiler-extra-args-v1' not in (frontend / 'NativeBridgeMetalFrontend.mm').read_text() or not (frontend / 'AirSignature.h').is_file():
        raise SystemExit('The Core Image patch is missing from drivers/AdrenoMetal')

    # 1. The pinned translator, and the bridge manifest (patched source, fixtures) the framework writes first.
    translator = json.loads((tree / 'scripts/data/gpu-metal-vulkan-inputs.json').read_text())['translator']
    checkout(tree / '.cache/gpu-reference/metal2vulkan', translator)
    script('build-adreno-metal-bridge.py', '--target', 'macos27', '--manifest-only')

    # 2. Pinned Mesa with the framework's recorded patches plus the X2-45 device entry of this repository.
    pins_path = tree / 'scripts/data/adreno-compiler-inputs.json'
    pins = json.loads(pins_path.read_text())
    # A device directory named patches/mesa would replace the framework's whole Mesa patch directory in the
    # assembled tree, so the entry lives under another name here and is added to the tree's directory by file.
    shutil.copyfile(DEVICE / X2_SOURCE, tree / X2_PATCH)
    missing = [patch for patch in pins['patches'] if not (tree / patch).is_file()]
    if missing:
        raise SystemExit(f'Recorded Mesa patches missing from the tree: {missing}')
    if X2_PATCH not in pins['patches']:
        pins['patches'].append(X2_PATCH)
        pins_path.write_text(json.dumps(pins, indent=2) + '\n')
    mesa = tree / '.cache/mesa-work'
    fresh = checkout(mesa, pins['mesa'])
    if not fresh:
        # A checkout an earlier build patched. The framework's patch list can have changed since (the framework upgrade of
        # 2026-12-25 added three at the same Mesa revision): the checkout then holds another list's patches, which the
        # framework's validation refuses. Put it back as the pinned revision has it and patch it again.
        try:
            validate_recorded_patches(tree, mesa, pins)
        except SystemExit as stale:
            print(f'The Mesa checkout does not hold the present patch list ({str(stale).splitlines()[0]}): patching it afresh', flush=True)
            run('git', '-C', mesa, 'checkout', '--quiet', '--', '.')
            run('git', '-C', mesa, 'clean', '--quiet', '-fd')
            fresh = True
    if fresh:
        for patch in pins['patches']:
            run('git', '-C', mesa, 'apply', tree / patch)
    validate_recorded_patches(tree, mesa, pins)
    devices = (mesa / 'src/freedreno/common/freedreno_devices.py').read_text()
    if 'chip_id=0x44060020' not in devices:
        raise SystemExit('The X2-45 device entry is missing from the Mesa checkout')
    venv = tree / '.cache/mesa-venv'
    if not (venv / 'bin/python').is_file():
        run(sys.executable, '-m', 'venv', venv)
    run(venv / 'bin/python', '-m', 'pip', 'install', '-q', '-r', tree / 'scripts/requirements-adreno-compiler.txt')

    # 3. Turnip for arm64e macOS 27 with the Darwin kernel backend, then the plugin (which builds the Rust bridge).
    script('build-turnip-darwin.py', '--target', 'macos27')
    plugin = tree / 'build/adreno-metal-plugin-macos27'
    build_plugin(tree, plugin)
    bundle = plugin / 'NativeAdrenoMetal.bundle'
    turnip = [p for p in bundle.rglob('libvulkan_freedreno.dylib')]
    if not (bundle / 'Contents/MacOS/NativeAdrenoMetal').is_file() or len(turnip) != 1:
        raise SystemExit(f'Unexpected plugin layout below {bundle}: turnip={turnip}')
    manifest = bundle / 'Contents/Resources/gpu-build.json'
    print('gpu-build.json:', manifest.read_text() if manifest.is_file() else 'missing', flush=True)
    for path in sorted(p for p in bundle.rglob('*') if p.is_file()):
        print(f'  {path.relative_to(plugin)}  {path.stat().st_size}', flush=True)

    # The native Metal plugin needs meson and Mesa's build tools, which the steps above have put into the tree's .cache. Until 2026-12-31 one
    # start alone drew with it and a failure here took nothing else with it. Both entries draw with it now (metal:1 in board.toml and in
    # boot-menu.toml's entry "day", which is also what goes onto the internal disk), so a bundle without it would have no desktop in
    # either: the build ends here instead.
    if args.native_metal:
        native = args.gpu_addon.parent / 'native-metal'
        shutil.rmtree(native, ignore_errors=True)
        print('Building the native Metal plugin for the X2-45 (NativeMetal from the fork; several minutes the first time, kept afterwards)', flush=True)
        command = [sys.executable, str(DEVICE / 'tools/build-native-metal.py'), '--tree', str(tree), '--cache', str(args.native_metal), str(native)]
        if subprocess.run(command).returncode == 0 and (native / 'GPUBundles/NMAdrenoMetal.bundle').is_dir():
            args.extra.append(native)
        else:
            sys.exit('the native Metal plugin was NOT built, and both menu entries draw with it (metal:1): no bundle is made. '
                     'Send the log; cache/native-metal/build-bundle.log has the plugin\'s own build')

    # 4. Addon and trust cache, as the inherited build packs them (no shader-cache application, no launch daemon).
    args.gpu_addon.parent.mkdir(parents=True, exist_ok=True)
    args.gpu_addon.unlink(missing_ok=True)
    script('make-gpu-addon.py', '--publish', '--no-daemon', '--allow-no-shader-cache', '--prefix', 'GPUBundles',
           str(args.gpu_addon), env=dict(os.environ, ADRENO_PLUGIN_DIR=str(plugin)))
    if args.wifi_service:
        add_files(args.gpu_addon, args.wifi_service)
    for extra in args.extra:
        add_files(args.gpu_addon, extra)
    hashes = yoga.extract_addon_cdhashes(args.gpu_addon)
    args.out_trust.parent.mkdir(parents=True, exist_ok=True)
    script('trust-append-module.py', str(args.base_trust), str(args.out_trust), *hashes)
    extended = args.out_trust.read_bytes()
    yoga.verify_trust_bundle(extended, expected_modules=4)
    print(f'Surface Turnip GPU addon ready: {args.gpu_addon.stat().st_size} bytes, extended trustcache: '
          f'{len(extended)} bytes ({len(hashes)} owner CDHashes), SHA256={hashlib.sha256(extended).hexdigest()}',
          flush=True)


if __name__ == '__main__':
    main()
