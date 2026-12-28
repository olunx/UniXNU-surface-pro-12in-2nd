#!/usr/bin/env python3
"""Assemble a Stage 1 FAT32 ESP bundle (UniXNU.efi, DarwinBoot.efi, kernel.macho, ADT, unixnu.toml)."""
import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tomllib
import zipfile
from pathlib import Path

# Exact, unchanged Static + System + App bundle from the 26C5035r Erase identity.
TRUST_SHA256 = '002db2e6ee9000c891bad43247bfa9c55ad6d3b2ee62e6c0b9e1965e78926da6'


def verify_trust_bundle(blob, allow_owner_module=False):
    """Verify either the exact 3-module 26C5035r bundle or 3 unchanged original modules + 1 owner module."""
    if hashlib.sha256(blob).hexdigest() == TRUST_SHA256:
        return 'original3'
    if not allow_owner_module:
        raise ValueError('Wrong, reordered or incomplete 26C5035r trust cache bundle')
    count = struct.unpack_from('<I', blob, 0)[0]
    if count != 4:
        raise ValueError(f'Expected 4 TrustCache modules (3 original + 1 owner), got {count}')
    starts = list(struct.unpack_from('<4I', blob, 4))
    modules = [blob[starts[i]:(starts[i + 1] if i + 1 < count else len(blob))] for i in range(count)]
    # Reconstruct the 3-module header + first 3 modules and confirm byte-for-byte identity with TRUST_SHA256.
    cursor = 16
    orig_starts = []
    for mod in modules[:3]:
        orig_starts.append(cursor)
        cursor += len(mod)
    rebuilt_orig = struct.pack('<4I', 3, *orig_starts) + b''.join(modules[:3])
    if hashlib.sha256(rebuilt_orig).hexdigest() != TRUST_SHA256:
        raise ValueError('First 3 TrustCache modules differ from the unchanged 26C5035r bundle')
    # Validate module 3 (owner module) against DarwinBoot ValidTrustCaches rules.
    owner = modules[3]
    if len(owner) < 24 or struct.unpack_from('<I', owner, 0)[0] != 2:
        raise ValueError('Invalid owner TrustCache module header')
    entries = struct.unpack_from('<I', owner, 20)[0]
    if not entries or len(owner) != 24 + entries * 24:
        raise ValueError('Invalid owner TrustCache module size')
    for i in range(entries):
        at = 24 + i * 24
        if not 1 <= owner[at + 20] <= 4 or (i and owner[at - 24:at - 4] >= owner[at:at + 20]):
            raise ValueError('Invalid or unsorted CDHashes in owner TrustCache module')
    return 'original3+owner1'


def check_trust_mapping(blob, expect_addon=False):
    """Require empty /chosen/memory-map TrustCache (and optional GpuAddon) slots."""
    slots = []
    addon_slots = []
    gpu = []
    defaults = []

    def visit(pos, path):
        props, children = struct.unpack_from('<II', blob, pos)
        pos += 8
        attrs = {}
        for _ in range(props):
            name, length = struct.unpack_from('<32sI', blob, pos)
            pos += 36
            name = name.rstrip(b'\0')
            length &= 0xffffff
            if name in attrs or length > len(blob) - pos:
                raise ValueError('Duplicate or truncated ADT property')
            attrs[name] = blob[pos:pos + length]
            pos += (length + 3) & ~3
        path += (attrs[b'name'].rstrip(b'\0'),)
        if path == (b'device-tree', b'chosen', b'yoga-gpu'):
            gpu.append(tuple(attrs.get(k) for k in (b'chip-id', b'gpucc-base', b'gpucc-size')))
        if path == (b'device-tree', b'defaults'):
            defaults.append(tuple(attrs.get(k) for k in (b'kern.maxvnodes', b'sleep-disabled', b'vmm-present')))
        if b'TrustCache' in attrs:
            slots.append((path, attrs[b'TrustCache']))
        if b'GpuAddon' in attrs:
            addon_slots.append((path, attrs[b'GpuAddon']))
        for _ in range(children):
            pos = visit(pos, path)
        return pos

    if visit(0, ()) != len(blob) or slots != [((b'device-tree', b'chosen', b'memory-map'), bytes(16))]:
        raise ValueError('Expected one empty /chosen/memory-map/TrustCache slot')
    if expect_addon and addon_slots != [((b'device-tree', b'chosen', b'memory-map'), bytes(16))]:
        raise ValueError('Expected one empty /chosen/memory-map/GpuAddon slot')
    expected = tuple(struct.pack('<I', v) for v in (0x43050c01, 0x03d90000, 0xa000))
    if gpu != [expected]:
        raise ValueError('Missing or unexpected Yoga GPU chip ID or GPUCC range')
    expected_defaults = tuple(struct.pack('<I', v) for v in (99328, 1, 1))
    if defaults != [expected_defaults]:
        raise ValueError('Missing or unexpected /defaults vnode, sleep or vmm properties')


