#!/usr/bin/env python3
"""Build standalone macOS 27.3 UniXNU/NativeMetal (NativeAdrenoMetalV2: AIR->NIR->IR3 + PM4, zero Vulkan/Turnip)
for Adreno X1-85 (0x43050c01) + NGPUADD2 gpuaddon + 4-module TrustCache."""
import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

# Exact, unchanged Static + System + App 3-module TrustCache bundle from 26C5035r Erase identity.
BASE_TRUST_SHA256 = '6598cbb01d2b66d29b30556fdea481334a02919b507db08c08dcdf0d405b64a1'

# Pinned standalone UniXNU/NativeMetal (zero metal2vulkan, zero Vulkan/Turnip runtime, zero libLLVM).
NATIVEMETAL_PIN = {
    'repository': 'https://github.com/UniXNU/NativeMetal.git',
    'commit': 'aaaa1f9b3eea57bfb38d30433fcd37c8b524a5e9',
}

PM4_SOURCES = (
    'src/ib_writer.cpp',
    'src/emitter.cpp',
    'src/sysmem_3d.cpp',
    'src/gmem_a740.cpp',
    'src/ubwc_a740.cpp',
    'src/descriptors_a740.cpp',
)

AIR_SOURCES = (
    'mtlb_parser.cpp',
    'bitcode_reader.cpp',
    'air_metadata.cpp',
    'air_to_nir.cpp',
    'ir3_pipeline.cpp',
    'air_to_nir_cabi.cpp',
    'air_cache.cpp',
)

# Static Mesa NIR + freedreno IR3 compiler archives ONLY (no Vulkan/Turnip runtime).
MESA_COMPILER_LIBS = (
    'src/freedreno/ir3/libfreedreno_ir3.a',
    'src/freedreno/isa/libir3encode.a',
    'src/freedreno/isa/libir3decode.a',
    'src/freedreno/common/libfreedreno_common.a',
    'src/compiler/nir/libnir.a',
    'src/compiler/isaspec/libisaspec.a',
    'src/compiler/libcompiler.a',
    'src/util/libmesa_util.a',
    'src/c11/impl/libmesa_util_c11.a',
    'src/util/libmesa_util_simd.a',
    'src/util/blake3/libblake3.a',
)

PAC_RENAMES = {
    '_pthread_create': '_nmb_pac_pthread_create',
    '__tlv_atexit': '_nmb_pac_tlv_atexit',
    '_atexit': '_nmb_pac_atexit',
    '___cxa_atexit': '_nmb_pac_cxa_atexit',
    '__dyld_register_func_for_add_image': '_nmb_pac_dyld_register_func_for_add_image',
    '__Unwind_Backtrace': '_nmb_pac_Unwind_Backtrace',
    '_dlsym': '_nmb_pac_dlsym',
}


def run(*cmd, **kwargs):
    print('+', ' '.join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True, **kwargs)


def checkout(path: Path, pin: dict) -> bool:
    if not path.exists():
        path.mkdir(parents=True, exist_ok=True)
        run('git', 'init', '-q', path)
        run('git', '-C', path, 'fetch', '--depth=1', pin.get('mirror', pin['repository']), pin['commit'])
        run('git', '-C', path, 'checkout', '--detach', 'FETCH_HEAD')
        return True
    rev = subprocess.check_output(['git', '-C', str(path), 'rev-parse', 'HEAD'], text=True).strip()
    if rev != pin['commit']:
        raise SystemExit(f'{path}: revision {rev} differs from pin {pin["commit"]}')
    return False


def replace_once(path: Path, old: str, new: str) -> None:
    text = path.read_text()
    if new in text:
        return
    if text.count(old) != 1:
        raise SystemExit(f'Expected 1 match in {path} for:\n{old}')
    path.write_text(text.replace(old, new, 1))


