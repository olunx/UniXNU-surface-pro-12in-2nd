#!/usr/bin/env python3
"""Prepare the external USB system disk for the Surface Pro 12-inch 2nd Edition port, on macOS.

    sudo python3 make-surface-usb-disk.py --list
    sudo python3 make-surface-usb-disk.py --ipsw UniversalMac_27.3_26C5035r_Restore.ipsw \
        --bundle surface-pro-12in-2nd-usb-root-esp.zip --disk diskN
    sudo python3 make-surface-usb-disk.py --disk diskN --dump-log kernel-boot-log.bin

The disk is ERASED. It gets a GPT with four partitions, all on 1 MiB boundaries:

    1  EFI system partition, FAT32   the UniXNU loader, kernel and boot menu from the CI bundle
    2  root windows, raw             SHNGROOT header and the OS, SystemOS and App images of the IPSW
    3  boot log, raw                 YOGALOG1 header; the kernel writes its console log here
    4  data journal, raw             reserved, left unused

The kernel reads partitions 2 and 3 by absolute sector numbers that this tool appends to the boot
arguments in the menu, so no file system and no file extents are involved. The X1E baseline kept the
same data in files on an exFAT volume and measured their extents with a Windows script.

Only an external USB whole disk with 512-byte sectors is accepted, and only after the exact
confirmation text has been typed. Python 3.9 or later, standard library only. The AEA key of the OS
image is fetched with `ipsw` (brew install blacktop/tap/ipsw) and used by /usr/bin/aea.
"""

import argparse
import hashlib
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import uuid
import zipfile
from pathlib import Path

MIB = 1 << 20
SECTOR = 512
HEADER_SIZE = 4096
HASH_OFFSET = HEADER_SIZE - 32
CHUNK = 8 * MIB

# macOS 27.3 (26C5035r): image members of the IPSW with the digests of the decrypted images, as pinned
# in UniXNU profiles/os/macos-27.3-26C5035r/profile.toml [root]. The root policies in the CI bundle are
# built from the same digests.
WINDOWS = (
    ('OS', '141-22233-021', '40d8282eb8650da9b4d7437a981764c48d47ee4bdc5b8b362248f25ecbce0e70'),
    ('SystemOS', '141-22145-021', '14330ed990fe7022114b10718f4defe3049d49b6e5d52fd3ac71a487541cd1f3'),
    ('App', '141-22106-021', '797bb1e07e354e80e75d3be2658d8f586b343dbdc05cb93cb880e772ab0d23d1'),
)

TYPE_ESP = 'C12A7328-F81F-11D2-BA4B-00A0C93EC93B'
# Partition types no operating system mounts: the Linux reserved type.
TYPE_RAW = '8DA63339-0007-60C0-C436-083AC8230908'

ESP_START = 2048                    # sectors: 1 MiB
ESP_SECTORS = 2 * 1024 * MIB // SECTOR
LOG_BLOCKS = 1027                   # 4096-byte blocks, as YogaBootLog expects
LOG_SECTORS = 8 * MIB // SECTOR
JOURNAL_SECTORS = 4 * 1024 * MIB // SECTOR


class Refused(Exception):
    pass


def say(text):
    print(text, flush=True)


def run(*command, check=True, capture=False):
    result = subprocess.run([str(part) for part in command], capture_output=capture)
    if check and result.returncode:
        detail = (result.stderr or b'').decode(errors='replace').strip()[-400:] if capture else ''
        raise Refused(f'{command[0]} failed ({result.returncode}): {" ".join(str(p) for p in command)} {detail}')
    return result


def tool(name, why):
    path = shutil.which(name)
    if not path:
        raise Refused(f'{name} is missing: {why}')
    return path


def sha256_stream(read, size):
    digest = hashlib.sha256()
    remaining = size
    while remaining:
        block = read(min(CHUNK, remaining))
        if not block:
            raise Refused('short read')
        digest.update(block)
        remaining -= len(block)
    return digest.hexdigest()