DEPLOY_PS1 = r'''param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[A-Za-z]$')]
    [string]$DriveLetter,
    [string]$SourceEsp = (Join-Path $PSScriptRoot 'esp')
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -Path (Join-Path $SourceEsp 'EFI\BOOT\BOOTAA64.EFI'))) {
    throw "Missing EFI\BOOT\BOOTAA64.EFI under $SourceEsp"
}

$part = Get-Partition -DriveLetter $DriveLetter -ErrorAction SilentlyContinue
if (-not $part) {
    $vol = (mountvol "${DriveLetter}:\" /L 2>$null | Out-String).Trim()
    if ($vol) {
        $part = Get-Partition | Where-Object { $_.AccessPaths -contains $vol } | Select-Object -First 1
    }
}
if (-not $part) {
    throw "Cannot resolve partition for drive ${DriveLetter}:"
}
$disk = Get-Disk -Number $part.DiskNumber
$volume = Get-Volume -DriveLetter $DriveLetter
if ($disk.BusType -ne 'USB' -or $disk.IsBoot -or $disk.IsSystem -or
    $part.IsBoot -or $part.IsSystem -or $volume.FileSystem -ne 'FAT32' -or
    $part.GptType -ne '{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}') {
    throw "Target ${DriveLetter}: must be a FAT32 EFI System Partition on an external USB drive."
}

$targetRoot = "${DriveLetter}:\"
Write-Host "Deploying Yoga Slim 7x Stage 1 ESP to $targetRoot (Disk $($part.DiskNumber): $($disk.FriendlyName), Bus=$($disk.BusType))..."
$sourceRoot = (Resolve-Path -LiteralPath $SourceEsp).ProviderPath.TrimEnd('\')
foreach ($source in Get-ChildItem -LiteralPath (Join-Path $sourceRoot 'EFI') -Recurse -File) {
    $relative = $source.FullName.Substring($sourceRoot.Length + 1)
    $target = Join-Path $targetRoot $relative
    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force
    Copy-Item -LiteralPath $source.FullName -Destination $target -Force
    if ((Get-FileHash -LiteralPath $source.FullName).Hash -ne (Get-FileHash -LiteralPath $target).Hash) {
        throw "Readback hash mismatch for $relative"
    }
    Write-Host "Verified $relative"
}
Write-Host "Safely eject ${DriveLetter}: after verifying the bundle manifest."
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu-root', required=True, type=Path)
    parser.add_argument('--device-root', required=True, type=Path)
    parser.add_argument('--unixnu-efi', required=True, type=Path)
    parser.add_argument('--darwinboot-efi', required=True, type=Path)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--root-policies', type=Path)
    parser.add_argument('--data-seed', type=Path)
    parser.add_argument('--build-note', help='JSON about the build that travels with the logs')
    parser.add_argument('--wireless-fw', type=Path, help='image of tools/fetch-wireless-fw.py; travels in the bundle beside the EFI files')
    parser.add_argument('--trust-cache', type=Path)
    parser.add_argument('--gpu-addon', type=Path)
    parser.add_argument('--secure-boot', type=Path, help='directory with shimaa64.efi, mmaa64.efi (tools/fetch-shim.py) and mok.cer '
                        '(tools/sign-boot.py): shim starts first, and --unixnu-efi and --darwinboot-efi are the signed programs')
    parser.add_argument('--output-dir', required=True, type=Path)
    parser.add_argument('--unique-chip-id', help='default: CHIP of the --identity file, else the number common to all builds')
    parser.add_argument('--identity', type=Path, help="the owner's private file of tools/make-identity.py: serial number, board number and ROM travel "
                        'in the device tree under names of this port, and the kernel uses them only with the switch "id"; CHIP is the chip number')
    args = parser.parse_args()
    usb_root = args.root_policies is not None
    if usb_root != (args.data_seed is not None) or usb_root != (args.trust_cache is not None):
        parser.error('--root-policies, --data-seed and --trust-cache must be supplied together')
    if args.gpu_addon is not None and not usb_root:
        parser.error('--gpu-addon requires USB root inputs')
    trust_mode = None
    if usb_root:
        trust = args.trust_cache.read_bytes()
        try:
            trust_mode = verify_trust_bundle(trust, allow_owner_module=args.gpu_addon is not None)
        except ValueError as exc:
            parser.error(str(exc))
        if args.gpu_addon is not None:
            addon_head = args.gpu_addon.read_bytes()[:24]
            if len(addon_head) < 24 or addon_head[:8] != b'NGPUADD2' or struct.unpack_from('<Q', addon_head, 16)[0] != args.gpu_addon.stat().st_size:
                parser.error('USB root --gpu-addon requires a valid NGPUADD2 archive')
        with args.kernel.open('rb') as kernel, args.root_policies.open('rb') as policies, args.data_seed.open('rb') as seed:
            mach_magic, cpu, _, kind = struct.unpack('<4I', kernel.read(16))
            if (mach_magic, cpu, kind) != (0xfeedfacf, 0x100000c, 12):
                parser.error('USB root requires the prelinked arm64 fileset')
            if struct.unpack('<8sQQQ', policies.read(32)) != (b'VROOTB01', 1, 3, args.root_policies.stat().st_size):
                parser.error('USB root requires a complete three-volume policy bundle')
            if seed.read(8) != b'DBRDISK1':
                parser.error('USB root requires a packed Data seed')

    unixnu_root = args.unixnu_root.resolve()
    device_root = args.device_root.resolve()
    out_dir = args.output_dir.resolve()
    esp_dir = out_dir / 'esp'
    if esp_dir.exists():
        shutil.rmtree(esp_dir)

    boot_dir = esp_dir / 'EFI/BOOT'
    payloads_dir = esp_dir / 'EFI/UniXNU/Payloads'
    boot_dir.mkdir(parents=True, exist_ok=True)
    payloads_dir.mkdir(parents=True, exist_ok=True)

    dts_path = device_root / 'dts/surface_pro_12in_2nd.dts'
    dtb_path = out_dir / 'surface_pro_12in_2nd.dtb'
    subprocess.run(
        ['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-i', str(dts_path.parent), '-o', str(dtb_path), str(dts_path)],
        check=True,
    )

    status_json = subprocess.check_output(
        [sys.executable, str(unixnu_root / 'unixnu'), 'status', '-D', str(device_root), '--json'],
        text=True,
    )
    board_config = json.loads(status_json)['board']

    sys.path.insert(0, str(unixnu_root / 'scripts'))
    from unixnu import devicetree  # noqa: E402

    import runpy
    identity = runpy.run_path(str(Path(__file__).resolve().parent / 'make-identity.py'))
    chip_id = args.unique_chip_id or identity['COMMON_CHIP']
    if args.identity is not None:
        # Under names nothing reads (patches/xnu/surface-own-identity.patch puts them in place, with the switch only). No value is printed.
        try:
            values = identity['read'](args.identity)
        except (OSError, ValueError) as error:
            raise SystemExit(f'identity: {args.identity} is not usable ({error})')
        own = identity['properties'](values)
        if args.unique_chip_id is None:
            chip_id = identity['chip_id'](values)
        elif 'CHIP' in values:
            parser.error('--unique-chip-id and an --identity file with its own CHIP: only one of them can be used')
        board_config.setdefault('adt', {}).setdefault('root', {}).setdefault('bytes', {}).update(own)
        print(f'identity: {len(own)} values of {args.identity} are in the device tree (used only with the switch "id")')
    adt_bytes = devicetree.generate(dtb_path, board_config, unique_chip_id=chip_id,
                                   root_policies=usb_root, data=usb_root, trust=usb_root,
                                   addon=args.gpu_addon is not None)

    if args.secure_boot is None:
        shutil.copy2(args.unixnu_efi, boot_dir / 'BOOTAA64.EFI')
    else:
        # For a start with Secure Boot on (tools/sign-boot.py): the firmware starts the Microsoft-signed shim, shim starts the
        # loader under the one name it knows, and shim's key manager lies beside it for the one enrolment of mok.cer. With
        # Secure Boot off the same files start as before, through shim. A program that is not signed would stop the start
        # only once Secure Boot is on, so it is refused here.
        for program in (args.unixnu_efi, args.darwinboot_efi):
            data = program.read_bytes()
            optional = struct.unpack_from('<I', data, 0x3c)[0] + 24
            if struct.unpack_from('<II', data, optional + 112 + 32) == (0, 0) or b'.sbat\0\0\0' not in data[:struct.unpack_from('<I', data, optional + 60)[0]]:
                raise SystemExit(f'--secure-boot: {program} is not signed by tools/sign-boot.py')
        shutil.copy2(args.secure_boot / 'shimaa64.efi', boot_dir / 'BOOTAA64.EFI')
        shutil.copy2(args.secure_boot / 'mmaa64.efi', boot_dir / 'mmaa64.efi')
        shutil.copy2(args.unixnu_efi, boot_dir / 'grubaa64.efi')
        shutil.copy2(args.secure_boot / 'mok.cer', esp_dir / 'EFI/UniXNU/mok.cer')
        print('Secure Boot: shim starts first; the loader and DarwinBoot.efi carry the owner\'s signature; EFI/UniXNU/mok.cer is the key to enrol')
    shutil.copy2(args.darwinboot_efi, payloads_dir / 'DarwinBoot.efi')

    payload_cfg = board_config.get('payload', {})
    kernel_args = ' '.join(str(x) for x in payload_cfg.get('kernel_args', ['-v', 'serial=3', 'vc-text=1', 'timebase-hz=19200000', 'debug=0x14e']))
    if usb_root:
        check_trust_mapping(adt_bytes, expect_addon=args.gpu_addon is not None)
        (payloads_dir / 'kernel.macho.trustcache').write_bytes(trust)
        print(f'TrustCache ({trust_mode}): {len(trust)} bytes, SHA256={hashlib.sha256(trust).hexdigest()}, ADT slot checked')
        kernel_args += ' native-source-storage=1 yoga-usb-root=1'
        shutil.copy2(args.root_policies, payloads_dir / 'kernel.macho.vroot')
        shutil.copy2(args.data_seed, payloads_dir / 'scratch-data.img')
        if args.gpu_addon is not None:
            shutil.copy2(args.gpu_addon, payloads_dir / 'kernel.macho.gpuaddon')
            print(f'GPU addon: {args.gpu_addon.stat().st_size} bytes, GpuAddon ADT slot checked')
    # Further menu entries that start the same kernel with other arguments (boot-menu.toml of the device repository:
    # timeout, and [[variant]] with id, title, remove = argument names to drop, add = arguments to append). One bundle
    # then carries the new switches and the way back, and trying another combination is a restart, not a rebuild. Only
    # the USB root bundle has them.
    menu_path = device_root / 'boot-menu.toml'
    menu_cfg = tomllib.loads(menu_path.read_text()) if usb_root and menu_path.is_file() else {}
    menu_variants = []
    for variant in menu_cfg.get('variant', []):
        identifier, drop = str(variant['id']), {str(name) for name in variant.get('remove', [])}
        if identifier in ('xnu', 'reset') or identifier in {item[0] for item in menu_variants} or not identifier.isidentifier():
            raise SystemExit(f'boot-menu.toml: id {identifier!r} is taken or not a plain name')
        kept = [item for item in kernel_args.split() if item.lstrip('-').split('=', 1)[0] not in drop]
        missing = drop - {item.lstrip('-').split('=', 1)[0] for item in kernel_args.split()}
        if missing:
            raise SystemExit(f'boot-menu.toml {identifier}: remove names arguments that are not passed: {sorted(missing)}')
        added = [str(item) for item in variant.get('add', [])]
        for item in added:
            # The kernel is sealed once, for the main arguments; these three flip code the seal does not model.
            if item.lstrip('-').split('=', 1)[0] in ('validation_disables', 'serverperfmode', 'lcks'):
                raise SystemExit(f'boot-menu.toml {identifier}: {item} is not allowed with one sealed kernel')
        menu_variants.append((identifier, str(variant['title']), ' '.join([*kept, *added, f'surface-entry={identifier}'])))
    if len({kernel_args, *(item[2] for item in menu_variants)}) != 1 + len(menu_variants):
        raise SystemExit('boot-menu.toml: two menu entries would start with the same arguments')
    early_reset_args = f'yoga-early-reset=1 {kernel_args}'
    early_reset_kernel = 'kernel.early-reset.macho'
    reset_after = '_PE_init_platform'
    reset_delay = 4
    probe_script = unixnu_root / 'scripts/patch-xnu-entry-probe.py'
    font_root = device_root / 'tools/uefi-font'
    font = font_root / 'Silicon/Silicium/SiliciumPkg/Library/FrameBufferSerialPortLib/Font.h'
    if not font.is_file():
        raise SystemExit(f'Missing panic-screen font: {font}')
    probe_env = dict(os.environ, UNIXNU_UEFI=str(font_root))
    seal_script = unixnu_root / 'scripts/seal-source-crypto-kernel.py'
    seal_env = dict(
        os.environ,
        UNIXNU_XNU_ARCH='arm64e',
        UNIXNU_IOS_VERSION=str(board_config.get('os', {}).get('ios_version', '27.0')),
    )
    variants = (
        ('kernel.macho', kernel_args, ['--panic-screen', '--no-reset']),
        (early_reset_kernel, early_reset_args, ['--reset-after', reset_after, '--reset-delay', str(reset_delay)]),
    # Surface: the USB-root kernel keeps the panic screen too. This board has no serial console, and the
    # on-disk log only exists once the USB transport works.
    ) if not usb_root else (('kernel.macho', kernel_args, ['--panic-screen', '--no-reset']),)
    for name, boot_args, probe_args in variants:
        kernel_dst = payloads_dir / name
        shutil.copy2(args.kernel, kernel_dst)
        (payloads_dir / f'{name}.adt').write_bytes(adt_bytes)
        if probe_args:
            subprocess.run(
                [sys.executable, str(probe_script), str(kernel_dst), *probe_args],
                env=probe_env,
                cwd=unixnu_root,
                check=True,
            )
        subprocess.run(
            [sys.executable, str(seal_script), str(kernel_dst), '--kernel-args', boot_args],
            env=seal_env,
            check=True,
        )
    title = payload_cfg.get('title', 'UniXNU macOS 27.3 (Yoga Slim 7x)')
    unixnu_toml = (
        'version = 1\n'
        '[boot]\n'
        f'timeout = {int(menu_cfg.get("timeout", 3))}\n'
        + (f'quiet = {int(menu_cfg["quiet"])}\n' if menu_cfg.get('quiet') else '') +
        'default = "xnu"\n'
        '[kits]\n'
        'autoload = false\n'
        '[[driver]]\n'
        'path = "Payloads/DarwinBoot.efi"\n'
        '[[entry]]\n'
        'id = "xnu"\n'
        f'title = {json.dumps(title)}\n'
        'type = "xnu"\n'
        'path = "Payloads/kernel.macho"\n'
        + ('initrd = "Payloads/scratch-data.img"\n' if usb_root else '') +
        f'args = {json.dumps(kernel_args)}\n'
        + ''.join(
            '[[entry]]\n'
            f'id = {json.dumps(identifier)}\n'
            f'title = {json.dumps(entry_title)}\n'
            'type = "xnu"\n'
            'path = "Payloads/kernel.macho"\n'
            'initrd = "Payloads/scratch-data.img"\n'
            f'args = {json.dumps(entry_args)}\n'
            for identifier, entry_title, entry_args in menu_variants)
        # The firmware starts Windows once (patches/loader/Windows.c); nothing of Windows or of its boot option is changed.
        + (f'[[entry]]\nid = "windows"\ntitle = {json.dumps(str(menu_cfg["windows"]))}\ntype = "action"\naction = "windows"\n'
           if menu_cfg.get('windows') else '') +
        '[[entry]]\n'
        'id = "reset"\n'
        'title = "Restart"\n'
        'type = "action"\n'
        'action = "reset"\n'
    )
    (esp_dir / 'EFI/UniXNU/unixnu.toml').write_text(unixnu_toml)
    if usb_root:
        shutil.copy2(device_root / 'tools/deploy-usb-root.ps1', out_dir / 'deploy-usb.ps1')
    else:
        (out_dir / 'deploy-usb.ps1').write_text(DEPLOY_PS1)

    font_notice = out_dir / 'FONT-NOTICE.txt'
    notice = font.read_text(encoding='utf-8').split('**/', 1)[0].removeprefix('/**')
    font_notice.write_text(notice.strip('\n') + '\n', encoding='utf-8')
    if args.wireless_fw:
        shutil.copy2(args.wireless_fw, out_dir / 'wireless-fw.img')
    files = sorted(p for p in [out_dir / 'deploy-usb.ps1', out_dir / 'wireless-fw.img', font_notice, *esp_dir.rglob('*')] if p.is_file())
    hashes = {}
    for path in files:
        with path.open('rb') as stream:
            hashes[path.relative_to(out_dir).as_posix()] = hashlib.file_digest(stream, 'sha256').hexdigest()
    manifest = {
        'boot_args': kernel_args,
        'boot_args_variants': {identifier: entry_args for identifier, _, entry_args in menu_variants},
        'usb_root_extent_required': usb_root,
        'build': json.loads(args.build_note) if args.build_note else {},
        'boot_logs': 1,          # the kernel takes surface-logs= (package/yoga-usb/YogaBootLog.cpp)
        # Which kind, not the number: the manifest is printed into the build's log, and the number is this machine's own.
        'unique_chip_id': 'common' if int(chip_id, 16) == int(identity['COMMON_CHIP'], 16) else 'own',
        'files': {p.relative_to(out_dir).as_posix(): p.stat().st_size for p in files},
        'sha256': hashes,
    }
    if not usb_root:
        manifest['early_reset'] = {'after': reset_after, 'delay_seconds': reset_delay, 'boot_args': early_reset_args}
    manifest_path = out_dir / 'manifest.json'
    manifest_path.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')

    artifact = 'surface-pro-12in-2nd-usb-root-esp' if usb_root else 'surface-pro-12in-2nd-stage1-esp'
    zip_path = out_dir / f'{artifact}.zip'
    with zipfile.ZipFile(zip_path, 'w', compression=zipfile.ZIP_DEFLATED) as zf:
        for path in [manifest_path, *files]:
            zf.write(path, path.relative_to(out_dir).as_posix())

    with zipfile.ZipFile(zip_path) as zf:
        for name, expected in hashes.items():
            with zf.open(name) as stream:
                actual = hashlib.file_digest(stream, 'sha256').hexdigest()
            if actual != expected:
                raise SystemExit(f'ESP archive hash mismatch: {name}')
        if zf.read('manifest.json') != manifest_path.read_bytes():
            raise SystemExit('ESP archive manifest mismatch')
    print(f'Verified {len(files)} files in {zip_path.name} ({zip_path.stat().st_size} bytes)')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()
