#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the native Metal plugin for the Adreno X2-45 and lay it out for the GPU addon (branch native-metal).

The plugin is NativeMetal (AIR -> NIR -> ir3 and PM4 in the process, no Vulkan) from the owner's fork of the
component, olunx/NativeMetal branch surface-x2-45: the Gen8 work of deanu/NativeMetal-A830 with this machine's
chip. The fork's own tools/build-bundle does the build (Mesa's compiler libraries at the fork's pinned tree, the
Rust library, the emitters, the plugin, the pointer-signing rewrite, an ad hoc signature of 4 KiB pages). Two
things are set from here:

  NM_FFI_FEATURES=""   the library is built WITHOUT a830-direct. With it the transport talks to the A830's own
                       kernel driver and never probes the tunnel (open type 0x4147) that this port's kernel
                       service, the framework's Adreno740 with the Gen8 backend, serves.
  NM_CARGO_TOOLCHAIN   the toolchain the framework's builds use (1.98.0 with RUSTC_BOOTSTRAP=1) when it is
                       installed, else the default one.

Output: OUT/GPUBundles/NMAdrenoMetal.bundle, a directory in the addon's layout for
tools/build-surface-gpu-addon-ci.py --extra. The everyday plugin (NativeAdrenoMetal.bundle, AdrenoMetal over
Turnip) stays in the addon and stays the default; the kernel names this one to macOS only with metal:1 in
surface-on (package/yoga-usb/YogaAdrenoRuntime.cpp), which one menu entry sets.