def sha256_file(path):
    with open(path, 'rb') as stream:
        return sha256_stream(stream.read, os.path.getsize(path))


# --- disk selection -------------------------------------------------------------------------------

def disk_info(identifier):
    result = run('diskutil', 'info', '-plist', identifier, capture=True)
    return plistlib.loads(result.stdout)


def list_disks():
    result = run('diskutil', 'list', '-plist', 'external', 'physical', capture=True)
    names = plistlib.loads(result.stdout).get('WholeDisks', [])
    if not names:
        say('No external physical disk is attached.')
    for name in names:
        info = disk_info(name)
        say(f'{name}: {info.get("MediaName", "?")}, {info.get("TotalSize", 0) / 1e9:.1f} GB, '
            f'{info.get("BusProtocol", "?")}, {info.get("DeviceBlockSize", "?")}-byte sectors')


def check_disk(identifier):
    name = identifier.replace('/dev/', '')
    if not (name.startswith('disk') and name[4:].isdigit()):
        raise Refused('Give the whole disk as diskN, for example disk4. Run with --list to see the candidates.')
    info = disk_info(name)
    boot = disk_info('/')
    reasons = []
    if not info.get('WholeDisk'):
        reasons.append('it is not a whole disk')
    if info.get('Internal', True):
        reasons.append('it is an internal disk')
    if info.get('BusProtocol') != 'USB':
        reasons.append(f'its bus is {info.get("BusProtocol")}, not USB')
    if info.get('VirtualOrPhysical') == 'Virtual':
        reasons.append('it is a virtual disk')
    if info.get('RemovableMediaOrExternalDevice') is False:
        reasons.append('macOS does not report it as external')
    if info.get('DeviceBlockSize') != SECTOR:
        reasons.append(f'its sector size is {info.get("DeviceBlockSize")}, the kernel driver needs {SECTOR}')
    system = {boot.get('ParentWholeDisk')}
    for store in boot.get('APFSPhysicalStores') or []:
        match = re.match(r'disk\d+', str(store.get('APFSPhysicalStore', '')))
        if match:
            system.add(match.group(0))
    if name in system:
        reasons.append('it carries the running system')
    if reasons:
        raise Refused(f'{name} is refused: ' + '; '.join(reasons) + '.')
    return name, info


def confirm(name, info, need_bytes, assume_yes):
    size = int(info.get('TotalSize') or info.get('Size') or 0)
    if size < need_bytes:
        raise Refused(f'{name} has {size / 1e9:.1f} GB; this layout needs {need_bytes / 1e9:.1f} GB.')
    say('')
    say(f'Target: {name}  "{info.get("MediaName", "?")}"  {size / 1e9:.1f} GB  {info.get("BusProtocol")}')
    say('EVERYTHING ON THIS DISK WILL BE ERASED.')
    expected = f'ERASE {name}'
    if assume_yes:
        return
    answer = input(f'Type "{expected}" to continue: ').strip()
    if answer != expected:
        raise Refused('Confirmation text did not match; nothing was changed.')


# --- IPSW images ----------------------------------------------------------------------------------

def extract_member(archive, member, target):
    info = archive.getinfo(member)
    partial = target.with_name(target.name + '.partial')
    done = 0
    with archive.open(member) as source, open(partial, 'wb') as sink:
        while True:
            block = source.read(CHUNK)
            if not block:
                break
            sink.write(block)
            done += len(block)
            if done % (512 * MIB) < CHUNK:
                say(f'  {target.name}: {done / 1e9:.1f} of {info.file_size / 1e9:.1f} GB')
    if done != info.file_size:
        raise Refused(f'{member}: extracted {done} of {info.file_size} bytes')
    partial.rename(target)