def patch_nativemetal_for_x185(nm: Path) -> None:
    """Admit Adreno X1-85 (0x43050c01), which shares the exact A740 (a7xx_gen2) A6xxGPUInfo in Mesa 85fda3b36405."""
    # 1. Rust schema chip allowlist
    replace_once(
        nm / 'schema/rust/src/resource.rs',
        'pub const ADRENO740_CHIP_ID: u32 = 0x4305_0A01;\n'
        'pub const ADRENO750_CHIP_ID: u32 = 0x4305_1401;\n\n'
        '#[inline]\n'
        'pub const fn is_supported_adreno_chip(chip_id: u32) -> bool {\n'
        '    chip_id == ADRENO740_CHIP_ID || chip_id == ADRENO750_CHIP_ID\n'
        '}',
        'pub const ADRENO740_CHIP_ID: u32 = 0x4305_0A01;\n'
        'pub const ADRENO750_CHIP_ID: u32 = 0x4305_1401;\n'
        'pub const ADRENO_X185_CHIP_ID: u32 = 0x4305_0C01;\n\n'
        '#[inline]\n'
        'pub const fn is_supported_adreno_chip(chip_id: u32) -> bool {\n'
        '    chip_id == ADRENO740_CHIP_ID || chip_id == ADRENO750_CHIP_ID || chip_id == ADRENO_X185_CHIP_ID\n'
        '}',
    )
    # 2. C schema header
    replace_once(
        nm / 'schema/include/native_metal/resource_contract.h',
        '#define NM_ADRENO740_CHIP_ID              UINT32_C(0x43050a01)\n'
        '#define NM_ADRENO750_CHIP_ID              UINT32_C(0x43051401)',
        '#define NM_ADRENO740_CHIP_ID              UINT32_C(0x43050a01)\n'
        '#define NM_ADRENO750_CHIP_ID              UINT32_C(0x43051401)\n'
        '#define NM_ADRENO_X185_CHIP_ID            UINT32_C(0x43050c01)',
    )
    # 3. air-to-nir C ABI header
    replace_once(
        nm / 'cpp/air-to-nir/include/air_to_nir/air_to_nir_cabi.h',
        '#define NM_AIR_CHIP_ADRENO_740      UINT32_C(0x43050a01)\n'
        '#define NM_AIR_CHIP_ADRENO_750      UINT32_C(0x43051401)',
        '#define NM_AIR_CHIP_ADRENO_740      UINT32_C(0x43050a01)\n'
        '#define NM_AIR_CHIP_ADRENO_750      UINT32_C(0x43051401)\n'
        '#define NM_AIR_CHIP_ADRENO_X185     UINT32_C(0x43050c01)',
    )
    # 4. air-to-nir compiler creation: Mesa freedreno_devices.py lists X1-85 as 0xffff43050c01 (a7xx_gen2).
    replace_once(
        nm / 'cpp/air-to-nir/src/air_to_nir_cabi.cpp',
        '    if (chip_id != NM_AIR_CHIP_ADRENO_740 && chip_id != NM_AIR_CHIP_ADRENO_750) {\n'
        '        return NM_AIR_ERR_UNSUPPORTED_CHIP;\n'
        '    }',
        '    const bool is_x185 = (chip_id == NM_AIR_CHIP_ADRENO_X185);\n'
        '    const bool is_a740_gen2 = (chip_id == NM_AIR_CHIP_ADRENO_740) || is_x185;\n'
        '    if (!is_a740_gen2 && chip_id != NM_AIR_CHIP_ADRENO_750) {\n'
        '        return NM_AIR_ERR_UNSUPPORTED_CHIP;\n'
        '    }',
    )
    replace_once(
        nm / 'cpp/air-to-nir/src/air_to_nir_cabi.cpp',
        '    ctx->dev_id.chip_id = chip_id;\n'
        '    const struct fd_dev_info *info = fd_dev_info_raw(&ctx->dev_id);',
        '    ctx->dev_id.chip_id = is_x185 ? (0xffff00000000ull | uint64_t(chip_id)) : uint64_t(chip_id);\n'
        '    const struct fd_dev_info *info = fd_dev_info_raw(&ctx->dev_id);',
    )
    replace_once(
        nm / 'cpp/air-to-nir/src/air_to_nir_cabi.cpp',
        '    if (chip_id == NM_AIR_CHIP_ADRENO_750 ||\n'
        '        (chip_id == NM_AIR_CHIP_ADRENO_740 && !a740_early_preamble_enabled())) {',
        '    if (chip_id == NM_AIR_CHIP_ADRENO_750 ||\n'
        '        (is_a740_gen2 && !a740_early_preamble_enabled())) {',
    )
    replace_once(
        nm / 'cpp/air-to-nir/src/air_to_nir_cabi.cpp',
        '    if (!preamble_consts_disabled() &&\n'
        '        (chip_id == NM_AIR_CHIP_ADRENO_750 ||\n'
        '         (chip_id == NM_AIR_CHIP_ADRENO_740 && a740_preamble_consts_enabled()))) {',
        '    if (!preamble_consts_disabled() &&\n'
        '        (chip_id == NM_AIR_CHIP_ADRENO_750 ||\n'
        '         (is_a740_gen2 && a740_preamble_consts_enabled()))) {',
    )
    # 5. pm4-a740 emitter: treat Adreno X1-85 (a7xx_gen2) identically to A740 for UBWC/SYSMEM/FastSync fast paths.
    emitter_path = nm / 'cpp/pm4-a740/src/emitter.cpp'
    em_text = emitter_path.read_text()
    em_old = 'limits.chip_id == NM_ADRENO740_CHIP_ID'
    em_new = '(limits.chip_id == NM_ADRENO740_CHIP_ID || limits.chip_id == NM_ADRENO_X185_CHIP_ID)'
    if em_new not in em_text:
        em_count = em_text.count(em_old)
        if em_count < 8:
            raise SystemExit(f'Expected >=8 chip_id checks in {emitter_path}, found {em_count}')
        emitter_path.write_text(em_text.replace(em_old, em_new))
        print(f'Patched {em_count} A740_GEN2 chip_id checks in emitter.cpp', flush=True)
    # 6. Mirror nm_v2_oslog_err into plain ASCII inside the sandbox-writable shader cache dir so host analysis sees exact Metal errors without tracev3 LZBITMAP decoding.
    replace_once(
        nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
        '    // Driver messages carry formats, sizes, selectors and error text only, so they are public.\n'
        '    os_log(nm_v2_os_log(), "nmv2-err #%u: %{public}s", seq, msg);\n'
        '}',
        '    // Driver messages carry formats, sizes, selectors and error text only, so they are public.\n'
        '    os_log(nm_v2_os_log(), "nmv2-err #%u: %{public}s", seq, msg);\n'
        '    (void)mkdir("/private/var/tmp/NativeAdrenoMetal.cache", 0777);\n'
        '    int fd = open("/private/var/tmp/NativeAdrenoMetal.cache/nmv2-err.log", O_WRONLY | O_CREAT | O_APPEND, 0666);\n'
        '    if (fd >= 0) {\n'
        '        char line[640];\n'
        '        int ln = snprintf(line, sizeof(line), "NMV2ERR pid=%d seq=%u: %s\\n", (int)getpid(), seq, msg);\n'
        '        if (ln > 0) { ssize_t nw = write(fd, line, (size_t)(ln < (int)sizeof(line) ? ln : (int)sizeof(line) - 1)); (void)nw; }\n'
        '        close(fd);\n'
        '    }\n'
        '}',
    )
    # 7. Withhold 10-bit/XR10 capabilities matching AdrenoMetal NativeMetalCapabilities.rs so macOS 27.3
    # WindowServer prefers 8-bit BGRA scanout, and ALSO map XR10 pixel formats (550..555) in
    # nm_v2_map_mtl_pixel_format() + plane-1 R8Unorm so if SkyLight still wraps an XR10 / 'b3a8'
    # composite destination IOSurface, it never receives nil / SIGABRT.
    replace_once(
        nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
        '- (BOOL)supportsBGR10A2 { return YES; }\n'
        '- (BOOL)supportsExtendedXR10Formats { return YES; }',
        '- (BOOL)supportsBGR10A2 { return NO; }\n'
        '- (BOOL)supportsExtendedXR10Formats { return NO; }\n'
        '- (BOOL)isRGB10A2GammaSupported { return NO; }',
    )
    replace_once(
        nm / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
        '    const uint16_t fmt = bindBiPlanarYCbCr ? ycbcrFmt : nm_v2_map_mtl_pixel_format(rawMtlFmt);',
        '    if (rawMtlFmt >= 550u && rawMtlFmt <= 555u) {\n'
        '        static std::atomic<uint32_t> sXrLogCount{0u};\n'
        '        if (sXrLogCount.fetch_add(1u, std::memory_order_relaxed) < 8u) {\n'
        '            nm_v2_oslog_err("iosurface_xr10_compat mtlFmt=%llu fourcc=0x%08x plane=%lu/%zu bpr=%zu alloc=%zu %lux%lu",\n'
        '                            (unsigned long long)rawMtlFmt, (unsigned)surfFourCC,\n'
        '                            (unsigned long)plane, planeCount, bpr, allocSize,\n'
        '                            (unsigned long)desc.width, (unsigned long)desc.height);\n'
        '        }\n'
        '    }\n'
        '    const uint16_t fmt = bindBiPlanarYCbCr\n'
        '        ? ycbcrFmt\n'
        '        : (((rawMtlFmt == 550u || rawMtlFmt == 551u) && plane == 1u)\n'
        '            ? nm_v2_map_mtl_pixel_format(10u)\n'
        '            : nm_v2_map_mtl_pixel_format(rawMtlFmt));',
    )
    replace_once(
        nm / 'rust/native-metal-v2-ffi/src/lib.rs',
        '        325 => PixelFormat::Rgba32Float as u16,         // MTLPixelFormatRGB32Float\n'
        '        _ => PixelFormat::None as u16,',
        '        325 => PixelFormat::Rgba32Float as u16,         // MTLPixelFormatRGB32Float\n'
        '        // Extended XR10 formats (550..555): map 32-bit XR10 (RGB10A8_2P_XR10 plane 0 / BGR10_XR)\n'
        '        // to Bgr10A2Unorm (4 bpp) and 64-bit BGRA10_XR to Rgba16Float (8 bpp) so WindowServer\n'
        '        // WSCompositeDestinationCreateWithMetalTexture never gets nil / SIGABRT.\n'
        '        550 | 551 | 554 | 555 => PixelFormat::Bgr10A2Unorm as u16,\n'
        '        552 | 553 => PixelFormat::Rgba16Float as u16,\n'
        '        _ => PixelFormat::None as u16,',
    )
    print('Patched UniXNU/NativeMetal for Adreno X1-85 (0x43050c01 / Mesa 0xffff43050c01)', flush=True)