A finished build is kept in CACHE/<revision>/ and used again for the same revision: the Mesa libraries and the
Rust library take several minutes. Needs the network the first time (the fork on GitHub, Mesa from the mirror
the fork names, the pointer-signing script from UniXNU/UniXNU). Nothing here runs on a GPU, and the plugin has
not run on the device.
"""
import argparse
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys

PIN = {
    'repository': 'https://github.com/olunx/NativeMetal.git',
    'branch': 'surface-x2-45',
    'commit': '69c5f7d413fb069bece12c46f6a330aabce69019',
}
BUNDLE = 'NMAdrenoMetal.bundle'
# What the kernel publishes for metal:1 (YogaAdrenoRuntime.cpp); the bundle must answer to both.
PLUGIN_NAME = 'NMAdrenoMetal'
PLUGIN_CLASS = 'NMAdrenoMetalDevice'


def run(*command, **kwargs):
    print('+', ' '.join(str(c) for c in command), flush=True)
    subprocess.run([str(c) for c in command], check=True, **kwargs)


def checkout(source):
    """The fork at the pinned revision, with nothing else in the work tree (the fork's build refuses a changed one)."""
    if not (source / '.git').is_dir():
        source.mkdir(parents=True, exist_ok=True)
        run('git', 'init', '--quiet', source)
    head = subprocess.run(['git', '-C', str(source), 'rev-parse', '--verify', '--quiet', 'HEAD'], capture_output=True, text=True).stdout.strip()
    if head != PIN['commit']:
        run('git', '-C', source, 'fetch', '--quiet', '--depth', '1', PIN['repository'], PIN['commit'])
        run('git', '-C', source, 'checkout', '--quiet', '--force', '--detach', 'FETCH_HEAD')
    head = subprocess.check_output(['git', '-C', str(source), 'rev-parse', 'HEAD'], text=True).strip()
    if head != PIN['commit']:
        raise SystemExit(f'The NativeMetal checkout is at {head}, not at the pinned {PIN["commit"]}')
    dirty = subprocess.check_output(['git', '-C', str(source), 'status', '--porcelain', '--untracked-files=normal'], text=True).strip()
    if dirty:
        raise SystemExit(f'The NativeMetal checkout {source} has changes of its own:\n{dirty}\nRemove the directory and build again.')


def toolchain():
    """As scripts/build-native-metal-plugin.py of the framework: an override, else 1.98.0 if installed, else the default."""
    if 'NM_CARGO_TOOLCHAIN' in os.environ:
        return os.environ['NM_CARGO_TOOLCHAIN']
    rustup = shutil.which('rustup')
    if rustup:
        listed = subprocess.run([rustup, 'toolchain', 'list'], capture_output=True, text=True).stdout
        if re.search(r'^1\.98\.0', listed, re.M):
            return '+1.98.0'
    return ''


def check_bundle(bundle, tag):
    """What can be checked without the machine: the recorded build, the names the kernel publishes, the chip."""
    binary = bundle / 'Contents/MacOS' / PLUGIN_NAME
    if not binary.is_file():
        raise SystemExit(f'No plugin binary at {binary}')
    record = dict(line.split('=', 1) for line in tag.read_text().splitlines() if '=' in line)
    if record.get('nativemetal') != PIN['commit']:
        raise SystemExit(f'The bundle was built from {record.get("nativemetal")}, not from the pinned {PIN["commit"]}')
    if record.get('ffi_features') != 'none':
        raise SystemExit(f'The bundle was built with the features {record.get("ffi_features")!r}: with a830-direct it cannot reach this kernel')
    info = plistlib.loads((bundle / 'Contents/Info.plist').read_bytes())
    if info.get('MetalPluginName') != PLUGIN_NAME or info.get('MetalPluginClassName') != PLUGIN_CLASS or info.get('CFBundleExecutable') != PLUGIN_NAME:
        raise SystemExit(f'The bundle does not answer to the names the kernel publishes: {info}')
    data = binary.read_bytes()
    if data[:4] not in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe'):
        raise SystemExit(f'{binary} is not a Mach-O file')
    if b'Qualcomm Adreno X2-45' not in data:
        raise SystemExit('The plugin does not carry the X2-45: built from another source than the fork\'s branch')
    if not (bundle / 'Contents/_CodeSignature/CodeResources').is_file():
        raise SystemExit('The bundle is not signed')
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--tree', type=Path, help='Resolved UniXNU tree directory (its .cache has meson and the Mesa build tools)')
    parser.add_argument('--cache', type=Path, help='Directory kept between builds')
    parser.add_argument('out', nargs='?', type=Path, help='Output directory in the addon layout')
    parser.add_argument('--print-pin', action='store_true', help='Print the pinned revision and exit')
    args = parser.parse_args()
    if args.print_pin:
        print(PIN['commit'])
        return
    if not (args.tree and args.cache and args.out):
        parser.error('--tree, --cache and the output directory are required')

    cache = args.cache.resolve()
    kept = cache / PIN['commit']
    if (kept / BUNDLE).is_dir() and (kept / 'build-tag.txt').is_file():
        print(f'Native Metal plugin: the build of {PIN["commit"][:7]} in {kept} is used again', flush=True)
    else:
        if sys.platform != 'darwin':
            raise SystemExit('The plugin is built on macOS (Xcode\'s arm64e toolchain); this is another system')
        source = cache / 'NativeMetal'
        checkout(source)
        tree = args.tree.resolve()
        # meson and Mesa's build tools (a current bison among them) are those the everyday plugin's build puts into the
        # tree's .cache. A tree that has never built that plugin has none yet.
        missing = [name for name in ('.cache/mesa-venv/bin/meson', '.cache/mesa-tools/bin') if not (tree / name).exists()]
        if missing:
            raise SystemExit(f'{tree} has no {" and no ".join(missing)}: they come with the everyday plugin\'s build. '
                             'Build once with SURFACE_NATIVE_METAL=0, then again without it.')
        env = dict(os.environ, NM_FFI_FEATURES='', NM_CARGO_TOOLCHAIN=toolchain(), RUSTC_BOOTSTRAP='1')
        env['PATH'] = f'{tree / ".cache/mesa-tools/bin"}:{tree / ".cache/mesa-venv/bin"}:{env["PATH"]}'
        if 'LLVM_OBJCOPY' not in env:
            objcopy = next((p for p in ('/opt/homebrew/opt/llvm/bin/llvm-objcopy', shutil.which('llvm-objcopy') or '') if p and Path(p).exists()), None)
            if not objcopy:
                raise SystemExit('llvm-objcopy is required (the Rust library\'s symbols are renamed for arm64e): brew install llvm')
            env['LLVM_OBJCOPY'] = objcopy
        for tool in ('meson', 'ninja', 'cargo'):
            if not shutil.which(tool, path=env['PATH']):
                raise SystemExit(f'{tool} is required and was not found (looked in the tree\'s .cache and PATH)')
        print(f'Native Metal plugin: building {PIN["commit"][:7]} without a830-direct, toolchain {env["NM_CARGO_TOOLCHAIN"] or "default"} '
              '(the first build fetches and builds Mesa\'s compiler libraries: several minutes)', flush=True)
        log = cache / 'build-bundle.log'
        with log.open('w') as sink:
            process = subprocess.Popen(['bash', 'tools/build-bundle'], cwd=source, env=env, stdout=subprocess.PIPE,
                                       stderr=subprocess.STDOUT, text=True, errors='replace')
            built = None
            for line in process.stdout:
                sink.write(line)
                sys.stdout.write(line)
                found = re.match(r'=== NMAdrenoMetal\.bundle built at (.+) ===', line)
                if found:
                    built = Path(found[1])
            code = process.wait()
        if code or not built:
            raise SystemExit(f'The fork\'s tools/build-bundle ended with {code}; its whole output is in {log}')
        check_bundle(built / BUNDLE, built / 'build-tag.txt')
        if kept.exists():
            shutil.rmtree(kept)
        kept.mkdir(parents=True)
        shutil.copytree(built / BUNDLE, kept / BUNDLE, symlinks=True)
        for name in ('build-tag.txt', 'sha256.txt', 'pac-rewrite.txt', 'build-version.txt'):
            if (built / name).is_file():
                shutil.copyfile(built / name, kept / name)

    record = check_bundle(kept / BUNDLE, kept / 'build-tag.txt')
    target = args.out / 'GPUBundles' / BUNDLE
    if args.out.exists():
        shutil.rmtree(args.out)
    target.parent.mkdir(parents=True)
    shutil.copytree(kept / BUNDLE, target, symlinks=True)
    size = sum(p.stat().st_size for p in target.rglob('*') if p.is_file())
    print(f'Native Metal plugin ready: {target} ({size} bytes), NativeMetal {record["nativemetal"][:7]}, Mesa {record.get("mesa", "?")[:7]}, '
          f'features {record["ffi_features"]}. Not the default: a start names it only with metal:1 in surface-on.', flush=True)


if __name__ == '__main__':
    main()