def decrypt_aea(encrypted, plain):
    aea = '/usr/bin/aea'
    if not os.path.exists(aea):
        raise Refused('/usr/bin/aea is missing; this step needs macOS 14 or later.')
    ipsw = tool('ipsw', 'install it with: brew install blacktop/tap/ipsw')
    say(f'  fetching the AEA key of {encrypted.name} (needs network access to Apple)')
    result = run(ipsw, 'fw', 'aea', '--key', encrypted, capture=True)
    keys = [line.strip() for line in result.stdout.decode(errors='replace').splitlines()
            if line.strip().startswith('base64:')]
    if len(keys) != 1:
        raise Refused(f'could not fetch the AEA key of {encrypted.name}')
    partial = plain.with_name(plain.name + '.partial')
    say(f'  decrypting {encrypted.name}')
    # The key goes to aea on its command line only; it is not printed or stored.
    run(aea, 'decrypt', '-i', encrypted, '-o', partial, '-key-value', keys[0], capture=True)
    partial.rename(plain)


def prepare_images(ipsw_path, work):
    """Return [(name, path, size, sha256)] of the three verified, decrypted images."""
    work.mkdir(parents=True, exist_ok=True)
    images = []
    archive = None
    try:
        for name, stem, pinned in WINDOWS:
            plain = work / f'{stem}.dmg'
            stamp = work / f'{stem}.verified'
            if plain.is_file() and stamp.is_file() and stamp.read_text().strip() == f'{pinned} {plain.stat().st_size}':
                say(f'{name}: {plain.name} already extracted and verified')
            else:
                if not plain.is_file():
                    if archive is None:
                        say(f'Opening {ipsw_path.name}')
                        archive = zipfile.ZipFile(ipsw_path)
                    members = [m for m in archive.namelist()
                               if m.rsplit('/', 1)[-1] in (f'{stem}.dmg', f'{stem}.dmg.aea')]
                    if len(members) != 1:
                        raise Refused(f'{name}: expected one member {stem}.dmg[.aea] in the IPSW, found {members}')
                    need = archive.getinfo(members[0]).file_size * (2 if members[0].endswith('.aea') else 1)
                    if shutil.disk_usage(work).free < need + 2 * 1024 * MIB:
                        raise Refused(f'{work} needs {need / 1e9:.1f} GB free for {name}')
                    say(f'{name}: extracting {members[0]}')
                    if members[0].endswith('.aea'):
                        encrypted = work / f'{stem}.dmg.aea'
                        if not encrypted.is_file():
                            extract_member(archive, members[0], encrypted)
                        decrypt_aea(encrypted, plain)
                        encrypted.unlink()
                    else:
                        extract_member(archive, members[0], plain)
                say(f'{name}: checking SHA-256 of {plain.name}')
                actual = sha256_file(plain)
                if actual != pinned:
                    raise Refused(f'{name}: {plain.name} has SHA-256 {actual}, the pinned image is {pinned}. '
                                  'This is not the 26C5035r image the kernel was built for.')
                stamp.write_text(f'{pinned} {plain.stat().st_size}\n')
            size = plain.stat().st_size
            if not size or size % SECTOR:
                raise Refused(f'{plain.name} is not a whole-sector disk image')
            images.append((name, plain, size, pinned))
    finally:
        if archive is not None:
            archive.close()
    return images


# --- root window image ----------------------------------------------------------------------------

def root_layout(images):
    """Offsets inside partition 2 and the 4096-byte SHNGROOT header, as tools/build-usb-root.py lays them out."""
    cursor = MIB
    placed = []
    for name, path, size, digest in images:
        placed.append((name, path, cursor, size, digest))
        cursor += (size + MIB - 1) // MIB * MIB
    header = bytearray(HEADER_SIZE)
    struct.pack_into('<8sIIQ', header, 0, b'SHNGROOT', 1, len(placed), cursor)
    for index, (name, _, offset, size, digest) in enumerate(placed):
        struct.pack_into('<32sQQII32s40x', header, 24 + 128 * index, name.encode(), offset, size, SECTOR, 1,
                         bytes.fromhex(digest))
    header[HASH_OFFSET:] = hashlib.sha256(header[:HASH_OFFSET]).digest()
    return placed, bytes(header), cursor