def verified_cdhash(path: Path) -> str:
    run('codesign', '--verify', '--strict', path)
    detail = subprocess.run(['codesign', '--display', '--verbose=4', str(path)],
                            check=True, capture_output=True, text=True).stderr
    if not re.search(r'^Page size=4096$', detail, re.M):
        raise SystemExit(f'{path}: expected 4 KiB code-signing page size')
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'{path}: missing CDHash')
    return match[1]


def extract_addon_cdhashes(addon_path: Path) -> list[str]:
    data = addon_path.read_bytes()
    if len(data) < 24 or data[:8] != b'NGPUADD2' or struct.unpack_from('<Q', data, 16)[0] != len(data):
        raise SystemExit('Invalid NGPUADD2 GPU addon header')
    count = struct.unpack_from('<I', data, 8)[0]
    at = 24
    executables = []
    with tempfile.TemporaryDirectory(prefix='yoga-addon-verify-') as td:
        work = Path(td)
        for _ in range(count):
            name_len, mode, size, packed = struct.unpack_from('<IIQQ', data, at)
            at += 24
            name = data[at:at + name_len - 1].decode()
            if not 1 < name_len <= 160 or name.startswith('/') or '..' in Path(name).parts:
                raise SystemExit(f'Invalid addon entry path: {name!r}')
            at += (name_len + 7) & ~7
            body = zlib.decompress(data[at:at + packed])
            at += (packed + 7) & ~7
            if len(body) != size:
                raise SystemExit(f'Invalid decompressed size for {name}')
            out = work / name
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(body)
            out.chmod(mode & 0o777)
            if body[:4] in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe'):
                executables.append((name, out))
        if at != len(data) or not executables:
            raise SystemExit('Invalid NGPUADD2 length or no Mach-O executables found')
        hashes = []
        for name, exe in executables:
            cdhash = verified_cdhash(exe)
            print(f'Addon Mach-O verified: {name} CDHash={cdhash}', flush=True)
            hashes.append(cdhash)
    return sorted(set(hashes))