def write_at(fd, offset, data):
    view = memoryview(data)
    while view:
        written = os.pwrite(fd, view, offset)
        if written <= 0:
            raise Refused('short write to the disk')
        offset += written
        view = view[written:]


def read_at(fd, offset, size):
    parts = []
    while size:
        block = os.pread(fd, size, offset)
        if not block:
            raise Refused('short read from the disk')
        parts.append(block)
        offset += len(block)
        size -= len(block)
    return b''.join(parts)


def write_root(device, placed, header, total):
    fd = os.open(device, os.O_RDWR)
    try:
        write_at(fd, 0, header)
        write_at(fd, HEADER_SIZE, bytes(MIB - HEADER_SIZE))
        for name, path, offset, size, _ in placed:
            done = 0
            with open(path, 'rb') as source:
                while done < size:
                    block = source.read(min(CHUNK, size - done))
                    if not block:
                        raise Refused(f'{path.name}: short read')
                    write_at(fd, offset + done, block)
                    done += len(block)
                    if done % (1024 * MIB) < CHUNK or done == size:
                        say(f'  {name}: wrote {done / 1e9:.1f} of {size / 1e9:.1f} GB')
            tail = (size + MIB - 1) // MIB * MIB - size
            if tail:
                write_at(fd, offset + size, bytes(tail))
        os.fsync(fd)
        if read_at(fd, 0, HEADER_SIZE) != header:
            raise Refused('root header readback mismatch')
        for name, _, offset, size, digest in placed:
            say(f'  {name}: reading back')
            position = [offset]

            def read(count):
                block = read_at(fd, position[0], count)
                position[0] += len(block)
                return block
            if sha256_stream(read, size) != digest:
                raise Refused(f'{name}: readback SHA-256 mismatch on the disk')
    finally:
        os.close(fd)
    assert total % MIB == 0


def write_log(device):
    identity = uuid.uuid4().bytes
    header = bytearray(4096)
    header[0:8] = b'YOGALOG1'
    header[8:24] = identity
    struct.pack_into('<I', header, 24, LOG_BLOCKS)
    fd = os.open(device, os.O_RDWR)
    try:
        write_at(fd, 0, bytes(header))
        write_at(fd, 4096, bytes((LOG_BLOCKS - 1) * 4096))
        os.fsync(fd)
        if read_at(fd, 0, 4096) != bytes(header):
            raise Refused('log header readback mismatch')
    finally:
        os.close(fd)
    return identity.hex()


# --- partitioning ---------------------------------------------------------------------------------

def partition(name, root_sectors):
    gpt = tool('gpt', 'the macOS gpt command is needed to write the partition table')
    device = f'/dev/{name}'
    starts = {}
    cursor = ESP_START
    plan = ((1, ESP_SECTORS, TYPE_ESP), (2, root_sectors, TYPE_RAW), (3, LOG_SECTORS, TYPE_RAW),
            (4, JOURNAL_SECTORS, TYPE_RAW))
    run('diskutil', 'unmountDisk', 'force', device)
    run(gpt, 'destroy', device, check=False, capture=True)
    run('diskutil', 'unmountDisk', 'force', device, check=False, capture=True)
    run(gpt, 'create', '-f', device)
    for index, sectors, kind in plan:
        run('diskutil', 'unmountDisk', 'force', device, check=False, capture=True)
        run(gpt, 'add', '-i', index, '-b', cursor, '-s', sectors, '-t', kind, device)
        starts[index] = (cursor, sectors)
        cursor += sectors
    run('diskutil', 'unmountDisk', 'force', device, check=False, capture=True)
    shown = run(gpt, '-r', 'show', device, capture=True).stdout.decode(errors='replace')
    found = {}
    for line in shown.splitlines():
        fields = line.split()
        if len(fields) >= 3 and fields[0].isdigit() and fields[1].isdigit() and fields[2].isdigit():
            found[int(fields[2])] = (int(fields[0]), int(fields[1]))
    if found != starts:
        raise Refused(f'The partition table on {name} is not the one requested:\n{shown}')
    return starts


def wait_for(path):
    for _ in range(100):
        if os.path.exists(path):
            return
        time.sleep(0.1)
    raise Refused(f'{path} did not appear after the partition table was written')


def format_esp(name):
    for index in (1, 2, 3, 4):
        wait_for(f'/dev/r{name}s{index}')
    run('diskutil', 'unmountDisk', 'force', f'/dev/{name}', check=False, capture=True)
    run('newfs_msdos', '-F', '32', '-v', 'UNIXNU', f'/dev/r{name}s1', capture=True)


def mount_esp(name):
    run('diskutil', 'mount', f'/dev/{name}s1', capture=True)
    point = disk_info(f'{name}s1').get('MountPoint')
    if not point:
        raise Refused('The EFI partition did not mount.')
    return Path(point)


# --- loader bundle --------------------------------------------------------------------------------

def open_bundle(path, scratch):
    """Return the directory that holds manifest.json; the GitHub artifact may wrap the archive once."""
    if path.is_dir():
        root = path
    else:
        root = scratch / 'bundle'
        with zipfile.ZipFile(path) as archive:
            archive.extractall(root)
    for _ in range(2):
        manifests = sorted(root.rglob('manifest.json'), key=lambda p: len(p.parts))
        if manifests:
            return manifests[0].parent
        inner = sorted(root.rglob('*.zip'))
        if len(inner) != 1:
            break
        root = scratch / 'bundle-inner'
        with zipfile.ZipFile(inner[0]) as archive:
            archive.extractall(root)
    raise Refused(f'{path} holds no manifest.json: it is not the usb-root ESP bundle of the CI run.')


def check_bundle(bundle):
    manifest = json.loads((bundle / 'manifest.json').read_text())
    if not manifest.get('usb_root_extent_required'):
        raise Refused('This is the plain Stage 1 bundle. Download the artifact whose name ends in usb-root-esp.')
    files = {name: digest for name, digest in manifest['sha256'].items() if name.startswith('esp/')}
    for name, digest in files.items():
        if sha256_file(bundle / name) != digest:
            raise Refused(f'{name} does not match the bundle manifest')
    config = (bundle / 'esp/EFI/UniXNU/unixnu.toml').read_text()
    line = 'args = ' + json.dumps(manifest['boot_args'])
    if config.count(line) != 1:
        raise Refused('The boot menu of the bundle does not carry the manifest boot arguments exactly once.')
    return manifest, files, config, line


def install_esp(bundle, files, config, line, storage_args, mount, report):
    for name in files:
        target = mount / name[len('esp/'):]
        target.parent.mkdir(parents=True, exist_ok=True)
        if name.endswith('/unixnu.toml'):
            continue
        shutil.copyfile(bundle / name, target)
    menu = config.replace(line, line[:-1] + ' ' + storage_args + '"')
    (mount / 'EFI/UniXNU/unixnu.toml').write_text(menu)
    (mount / 'EFI/UniXNU/surface-disk.json').write_text(json.dumps(report, indent=2) + '\n')
    run('sync')
    for name, digest in files.items():
        if name.endswith('/unixnu.toml'):
            continue
        if sha256_file(mount / name[len('esp/'):]) != digest:
            raise Refused(f'{name}: readback from the EFI partition does not match')
    if (mount / 'EFI/UniXNU/unixnu.toml').read_text() != menu:
        raise Refused('boot menu readback mismatch')


# --- main -----------------------------------------------------------------------------------------