def verify_trust_bundle(data: bytes, expected_modules: int) -> None:
    """Mirror DarwinBoot ValidTrustCaches structural validation."""
    count = struct.unpack_from('<I', data, 0)[0]
    if count != expected_modules or not 0 < count <= 128:
        raise SystemExit(f'Unexpected TrustCache module count: {count} (expected {expected_modules})')
    starts = list(struct.unpack_from(f'<{count}I', data, 4))
    for index, start in enumerate(starts):
        end = starts[index + 1] if index + 1 < count else len(data)
        if start < 4 + 4 * count or (start & 3) or end > len(data) or end - start < 24:
            raise SystemExit(f'Invalid TrustCache module {index} bounds')
        if struct.unpack_from('<I', data, start)[0] != 2:
            raise SystemExit(f'Invalid TrustCache module {index} version')
        entries = struct.unpack_from('<I', data, start + 20)[0]
        if end - start != 24 + entries * 24:
            raise SystemExit(f'Invalid TrustCache module {index} entry count {entries}')
        for entry in range(entries):
            at = start + 24 + entry * 24
            if not 1 <= data[at + 20] <= 4:
                raise SystemExit(f'Invalid hash type in module {index} entry {entry}')
            if entry and data[at - 24:at - 4] >= data[at:at + 20]:
                raise SystemExit(f'Unsorted CDHashes in module {index} entry {entry}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', required=True, type=Path, help='Resolved UniXNU tree directory')
    parser.add_argument('--base-trust', required=True, type=Path, help='Verified 3-module 26C5035r trustcache')
    parser.add_argument('--gpu-addon', required=True, type=Path, help='Output NGPUADD2 gpuaddon path')
    parser.add_argument('--out-trust', required=True, type=Path, help='Output 4-module extended trustcache path')
    args = parser.parse_args()

    tree = args.tree.resolve()
    base_trust_bytes = args.base_trust.read_bytes()
    if hashlib.sha256(base_trust_bytes).hexdigest() != BASE_TRUST_SHA256:
        raise SystemExit('Base 26C5035r TrustCache digest mismatch')

    sys.path.insert(0, str(tree / 'scripts'))
    from mesa_patch_identity import validate_recorded_patches

    # 1. Checkout & configure pinned Mesa (85fda3b36405) and build ONLY NIR + freedreno IR3 static compiler libs.
    pins = json.loads((tree / 'scripts/data/adreno-compiler-inputs.json').read_text())
    mesa_src = tree / '.cache/mesa-work'
    fresh = checkout(mesa_src, pins['mesa'])
    if fresh:
        for patch in pins['patches']:
            run('git', '-C', mesa_src, 'apply', tree / patch)
    validate_recorded_patches(tree, mesa_src, pins)

    venv = tree / '.cache/mesa-venv'
    if not (venv / 'bin/python').is_file():
        run(sys.executable, '-m', 'venv', venv)
    run(venv / 'bin/python', '-m', 'pip', 'install', '-q', '-r', tree / 'scripts/requirements-adreno-compiler.txt')

    run(sys.executable, tree / 'scripts/build-turnip-darwin.py', '--target', 'macos27', '--configure-only')
    mesa_build = tree / 'build/mesa-tu-macos27'
    ninja_env = dict(os.environ)
    ninja_env['PATH'] = f'{tree / ".cache/mesa-tools/bin"}:{venv / "bin"}:{ninja_env["PATH"]}'
    run('ninja', '-C', mesa_build, '-j6', *MESA_COMPILER_LIBS, env=ninja_env)
    mesa_lib_paths = [mesa_build / lib for lib in MESA_COMPILER_LIBS]
    for lib in mesa_lib_paths:
        if not lib.is_file():
            raise SystemExit(f'Missing Mesa compiler archive: {lib}')

    # 2. Checkout pinned UniXNU/NativeMetal & apply Adreno X1-85 (0x43050c01) support.
    nm_src = tree / '.cache/gpu-reference/NativeMetal'
    checkout(nm_src, NATIVEMETAL_PIN)
    patch_nativemetal_for_x185(nm_src)

    # 3. Build Rust native-metal-v2-ffi for arm64e-apple-darwin (zero Vulkan/Turnip).
    cargo_path = shutil.which('cargo') or str(Path(os.environ.get('CARGO_HOME', Path.home() / '.cargo')) / 'bin/cargo')
    if not Path(cargo_path).is_file():
        raise SystemExit('Cargo +1.98.0 with rust-src is required')
    nm_target_dir = tree / 'build/native-metal-v2/target'
    nm_target_dir.mkdir(parents=True, exist_ok=True)
    cargo_env = dict(os.environ, RUSTC_BOOTSTRAP='1', MACOSX_DEPLOYMENT_TARGET='27.0')
    run(
        cargo_path, '+1.98.0', '-Z', 'build-std=std,panic_unwind', 'build', '--release',
        '--manifest-path', nm_src / 'Cargo.toml',
        '-p', 'native-metal-v2-ffi',
        '--target', 'arm64e-apple-darwin',
        '--target-dir', nm_target_dir,
        env=cargo_env,
    )
    ffi_raw = nm_target_dir / 'arm64e-apple-darwin/release/libnative_metal_v2_ffi.a'
    if not ffi_raw.is_file():
        raise SystemExit(f'Missing Rust staticlib: {ffi_raw}')

    # 4. Prepare PAC-wrapped Rust archive + compile C/C++/ObjC++ sources for arm64e-apple-macos27.0.
    out_dir = tree / 'build/native-metal-v2-plugin-macos27'
    if out_dir.exists():
        shutil.rmtree(out_dir)
    bundle = out_dir / 'NativeAdrenoMetal.bundle'
    contents = bundle / 'Contents'
    code_dir = contents / 'MacOS'
    resources = contents / 'Resources'
    obj_dir = out_dir / 'obj'
    for d in (code_dir, resources, obj_dir):
        d.mkdir(parents=True, exist_ok=True)

    objcopy = next((p for p in ['/opt/homebrew/opt/llvm/bin/llvm-objcopy', shutil.which('llvm-objcopy') or '']
                    if p and Path(p).exists()), None)
    if not objcopy:
        raise SystemExit('llvm-objcopy is required for arm64e PAC symbol renames')
    ffi_pac = out_dir / 'libnative_metal_v2_ffi_pac.a'
    run(objcopy, *[f'--redefine-sym={a}={b}' for a, b in PAC_RENAMES.items()], ffi_raw, ffi_pac)

    sdk = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    common_flags = ['-target', 'arm64e-apple-macos27.0', '-isysroot', sdk, '-O2', '-g', '-fstack-protector-strong']

    pm4_dir = nm_src / 'cpp/pm4-a740'
    air_dir = nm_src / 'cpp/air-to-nir'
    objc_dir = nm_src / 'objc/NativeAdrenoMetalV2'

    # RustPacBoundary.c
    pac_obj = obj_dir / 'RustPacBoundary.o'
    run('xcrun', 'clang', *common_flags, '-std=c11', '-Wall', '-Wextra', '-Werror',
        '-c', objc_dir / 'RustPacBoundary.c', '-o', pac_obj)

    pm4_inc = [
        f'-I{nm_src / "schema/include"}',
        f'-I{pm4_dir / "include"}',
        f'-I{pm4_dir / "third_party/mesa-registers/generated"}',
        f'-I{objc_dir}',
        f'-I{air_dir / "include"}',
    ]
    air_flags = [
        'xcrun', 'clang++', *common_flags, '-std=c++20', '-DNDEBUG', '-Wall', '-Wextra',
        '-DHAVE_FUNC_ATTRIBUTE_PACKED=1', '-DNM_AIR_HAS_MESA=1',
        '-DUTIL_ARCH_LITTLE_ENDIAN=1', '-DUTIL_ARCH_BIG_ENDIAN=0',
        '-DHAVE_PTHREAD=1', '-DHAVE_TIMESPEC_GET=1', '-DHAVE_STRUCT_TIMESPEC=1',
        f'-I{air_dir / "include"}', f'-I{air_dir / "src"}',
    ]
    for sub in ('include', 'src', 'src/compiler', 'src/compiler/nir', 'src/freedreno',
                'src/freedreno/common', 'src/freedreno/ir3'):
        air_flags += ['-isystem', str(mesa_src / sub)]
    for sub in ('src', 'src/compiler', 'src/compiler/nir', 'src/freedreno/ir3', 'src/freedreno/isa'):
        air_flags += ['-isystem', str(mesa_build / sub)]

    compile_jobs = []
    for rel in PM4_SOURCES:
        obj = obj_dir / ('pm4_' + Path(rel).stem + '.o')
        compile_jobs.append((['xcrun', 'clang++', *common_flags, '-std=c++20', '-DNDEBUG',
                              '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Werror',
                              *pm4_inc, '-c', str(pm4_dir / rel), '-o', str(obj)], obj))
    for name in AIR_SOURCES:
        obj = obj_dir / ('air_' + Path(name).stem + '.o')
        compile_jobs.append(([*air_flags, '-c', str(air_dir / 'src' / name), '-o', str(obj)], obj))
    mm_obj = obj_dir / 'NativeAdrenoMetalV2.o'
    compile_jobs.append((['xcrun', 'clang++', *common_flags, '-std=c++20', '-DNDEBUG',
                          '-fobjc-arc', '-Wno-deprecated-declarations',
                          '-Wall', '-Wextra', '-Wno-missing-field-initializers',
                          *pm4_inc, '-c', str(objc_dir / 'NativeAdrenoMetalV2.mm'), '-o', str(mm_obj)], mm_obj))

    def _compile(job):
        cmd, obj = job
        run(*cmd)
        return obj

    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
        objs = [pac_obj, *pool.map(_compile, compile_jobs)]

    # 5. Link NativeAdrenoMetal.bundle (self-contained, zero Vulkan/Turnip/m2v).
    exe = code_dir / 'NativeAdrenoMetal'
    link_map = out_dir / 'NativeAdrenoMetal.map'
    run(
        'xcrun', 'clang++', *common_flags, '-bundle',
        *objs, ffi_pac, *mesa_lib_paths,
        f'-Wl,-map,{link_map}', '-Wl,-dead_strip',
        '-lz', '-lobjc',
        '-framework', 'Foundation', '-framework', 'CoreFoundation',
        '-framework', 'Metal', '-framework', 'IOSurface',
        '-framework', 'IOKit', '-framework', 'OSLog',
        '-F', f'{sdk}/System/Library/PrivateFrameworks', '-framework', 'IOGPU',
        '-o', exe,
    )

    # 6. Apply arm64e PAC indirect-branch rewrite for Rust objects (including UniXNU#361 x0-x28 outlined tail-calls).
    pac_rewrite = tree / 'scripts/rust-pac-rewrite.py'
    pac_text = pac_rewrite.read_text()
    old_rule = "if 'OUTLINED_FUNCTION_' in sym_name and 0 <= tracked <= 17:"
    new_rule = "if 'OUTLINED_FUNCTION_' in sym_name and 0 <= tracked <= 28:"
    if old_rule in pac_text:
        pac_rewrite.write_text(pac_text.replace(old_rule, new_rule, 1))
        print('Applied upstream UniXNU#361 outlined tail-call x0-x28 fix to rust-pac-rewrite.py', flush=True)
    run(sys.executable, tree / 'scripts/test-rust-pac-rewrite.py')
    run(sys.executable, pac_rewrite, exe, link_map, ffi_pac.name)
    run('strip', '-x', exe)
    if (code_dir / 'NativeAdrenoMetal.dSYM').exists():
        shutil.move(code_dir / 'NativeAdrenoMetal.dSYM', out_dir / 'NativeAdrenoMetal.dSYM')

    # 7. Bundle metadata + 4 KiB ad-hoc codesign.
    (resources / 'gpu-build.json').write_text(json.dumps({
        'driver': 'UniXNU/NativeMetal (NativeAdrenoMetalV2)',
        'nativemetal_commit': NATIVEMETAL_PIN['commit'],
        'mesa_compiler_commit': pins['mesa']['commit'],
        'chip_id': '0x43050c01',
        'target': 'macos27',
    }, indent=2) + '\n')
    (contents / 'Info.plist').write_bytes(plistlib.dumps(dict(
        CFBundleIdentifier='org.blu-sharky.NativeAdrenoMetal',
        CFBundleExecutable='NativeAdrenoMetal',
        CFBundlePackageType='BNDL',
        CFBundleVersion='1',
        CFBundleShortVersionString='1',
        NSPrincipalClass='NativeAdrenoMetalDevice',
    ), fmt=plistlib.FMT_XML))
    run('codesign', '--force', '--sign', '-', '--pagesize', '4096',
        '--identifier', 'org.blu-sharky.NativeAdrenoMetal', bundle)
    verified_cdhash(bundle)

    # 8. Pack NGPUADD2 gpuaddon + 4-module TrustCache (bundle + publish marker only).
    args.gpu_addon.parent.mkdir(parents=True, exist_ok=True)
    args.gpu_addon.unlink(missing_ok=True)
    run(sys.executable, tree / 'scripts/make-gpu-addon.py',
        '--publish', '--no-daemon', '--allow-no-shader-cache', '--prefix', 'GPUBundles', str(args.gpu_addon),
        env=dict(os.environ, ADRENO_PLUGIN_DIR=str(out_dir)))

    hashes = extract_addon_cdhashes(args.gpu_addon)
    args.out_trust.parent.mkdir(parents=True, exist_ok=True)
    run(sys.executable, tree / 'scripts/trust-append-module.py',
        str(args.base_trust), str(args.out_trust), *hashes)
    extended = args.out_trust.read_bytes()
    verify_trust_bundle(extended, expected_modules=4)
    print(f'Yoga NativeMetal V2 GPU addon ready: {args.gpu_addon.stat().st_size} bytes, '
          f'extended trustcache: {len(extended)} bytes ({len(hashes)} owner CDHashes), '
          f'SHA256={hashlib.sha256(extended).hexdigest()}', flush=True)


if __name__ == '__main__':
    main()