def storage_arguments(starts, total_bytes, log_id):
    return (f'yoga-usb-root-lba={starts[2][0]} yoga-usb-root-sectors={total_bytes // SECTOR} '
            f'yoga-usb-log-lba={starts[3][0]} yoga-usb-log-id={log_id}')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--list', action='store_true', help='list external physical disks and exit')
    parser.add_argument('--ipsw', type=Path, help='UniversalMac_27.3_26C5035r_Restore.ipsw')
    parser.add_argument('--bundle', type=Path, help='the usb-root-esp artifact of the CI run (zip or directory)')
    parser.add_argument('--disk', help='target whole disk, for example disk4')
    parser.add_argument('--work', type=Path, help='directory for the extracted images (default: beside the IPSW)')
    parser.add_argument('--images-only', action='store_true', help='extract and verify the images, touch no disk')
    parser.add_argument('--yes', action='store_true', help='skip the typed confirmation')
    parser.add_argument('--dump-log', type=Path, metavar='FILE',
                        help='read-only: copy the boot log partition of --disk to FILE for tools/read-yoga-boot-log.py')
    args = parser.parse_args()
    try:
        if sys.platform != 'darwin':
            raise Refused('This tool runs on macOS.')
        if args.list:
            list_disks()
            return
        if args.dump_log:
            if not args.disk:
                raise Refused('Give the disk with --disk.')
            name, _ = check_disk(args.disk)
            run('diskutil', 'unmountDisk', 'force', f'/dev/{name}', check=False, capture=True)
            fd = os.open(f'/dev/r{name}s3', os.O_RDONLY)
            try:
                data = read_at(fd, 0, LOG_BLOCKS * 4096)
            finally:
                os.close(fd)
            if data[:8] != b'YOGALOG1':
                raise Refused(f'Partition 3 of {name} does not start with the boot log header.')
            args.dump_log.write_bytes(data)
            say(f'Wrote {args.dump_log} ({len(data)} bytes)')
            return
        if not args.ipsw or not args.ipsw.is_file():
            raise Refused('Give the IPSW with --ipsw.')
        work = args.work or args.ipsw.parent / 'surface-macos-images'
        images = prepare_images(args.ipsw, work)
        placed, header, total = root_layout(images)
        say(f'Root windows: {total / 1e9:.1f} GB in {len(placed)} images')
        if args.images_only:
            return
        if not args.bundle or not args.bundle.exists() or not args.disk:
            raise Refused('Give --bundle and --disk, or --images-only.')
        if os.geteuid() != 0:
            raise Refused('Writing the disk needs root: run the same command with sudo.')
        with tempfile.TemporaryDirectory() as scratch:
            bundle = open_bundle(args.bundle, Path(scratch))
            manifest, files, config, line = check_bundle(bundle)
            name, info = check_disk(args.disk)
            end = ESP_START + ESP_SECTORS + total // SECTOR + LOG_SECTORS + JOURNAL_SECTORS + 2048
            confirm(name, info, end * SECTOR, args.yes)
            say('Writing the partition table')
            starts = partition(name, total // SECTOR)
            format_esp(name)
            say('Writing the root windows (several minutes)')
            run('diskutil', 'unmountDisk', 'force', f'/dev/{name}', check=False, capture=True)
            write_root(f'/dev/r{name}s2', placed, header, total)
            log_id = write_log(f'/dev/r{name}s3')
            storage_args = storage_arguments(starts, total, log_id)
            report = {
                'disk_bytes': int(info.get('TotalSize') or 0),
                'partitions': {str(index): {'start_lba': start, 'sectors': sectors}
                               for index, (start, sectors) in starts.items()},
                'root': {'bytes': total, 'manifest_sha256': header[HASH_OFFSET:].hex(),
                         'windows': [dict(name=n, offset=o, size=s, sha256=d) for n, _, o, s, d in placed]},
                'log': {'blocks': LOG_BLOCKS, 'id': log_id},
                'boot_args_added': storage_args,
            }
            say('Installing the loader, kernel and boot menu')
            mount = mount_esp(name)
            install_esp(bundle, files, config, line, storage_args, mount, report)
            run('diskutil', 'unmountDisk', f'/dev/{name}', check=False, capture=True)
            run('diskutil', 'eject', f'/dev/{name}', check=False, capture=True)
        say('')
        say(f'Done. Boot arguments added: {storage_args}')
        say('The disk is ejected and can be moved to the Surface.')
    except Refused as error:
        say(f'STOPPED: {error}')
        sys.exit(1)


if __name__ == '__main__':
    main()
