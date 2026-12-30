#!/usr/bin/env python3
"""Prepare the external USB system disk for the Surface Pro 12-inch 2nd Edition port, on macOS.

    sudo python3 make-surface-usb-disk.py --list
    sudo python3 make-surface-usb-disk.py --ipsw UniversalMac_27.3.1_26C91_Restore.ipsw \
        --bundle surface-pro-12in-2nd-usb-root-esp.zip --disk diskN
    sudo python3 make-surface-usb-disk.py --update-loader --bundle surface-pro-12in-2nd-usb-root-esp.zip
    sudo python3 make-surface-usb-disk.py --update-loader --new-data --bundle surface-pro-12in-2nd-usb-root-esp.zip
    sudo python3 make-surface-usb-disk.py --move --ipsw UniversalMac_27.3.1_26C91_Restore.ipsw --bundle surface-pro-12in-2nd-usb-root-esp.zip
    sudo python3 make-surface-usb-disk.py --dump-log surface-logs.zip

--update-loader replaces only the loader, kernel and boot menu on partition 1 of a disk this tool made;
the system images and the partition table stay as they are, and so do the logs of the boots so far.
--dump-log writes the logs of all boots on the disk, one text file each, into one zip file. The disk holds the last 64; --clear-logs, with
--update-loader, drops them. (A file name that does not end in .zip gets the newest boot's raw log region, for tools/read-yoga-boot-log.py.)
--new-data, with --update-loader, gives macOS on the Surface a Data partition (partition 5, in the free space behind the others;
nothing else on the disk moves), or marks the one that is there to be started over, which drops everything saved in it. The
kernel then keeps the Data volume there instead of in memory, and later --update-loader runs leave it alone. The saved Data belongs
to the first-install volume inside the bundle, so a bundle with another one (another run of add-macos-account.py) is refused
unless --new-data is given.
--move, with both disks attached: makes the disk that still has an older macOS of this port anew (it is ERASED) and gives it everything
saved in macOS on the other one, the disk with this version's system, which is only read. Both are recognised by what is on them; if a first
try stopped half way, name the disk to be erased with --disk. The bundle must be the one the other disk runs, or a later one with the same account.
--for-internal, with --update-loader (branch optim), also lays down on partition 4 the loader's volume for the Surface's internal disk, for the installer in
the kernel to copy there (package/yoga-usb/SurfaceInstall.cpp); it changes nothing outside this USB disk. That installer is shut until the owner opens it.
--update-loader and --dump-log need no --disk: they use the one attached external USB disk that carries
this tool's layout (partition geometry, root window header and boot log header all checked), and stop
if there is none or more than one. Making a disk (--ipsw) always needs --disk and the typed confirmation.

The disk is ERASED. It gets a GPT with four partitions, all on 1 MiB boundaries:

    1  EFI system partition, FAT32   the UniXNU loader, kernel and boot menu from the CI bundle
    2  root windows, raw             SHNGROOT header and the OS, SystemOS and App images of the IPSW
    3  boot log, raw                 YOGALOG1 header; the log of a kernel that does not know the logs on partition 4
    4  boot logs, raw                64 regions laid out as partition 3, one for each boot, the oldest reused;
                                     from 1 GiB on the wireless firmware of the bundle (public linux-firmware files)
    5  Data, raw                     only after --new-data: the changed pages of the macOS Data volume, not encrypted

The kernel reads partitions 2 and 3 by absolute sector numbers that this tool appends to the boot
arguments in the menu, so no file system and no file extents are involved. The X1E baseline kept the
same data in files on an exFAT volume and measured their extents with a Windows script.

Only an external USB whole disk with 512-byte sectors is accepted, and only after the exact
confirmation text has been typed. The partition table and both raw partitions are written through
the whole-disk node by this tool itself: /usr/sbin/gpt refuses "create" on current macOS
("operation not permitted"). Python 3.9 or later, standard library only. The AEA key of the OS
image is fetched with `ipsw` (brew install blacktop/tap/ipsw) and used by /usr/bin/aea.
"""

import argparse
import binascii
import fcntl
import hashlib
import json
import os
import plistlib
import re
import runpy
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

# macOS 27.3.1 (26C91): image members of the IPSW with the digests of the decrypted images, as pinned
# in tools/add-os-profile.py. The root policies in the CI bundle are
# built from the same digests.
WINDOWS = (
    ('OS', '141-78788-090', 'efda5932e82e16be774cc93f6fb75072dfc8033f44f2c4a7bcfd0ebc90679f02'),
    ('SystemOS', '141-78703-092', 'fb1c25bc24936addb7dbf524db6d57fb552abf5fdb4598d2631bbd28d5d2c4fc'),
    ('App', '141-78526-093', 'dce4486e4d8e380b32fff4500e10c60cd97ede2dccfa8a5e2b63f7a85d31a326'),
)

TYPE_ESP = 'C12A7328-F81F-11D2-BA4B-00A0C93EC93B'
# Partition types no operating system mounts: the Linux reserved type.
TYPE_RAW = '8DA63339-0007-60C0-C436-083AC8230908'

ESP_START = 2048                    # sectors: 1 MiB
ESP_SECTORS = 2 * 1024 * MIB // SECTOR
LOG_BLOCKS = 1027                   # 4096-byte blocks, as YogaBootLog expects
LOG_SECTORS = 8 * MIB // SECTOR
LOG_SNAPSHOTS = (1, 514)            # blocks of the two snapshot headers
NOTE_OFFSET = 1020 * MIB            # one block: what the bundle says about its build, for the export of the logs
FW_OFFSET = 1024 * MIB              # of the wireless firmware image in partition 4, behind the logs
FW_LIMIT = 64 * MIB
SENSORS_OFFSET = 1536 * MIB          # 1 MiB of partition 4: what the audio processor wrote down about the sensors; written by the kernel only (YogaUsbTransport.cpp, sensorBlocks)
IMAGE_OFFSET = 2048 * MIB            # of the internal disk's loader volume in partition 4, one block in front of it (surface_inner.h, INNER_IMAGE_AT)
TAKEN_OFFSET = 512 * MIB             # of the internal disk's logs in partition 4, put there on the Surface (surface_inner.h, INNER_TAKEN_AT)
LOG_BOOTS = 64                      # log regions at the start of partition 4, package/yoga-usb/SurfaceLogArchive.h
JOURNAL_SECTORS = 4 * 1024 * MIB // SECTOR
DATA_SECTORS = 256 * 1024 * MIB // SECTOR        # at most; a smaller disk gives what it has
DATA_NEW = b'SURFNEW1'                      # first block of a Data partition the kernel is to start over
DATA_STORE = b'SHNGDATA'                    # the store's own header (UniXNU RamBlock, PersistOverlay.h)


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


def find_disk():
    """The one attached external USB disk that this tool made, for --update-loader and --dump-log without --disk.

    A disk qualifies only if check_disk accepts it and inspect_disk finds the whole layout, so a disk number that macOS
    gave to some other disk can never be picked up by habit.
    """
    result = run('diskutil', 'list', '-plist', 'external', 'physical', capture=True)
    found = []
    for candidate in plistlib.loads(result.stdout).get('WholeDisks', []):
        try:
            name, _ = check_disk(candidate)
            fd = open_disk(name, write=False)
            try:
                inspect_disk(fd)
            finally:
                os.close(fd)
        except (Refused, OSError, struct.error, KeyError):
            continue
        found.append(name)
    if not found:
        raise Refused('No attached external USB disk carries the layout of this tool. Attach the system disk (or give --disk).')
    if len(found) > 1:
        raise Refused('More than one attached disk carries the layout of this tool (' + ', '.join(found) + '); give one with --disk.')
    say(f'Using {found[0]}: the only attached disk with the layout of this tool')
    return found[0]


def find_move(wanted):
    """For --move: (disk to read, disk to erase). The first has this version's system; the second is the one named, or the only attached disk
    this tool made that has another release on it."""
    result = run('diskutil', 'list', '-plist', 'external', 'physical', capture=True)
    present, older = [], []
    for candidate in plistlib.loads(result.stdout).get('WholeDisks', []):
        if candidate == wanted:
            continue
        try:
            name, _ = check_disk(candidate)
            fd = open_disk(name, write=False)
            try:
                parts = inspect_disk(fd)[0]
                head = read_at(fd, parts[2][0] * SECTOR, HEADER_SIZE)
            finally:
                os.close(fd)
        except (Refused, OSError, struct.error, KeyError):
            continue
        try:
            check_system(head)
            present.append(name)
        except Refused:
            older.append(name)
    return choose_move(present, older, wanted)


def choose_move(present, older, wanted):
    if len(present) != 1:
        raise Refused('--move needs exactly one attached disk with this version\'s system to copy from; found: ' + (', '.join(present) or 'none') +
                      '. If one of them is the disk to be erased, name it with --disk.')
    if not wanted and len(older) != 1:
        raise Refused('--move needs exactly one attached disk of this port with an older system to make anew; found: ' + (', '.join(older) or 'none') +
                      '. Attach it, or name the disk to be erased with --disk (see --list).')
    return present[0], wanted or older[0]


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
                                  'This is not the 26C91 image the kernel was built for.')
                stamp.write_text(f'{pinned} {plain.stat().st_size}\n')
            size = plain.stat().st_size
            if not size or size % SECTOR:
                raise Refused(f'{plain.name} is not a whole-sector disk image')
            images.append((name, plain, size, pinned))
    finally:
        if archive is not None:
            archive.close()
    return images


def check_system(header):
    """The system on a disk against the one this version's kernel is built for, from the header in front of the system images. A kernel
    does not start another release's system (the owner-signed policies name each image), and two disks with different ones are in use."""
    there = {}
    for index in range(min(int.from_bytes(header[12:16], 'little'), 8)):
        name, _, _, _, _, digest = struct.unpack_from('<32sQQII32s40x', header, 24 + 128 * index)
        there[name.rstrip(b'\0').decode(errors='replace')] = digest.hex()
    if there != {name: digest for name, _, digest in WINDOWS}:
        raise Refused('This disk has another macOS release on it than the one this version of the port is for. Nothing was changed. '
                      'For the disk with the other release, use the branch it was made from; to put this release on it, make the disk anew (--ipsw).')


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
    """macOS reads a raw disk in whole sectors only, so what is asked for is widened to that and cut out again."""
    lead, wanted = offset % SECTOR, size
    offset -= lead
    size = (lead + size + SECTOR - 1) // SECTOR * SECTOR
    parts = []
    while size:
        block = os.pread(fd, size, offset)
        if not block:
            raise Refused('short read from the disk')
        parts.append(block)
        offset += len(block)
        size -= len(block)
    return b''.join(parts)[lead:lead + wanted]


def write_root(fd, base, placed, header, total):
    """Write the root windows at byte offset `base` of the open device and read them back."""
    write_at(fd, base, header)
    write_at(fd, base + HEADER_SIZE, bytes(MIB - HEADER_SIZE))
    for name, path, offset, size, _ in placed:
        done = 0
        with open(path, 'rb') as source:
            while done < size:
                block = source.read(min(CHUNK, size - done))
                if not block:
                    raise Refused(f'{path.name}: short read')
                write_at(fd, base + offset + done, block)
                done += len(block)
                if done % (1024 * MIB) < CHUNK or done == size:
                    say(f'  {name}: wrote {done / 1e9:.1f} of {size / 1e9:.1f} GB')
        tail = (size + MIB - 1) // MIB * MIB - size
        if tail:
            write_at(fd, base + offset + size, bytes(tail))
    os.fsync(fd)
    if read_at(fd, base, HEADER_SIZE) != header:
        raise Refused('root header readback mismatch')
    for name, _, offset, size, digest in placed:
        say(f'  {name}: reading back')
        position = [base + offset]

        def read(count):
            block = read_at(fd, position[0], count)
            position[0] += len(block)
            return block
        if sha256_stream(read, size) != digest:
            raise Refused(f'{name}: readback SHA-256 mismatch on the disk')
    assert total % MIB == 0


def write_log(fd, base, identity=None):
    identity = identity or uuid.uuid4().bytes
    header = bytearray(4096)
    header[0:8] = b'YOGALOG1'
    header[8:24] = identity
    struct.pack_into('<I', header, 24, LOG_BLOCKS)
    write_at(fd, base, bytes(header))
    write_at(fd, base + 4096, bytes((LOG_BLOCKS - 1) * 4096))
    os.fsync(fd)
    if read_at(fd, base, 4096) != bytes(header):
        raise Refused('log header readback mismatch')
    return identity.hex()


def log_regions(parts):
    return [parts[4][0] * SECTOR + index * LOG_BLOCKS * 4096 for index in range(LOG_BOOTS)]


def newest_snapshot(fd, base):
    """The highest snapshot number in a log region, 0 if it holds none (what SurfaceLogArchive.h looks at)."""
    best = 0
    for block in LOG_SNAPSHOTS:
        magic, sequence, _, size = struct.unpack_from('<8sQQI', read_at(fd, base + block * 4096, 4096), 0)
        if magic == b'YOGASNP1' and 0 < size <= 2 * MIB and sequence < 1 << 48:
            best = max(best, sequence)
    return best


def prepare_logs(fd, parts, clear):
    """Make room for the logs of LOG_BOOTS boots, or keep what is there. Returns (log identity, boots kept)."""
    regions = log_regions(parts)
    first = read_at(fd, regions[0], 4096)
    whole = first[:8] == b'YOGALOG1' and first[8:24] != bytes(16) and all(read_at(fd, base, 4096) == first for base in regions)
    single = parts[3][0] * SECTOR
    if whole and not clear:
        if read_at(fd, single, 4096) != first:
            write_log(fd, single, first[8:24])
        return first[8:24].hex(), sum(newest_snapshot(fd, base) != 0 for base in regions)
    identity = write_log(fd, single)
    header = read_at(fd, single, 4096)
    write_at(fd, parts[4][0] * SECTOR + TAKEN_OFFSET, bytes(4096))         # logs taken along from the internal disk go with the others
    for base in regions:
        for block in LOG_SNAPSHOTS:
            write_at(fd, base + block * 4096, bytes(4096))
    os.fsync(fd)
    for base in regions:
        write_at(fd, base, header)
    os.fsync(fd)
    if any(read_at(fd, base, 4096) != header or newest_snapshot(fd, base) for base in regions):
        raise Refused('boot log regions: readback mismatch')
    return identity, 0


def write_firmware(fd, parts, bundle, manifest):
    """The bundle's wireless firmware onto the disk; the kernel finds it from surface-logs=. False if the bundle has none."""
    digest = manifest['sha256'].get('wireless-fw.img')
    if not digest:
        return False
    data = (bundle / 'wireless-fw.img').read_bytes()
    if hashlib.sha256(data).hexdigest() != digest or data[:8] != b'SURFFW01' or len(data) % 4096 or len(data) > FW_LIMIT:
        raise Refused('wireless-fw.img does not match the bundle manifest')
    base = parts[4][0] * SECTOR + FW_OFFSET
    if read_at(fd, base, len(data)) != data:
        write_at(fd, base, data)
        os.fsync(fd)
        if read_at(fd, base, len(data)) != data:
            raise Refused('wireless firmware: readback mismatch')
    return True


def write_note(fd, parts, manifest):
    """Keeps the bundle's note about its build, together with the entry list, for pack_boots. Older ones stay in front of it, as many as fit."""
    base = parts[4][0] * SECTOR + NOTE_OFFSET
    line = json.dumps({'build': manifest.get('build', {}), 'entries': ['xnu', *manifest.get('boot_args_variants', {})]}).encode() + b'\n'
    old = read_at(fd, base, 4096).rstrip(b'\0')
    old = old[8:] if old[:8] == b'SURFNOTE' else b''
    if old.endswith(line):
        return
    lines = (old + line).splitlines(keepends=True)
    while len(b''.join(lines)) > 4088 and len(lines) > 1:
        lines.pop(0)
    data = b'SURFNOTE' + b''.join(lines)[:4088]
    write_at(fd, base, data + bytes(4096 - len(data)))


def read_note(fd, parts):
    data = read_at(fd, parts[4][0] * SECTOR + NOTE_OFFSET, 4096)
    return data[8:].rstrip(b'\0') if data[:8] == b'SURFNOTE' else b''


def read_boots(fd, parts):
    """[(snapshot number, raw region)] of the boots on the disk, oldest first; the single region of partition 3 last if only it has a log."""
    found = []
    for base in log_regions(parts):
        number = newest_snapshot(fd, base)
        if number and read_at(fd, base, 8) == b'YOGALOG1':
            found.append((number, base))
    if not found and newest_snapshot(fd, parts[3][0] * SECTOR):
        found.append((1, parts[3][0] * SECTOR))
    return [(number, read_at(fd, base, LOG_BLOCKS * 4096)) for number, base in sorted(found)]


def read_taken(fd, parts):
    """The logs of a system on the Surface's internal disk, taken along on this one (inner_take_logs). (when, note, [(snapshot number, raw region)]
    oldest first), or None if there are none."""
    base = parts[4][0] * SECTOR + TAKEN_OFFSET
    head = read_at(fd, base, 4096)
    magic, version, blocks, crc, when, own = struct.unpack_from('<8sIII4xQI', head, 0)
    if magic != b'SURFLOGX' or version != 1 or own != binascii.crc32(head[:32]) or blocks != 1 + LOG_BOOTS * LOG_BLOCKS:
        return None
    data = b''.join(read_at(fd, base + 4096 + at, min(CHUNK, blocks * 4096 - at)) for at in range(0, blocks * 4096, CHUNK))
    if binascii.crc32(data) != crc:
        raise Refused('The logs of the internal disk on this disk are damaged. Copy them again on the Surface (sysctl kern.surface_logs_copy=1).')
    note = data[8:4096].rstrip(b'\0') if data[:8] == b'SURFNOTE' else b''
    boots = []
    for index in range(LOG_BOOTS):
        raw = data[4096 * (1 + index * LOG_BLOCKS):4096 * (1 + (index + 1) * LOG_BLOCKS)]
        best = 0
        for block in LOG_SNAPSHOTS:
            magic, sequence, _, size = struct.unpack_from('<8sQQI', raw, block * 4096)
            if magic == b'YOGASNP1' and 0 < size <= 2 * MIB and sequence < 1 << 48:
                best = max(best, sequence)
        if best and raw[:8] == b'YOGALOG1':
            boots.append((best, raw))
    return when, note, sorted(boots)


def pack_boots(boots, target, note=b'', folder=''):
    """One text file a boot, and a list of them. folder: added to an archive that is there, under this name. Returns the lines of the list."""
    read_log = runpy.run_path(str(Path(__file__).resolve().parent / 'read-yoga-boot-log.py'))['read_log']
    lines = []
    with zipfile.ZipFile(target, 'a' if folder else 'w', zipfile.ZIP_DEFLATED) as archive:
        for index, (_, raw) in enumerate(boots, 1):
            try:
                _, panic, text = read_log(raw)
            except ValueError:
                archive.writestr(f'{folder}{index:02d}-damaged.bin', raw)
                lines.append(f'{index:2d}  damaged, raw copy kept')
                continue
            entry = re.search(rb'Surface boot: entry=([A-Za-z0-9_]+)', text)
            entry = entry.group(1).decode() if entry else 'unknown'
            times = re.findall(rb'^\[(\d+)us\]', text, re.M)
            seconds = int(times[-1]) // 1000000 if times else 0
            archive.writestr(f'{folder}{index:02d}-{entry}{"-panic" if panic else ""}.txt', text)
            lines.append(f'{index:2d}  {entry:10s} {seconds:5d} s{"  panic" if panic else ""}')
        archive.writestr(f'{folder}boots.txt', '\n'.join(lines) + '\n')
        if note:
            archive.writestr(f'{folder}builds.txt', note)
    return lines


# --- partitioning ---------------------------------------------------------------------------------

def open_disk(name, write):
    device = f'/dev/r{name}'
    try:
        return os.open(device, os.O_RDWR if write else os.O_RDONLY)
    except PermissionError:
        raise Refused(f'macOS did not allow opening {device}. Give Terminal "Full Disk Access" in System Settings > '
                      'Privacy & Security, quit and reopen Terminal, and run the same command again.')
    except OSError as error:
        raise Refused(f'{device} could not be opened: {error}')


def media_sectors(fd):
    if sys.platform == 'darwin':
        count = struct.unpack('<Q', fcntl.ioctl(fd, 0x40086419, bytes(8)))[0]   # DKIOCGETBLOCKCOUNT
        size = struct.unpack('<I', fcntl.ioctl(fd, 0x40046418, bytes(4)))[0]    # DKIOCGETBLOCKSIZE
        if size != SECTOR:
            raise Refused(f'the disk reports {size}-byte sectors')
        return count
    return os.fstat(fd).st_size // SECTOR


GPT_ENTRIES = 128
GPT_TABLE_SECTORS = GPT_ENTRIES * 128 // SECTOR


def gpt_header(own, other, table, sectors, disk_guid, table_crc):
    header = bytearray(struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x00010000, 92, 0, 0, own, other,
                                   2 + GPT_TABLE_SECTORS, sectors - 2 - GPT_TABLE_SECTORS, disk_guid.bytes_le,
                                   table, GPT_ENTRIES, 128, table_crc))
    struct.pack_into('<I', header, 16, binascii.crc32(bytes(header)) & 0xffffffff)
    return bytes(header) + bytes(SECTOR - len(header))


def write_gpt(fd, root_sectors):
    """Write a protective MBR and both GPT copies; return {index: (start sector, sectors)}."""
    sectors = media_sectors(fd)
    plan = ((1, ESP_SECTORS, TYPE_ESP, 'EFI System Partition'), (2, root_sectors, TYPE_RAW, 'surface-root'),
            (3, LOG_SECTORS, TYPE_RAW, 'surface-log'), (4, JOURNAL_SECTORS, TYPE_RAW, 'surface-journal'))
    starts = {}
    table = bytearray(GPT_ENTRIES * 128)
    cursor = ESP_START
    for index, count, kind, label in plan:
        struct.pack_into('<16s16sQQQ72s', table, (index - 1) * 128, uuid.UUID(kind).bytes_le, uuid.uuid4().bytes_le,
                         cursor, cursor + count - 1, 0, label.encode('utf-16-le'))
        starts[index] = (cursor, count)
        cursor += count
    if cursor > sectors - 2 - GPT_TABLE_SECTORS:
        raise Refused('the disk is too small for this layout')
    table_crc = binascii.crc32(bytes(table)) & 0xffffffff
    disk_guid = uuid.uuid4()
    mbr = bytearray(SECTOR)
    struct.pack_into('<B3sB3sII', mbr, 446, 0, b'\x00\x02\x00', 0xee, b'\xff\xff\xff', 1, min(sectors - 1, 0xffffffff))
    mbr[510:512] = b'\x55\xaa'
    primary = gpt_header(1, sectors - 1, 2, sectors, disk_guid, table_crc)
    backup = gpt_header(sectors - 1, 1, sectors - 1 - GPT_TABLE_SECTORS, sectors, disk_guid, table_crc)
    head = bytes(mbr) + primary + bytes(table)
    # Clear whatever the old layout left where the new partitions begin, so nothing old is recognised there.
    write_at(fd, 0, head + bytes(ESP_START * SECTOR - len(head)))
    for index in starts:
        write_at(fd, starts[index][0] * SECTOR, bytes(MIB))
    write_at(fd, (sectors - 1 - GPT_TABLE_SECTORS) * SECTOR, bytes(table) + backup)
    os.fsync(fd)
    if read_at(fd, 0, len(head)) != head or \
            read_at(fd, (sectors - 1 - GPT_TABLE_SECTORS) * SECTOR, len(table) + SECTOR) != bytes(table) + backup:
        raise Refused('partition table readback mismatch')
    return starts


def inspect_disk(fd):
    """Check that the disk carries this tool's layout; return (partitions, root bytes, log id)."""
    parts = read_gpt(fd)
    if (not {1, 2, 3, 4} <= set(parts) <= {1, 2, 3, 4, 5} or parts.get(1) != (ESP_START, ESP_SECTORS) or parts[3][1] != LOG_SECTORS or
            parts[2][0] != ESP_START + ESP_SECTORS or parts[3][0] != parts[2][0] + parts[2][1] or
            (5 in parts and parts[5][0] < parts[4][0] + parts[4][1])):
        raise Refused('This disk does not carry the layout of this tool; make it with --ipsw first.')
    header = read_at(fd, parts[2][0] * SECTOR, HEADER_SIZE)
    magic, version, count, total = struct.unpack_from('<8sIIQ', header, 0)
    if (magic != b'SHNGROOT' or hashlib.sha256(header[:HASH_OFFSET]).digest() != header[HASH_OFFSET:] or
            total != parts[2][1] * SECTOR):
        raise Refused('The root window header on partition 2 is missing or damaged; make the disk again with --ipsw.')
    log = read_at(fd, parts[3][0] * SECTOR, 4096)
    if log[:8] != b'YOGALOG1' or struct.unpack_from('<I', log, 24)[0] != LOG_BLOCKS:
        raise Refused('The boot log header on partition 3 is missing; make the disk again with --ipsw.')
    return parts, total, log[8:24].hex()


def seed_identity(path):
    """(bytes of the disk, SHA-256 identity) of a packed first-install Data volume, as RamBlock's SeedDisk.h computes it."""
    blob = path.read_bytes()
    if len(blob) < 32 or blob[:8] != b'DBRDISK1':
        raise Refused(f'{path.name} is not a packed Data volume')
    _, page, logical, count = struct.unpack_from('<IIQQ', blob, 8)
    if page != 4096 or logical <= 1 << 31:
        raise Refused(f'{path.name}: unexpected Data volume format')
    digest = hashlib.sha256(b'SHNGSEED2' + struct.pack('<Q', logical))
    cursor = 32 + 16 * count
    for index in range(count):
        offset, length = struct.unpack_from('<QQ', blob, 32 + 16 * index)
        for at in range(0, length, 4096):
            data = blob[cursor + at:cursor + at + 4096]
            if any(data):
                digest.update(struct.pack('<Q', (offset + at) // 4096) + data)
        cursor += length
    if cursor != len(blob):
        raise Refused(f'{path.name} is damaged')
    return logical, digest.digest()


def store_sectors(logical):
    """Room the persistent store needs for a disk of LOGICAL bytes: a header block, the bitmap and every page."""
    pages = logical // 4096
    return (1 + (pages + 32767) // 32768 + pages) * 4096 // SECTOR


def data_state(fd, parts, seed):
    """Of partition 5: 'none', 'new' (to be started over), 'ours' (Data of this seed), 'other' (of another one), 'unknown'."""
    if 5 not in parts:
        return 'none'
    head = read_at(fd, parts[5][0] * SECTOR, 4096)
    if head[:8] == DATA_NEW:
        return 'new'
    if head[:8] != DATA_STORE or struct.unpack_from('<I', head, 60)[0] != binascii.crc32(head[:60]) & 0xffffffff:
        return 'unknown'
    return 'ours' if (struct.unpack_from('<Q', head, 16)[0] * 4096, head[24:56]) == seed else 'other'


def plan_data(fd, parts, logical):
    """Where partition 5 is, or would go: from the end of partition 4 to the end of the disk, at most DATA_SECTORS."""
    if 5 in parts:
        first, count = parts[5]
    else:
        first = (parts[4][0] + parts[4][1] + 2047) // 2048 * 2048
        # READ(10), which the kernel driver uses, reaches the first 2 TiB.
        end = min(media_sectors(fd) - 2 - GPT_TABLE_SECTORS, 0xffffffff)
        count = min(DATA_SECTORS, max(0, end - first) // 2048 * 2048)
    need = store_sectors(logical)
    if count < need:
        raise Refused(f'the Data partition needs {need * SECTOR / 1e9:.0f} GB, there is room for {count * SECTOR / 1e9:.0f} GB')
    return first, count


def add_data_partition(fd, first, count):
    """Add entry 5 to both copies of the partition table. The other entries, and everything outside the tables, stay as they are."""
    sectors = media_sectors(fd)
    copies = []
    for own in (1, sectors - 1):
        header = read_at(fd, own * SECTOR, SECTOR)
        size = struct.unpack_from('<I', header, 12)[0]
        checked = bytearray(header[:size])
        struct.pack_into('<I', checked, 16, 0)
        if (header[:8] != b'EFI PART' or size != 92 or struct.unpack_from('<I', header, 16)[0] != binascii.crc32(bytes(checked)) & 0xffffffff
                or struct.unpack_from('<Q', header, 24)[0] != own or struct.unpack_from('<II', header, 80) != (GPT_ENTRIES, 128)):
            raise Refused('a copy of the partition table is not as this tool wrote it; nothing was changed')
        lba = struct.unpack_from('<Q', header, 72)[0]
        table = read_at(fd, lba * SECTOR, GPT_ENTRIES * 128)
        if struct.unpack_from('<I', header, 88)[0] != binascii.crc32(table) & 0xffffffff:
            raise Refused('a copy of the partition table is damaged; nothing was changed')
        copies.append((own, lba, header, table))
    if copies[0][3] != copies[1][3] or any(copies[0][3][4 * 128:5 * 128]):
        raise Refused('the two copies of the partition table differ, or entry 5 is taken; nothing was changed')
    table = bytearray(copies[0][3])
    struct.pack_into('<16s16sQQQ72s', table, 4 * 128, uuid.UUID(TYPE_RAW).bytes_le, uuid.uuid4().bytes_le, first, first + count - 1, 0,
                     'surface-data'.encode('utf-16-le'))
    crc = binascii.crc32(bytes(table)) & 0xffffffff
    guid = uuid.UUID(bytes_le=copies[0][2][56:72])
    # The backup first: whatever happens in between, one good copy remains.
    for own, lba, _, _ in reversed(copies):
        header = gpt_header(own, sectors - own, lba, sectors, guid, crc)
        write_at(fd, lba * SECTOR, bytes(table))
        write_at(fd, own * SECTOR, header)
        os.fsync(fd)
        if read_at(fd, lba * SECTOR, len(table)) != bytes(table) or read_at(fd, own * SECTOR, SECTOR) != header:
            raise Refused('partition table readback mismatch')


def mark_data_new(fd, first):
    head = DATA_NEW + uuid.uuid4().bytes + bytes(4096 - 24)
    write_at(fd, first * SECTOR, head)
    os.fsync(fd)
    if read_at(fd, first * SECTOR, 4096) != head:
        raise Refused('Data partition readback mismatch')


def copy_data(source, source_first, target, target_first, logical):
    """The saved Data of one disk onto another (UniXNU RamBlock, PersistOverlay.h): its bitmap says which pages there are, places are relative to the
    partition. Read back; the header goes last, so a copy that stopped is no Data. Returns the bytes written."""
    pages = logical // 4096
    bitmap_blocks = (pages + 32767) // 32768
    here, there = source_first * SECTOR, target_first * SECTOR
    head, bits = read_at(source, here, 4096), read_at(source, here + 4096, bitmap_blocks * 4096)
    write_at(target, there, bytes(4096))
    os.fsync(target)
    write_at(target, there + 4096, bits)
    spans = []
    group = CHUNK // 4096
    for first in range(0, pages, group):
        part = bits[first // 8:(first + group) // 8]
        if not any(part):
            continue
        value = int.from_bytes(part, 'little')
        low, high = (value & -value).bit_length() - 1, value.bit_length()        # what lies between two saved pages goes along
        spans.append(((1 + bitmap_blocks + first + low) * 4096, (min(high, pages - first) - low) * 4096))
    total, done, written, back = sum(size for _, size in spans), 0, hashlib.sha256(), hashlib.sha256()
    for at, size in spans:
        block = read_at(source, here + at, size)
        written.update(block)
        write_at(target, there + at, block)
        if (done + size) // (1024 * MIB) > done // (1024 * MIB) or done + size == total:
            say(f'  Data: wrote {(done + size) / 1e9:.1f} of {total / 1e9:.1f} GB')
        done += size
    os.fsync(target)
    say('  Data: reading back')
    for at, size in spans:
        back.update(read_at(target, there + at, size))
    if back.digest() != written.digest() or read_at(target, there + 4096, len(bits)) != bits:
        raise Refused('Data: readback mismatch on the disk')
    if read_at(source, here, 4096) != head:
        raise Refused('the disk that is copied from changed meanwhile')
    write_at(target, there, head)
    os.fsync(target)
    if read_at(target, there, 4096) != head:
        raise Refused('Data: header readback mismatch')
    return total


def confirm_data(name, state, count, assume_yes):
    say('')
    if state == 'none':
        say(f'{name}: a new {count * SECTOR / 1e9:.0f} GB partition for the macOS Data volume goes into the free space of the disk. '
            'The other partitions stay.')
    else:
        say(f'{name}: EVERYTHING SAVED IN macOS ON THE SURFACE WILL BE DROPPED (accounts, settings, files). The system stays.')
    if not assume_yes and input('Type "NEW DATA" to continue: ').strip() != 'NEW DATA':
        raise Refused('Confirmation text did not match; nothing was changed.')


def read_gpt(fd):
    header = read_at(fd, SECTOR, SECTOR)
    if header[:8] != b'EFI PART':
        raise Refused('the disk has no GPT')
    table_lba, count, size = struct.unpack_from('<QII', header, 72)
    table = read_at(fd, table_lba * SECTOR, (count * size + SECTOR - 1) // SECTOR * SECTOR)
    found = {}
    for index in range(count):
        first, last = struct.unpack_from('<QQ', table, index * size + 32)
        if any(table[index * size:index * size + 16]):
            found[index + 1] = (first, last - first + 1)
    return found


def wait_for(name, path):
    for attempt in range(300):
        if os.path.exists(path):
            return
        if attempt % 50 == 49:
            run('diskutil', 'list', f'/dev/{name}', check=False, capture=True)   # nudges a rescan
        time.sleep(0.1)
    shown = run('diskutil', 'list', f'/dev/{name}', check=False, capture=True).stdout.decode(errors='replace')
    raise Refused(f'{path} did not appear after the partition table was written. Unplug the disk, plug it in again '
                  f'and send this output:\n{shown}')


def format_esp(name):
    wait_for(name, f'/dev/r{name}s1')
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
    # One line per menu entry that starts the kernel: the main entry and the bundle's variants of it.
    line = ['args = ' + json.dumps(value)
            for value in [manifest['boot_args'], *manifest.get('boot_args_variants', {}).values()]]
    for item in line:
        if config.count(item + '\n') != 1:
            raise Refused('The boot menu of the bundle does not carry each set of manifest boot arguments exactly once.')
    return manifest, files, config, line


def install_esp(bundle, files, config, line, storage_args, mount, report, entries=''):
    for name in files:
        target = mount / name[len('esp/'):]
        target.parent.mkdir(parents=True, exist_ok=True)
        if name.endswith('/unixnu.toml'):
            continue
        shutil.copyfile(bundle / name, target)
    menu = config
    extra = report.pop('extra_args', '')
    for item in line:
        # DarwinBoot and the kernel hold 1024 bytes, the closing zero included; what does not fit is lost without a word.
        whole = json.loads(item[len('args = '):]) + ' ' + storage_args + (' ' + extra if extra else '')
        if len(whole) > 1023:
            raise Refused(f'The boot arguments come to {len(whole)} characters, 1023 fit. Pass fewer with --args.')
        menu = menu.replace(item + '\n', item[:-1] + ' ' + storage_args + (' ' + extra if extra else '') + '"\n')
    if entries:
        last = menu.rindex('[[entry]]\nid = "reset"')
        menu = menu[:last] + entries + menu[last:]
    if extra:
        report['extra_args'] = extra
    entry = report.pop('default_entry', None)
    if entry is not None:
        identifiers = re.findall(r'^id = "([^"]+)"$', menu, re.M)
        default = re.search(r'^default = "([^"]+)"$', menu, re.M)
        if entry not in identifiers or entry == 'reset' or default is None:
            raise Refused(f'--entry {entry}: the boot menu has ' + ', '.join(i for i in identifiers if i != 'reset'))
        menu = menu.replace(default.group(0), f'default = "{entry}"', 1)
        report['default_entry'] = entry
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


# --- the loader's volume for the internal disk ------------------------------------------------------

INTERNAL_FIRST = '''[[entry]]
id = "internal"
title = "Start macOS from the internal disk from now on"
type = "action"
action = "internal-first"
'''
INTERNAL_REMOVE = '''[[entry]]
id = "internalremove"
title = "Windows first again (macOS from the internal disk only by this menu)"
type = "action"
action = "internal-remove"
'''


def internal_menu(config, line, quiet=1000):
    """The bundle's menu as the internal disk's loader has it: every kernel entry starts from there, and without a menu unless a key comes."""
    menu = config
    for item in line:
        if len(json.loads(item[len('args = '):])) + len(' surface-inner=1') > 1023:
            raise Refused('The boot arguments for the internal disk are too long.')
        menu = menu.replace(item + '\n', item[:-1] + ' surface-inner=1"\n')
    if not re.search(r'^quiet = ', menu, re.M):
        menu = re.sub(r'^(timeout = \d+\n)', rf'\g<1>quiet = {quiet}\n', menu, count=1, flags=re.M)
    # What starts from the internal disk without a key is the everyday entry, not the one with what is under test (the owner, 2026-12-27:
    # "what an installer puts on the internal disk is the entry day"). Until 2026-12-31 this menu kept the bundle's own default, which is
    # the entry under test since that day. A bundle without an entry "day" keeps its own.
    if re.search(r'^id = "day"$', menu, re.M):
        menu, changed = re.subn(r'^default = "[^"]+"$', 'default = "day"', menu, count=1, flags=re.M)
        if changed != 1:
            raise Refused('The boot menu names no entry that starts by itself.')
    last = menu.rindex('[[entry]]\nid = "reset"')
    return menu[:last] + INTERNAL_REMOVE + menu[last:]


def internal_volume(bundle, files, config, line, manifest, target):
    """The image. Its files are the bundle's own, checked against its manifest already."""
    write_volume = runpy.run_path(str(Path(__file__).resolve().parent / 'surface_fat.py'))['write_volume']
    content = {name[len('esp/'):]: bundle / name for name in files if not name.endswith('/unixnu.toml')}
    content['EFI/UniXNU/unixnu.toml'] = internal_menu(config, line).encode()
    content['EFI/UniXNU/internal.id'] = (json.dumps(manifest.get('build', {})) + '\n').encode()
    return write_volume(target, content)


def write_internal(fd, parts, image):
    """The image behind the logs and the firmware in partition 4; its first block, which makes it count, last."""
    size = image.stat().st_size
    base = parts[4][0] * SECTOR + IMAGE_OFFSET
    if size % 4096 or IMAGE_OFFSET + 4096 + size > parts[4][1] * SECTOR:
        raise Refused(f'the loader volume for the internal disk ({size / 1e6:.0f} MB) does not fit partition 4')
    write_at(fd, base, bytes(4096))
    crc, at = 0, base + 4096
    with open(image, 'rb') as stream:
        while block := stream.read(CHUNK):
            write_at(fd, at, block)
            crc = binascii.crc32(block, crc)
            at += len(block)
    os.fsync(fd)
    back, at = 0, base + 4096
    while at < base + 4096 + size:
        block = read_at(fd, at, min(CHUNK, base + 4096 + size - at))
        back = binascii.crc32(block, back)
        at += len(block)
    if back != crc:
        raise Refused('loader volume for the internal disk: readback mismatch')
    head = struct.pack('<8sIIIII', b'SURFLDR1', 1, size // 4096, crc & 0xffffffff, 0, 0)
    head += struct.pack('<I', binascii.crc32(head) & 0xffffffff)
    head += bytes(4096 - len(head))
    write_at(fd, base, head)
    os.fsync(fd)
    if read_at(fd, base, 4096) != head:
        raise Refused('loader volume for the internal disk: readback mismatch')
    return size


# --- main -----------------------------------------------------------------------------------------

def storage_arguments(starts, total_bytes, log_id, archive=True):
    """archive: the bundle's kernel keeps a log for each boot (its manifest says boot_logs); an older one knows the single region only."""
    return (f'yoga-usb-root-lba={starts[2][0]} yoga-usb-root-sectors={total_bytes // SECTOR} '
            + (f'surface-logs={starts[4][0]},{LOG_BOOTS},{log_id[:8]}' if archive else f'yoga-usb-log-lba={starts[3][0]} yoga-usb-log-id={log_id}')
            + (f' surface-data={starts[5][0]},{starts[5][1]}' if 5 in starts else ''))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--list', action='store_true', help='list external physical disks and exit')
    parser.add_argument('--ipsw', type=Path, help='UniversalMac_27.3.1_26C91_Restore.ipsw')
    parser.add_argument('--bundle', type=Path, help='the usb-root-esp artifact of the CI run (zip or directory)')
    parser.add_argument('--disk', help='target whole disk, for example disk4 (optional with --update-loader and --dump-log)')
    parser.add_argument('--work', type=Path, help='directory for the extracted images (default: beside the IPSW)')
    parser.add_argument('--images-only', action='store_true', help='extract and verify the images, touch no disk')
    parser.add_argument('--yes', action='store_true', help='skip the typed confirmation')
    parser.add_argument('--args', metavar='ARGS', default='',
                        help='with --update-loader: further boot arguments for every kernel entry of the menu, for example '
                             '"gpu-fence-wake=0"; a switch can then be tried without building again')
    parser.add_argument('--entry', metavar='ID', help='with --update-loader: the menu entry that starts when no key is pressed '
                                                      '(default: the bundle\'s own, "xnu")')
    parser.add_argument('--update-loader', action='store_true',
                        help='replace only the loader bundle on a disk this tool made; needs --bundle')
    parser.add_argument('--new-data', action='store_true',
                        help='with --update-loader: make the partition that keeps the macOS Data volume, or start it over')
    parser.add_argument('--move', action='store_true',
                        help='make the attached disk with the older macOS anew (ERASED), with what is saved on the other attached one; needs --ipsw and --bundle')
    parser.add_argument('--for-internal', action='store_true',
                        help='with --update-loader: also lay down the loader volume for the internal disk, for the installer on the Surface')
    parser.add_argument('--dump-log', type=Path, metavar='FILE',
                        help='read-only: the logs of all boots on the disk, as one zip file')
    parser.add_argument('--clear-logs', action='store_true', help='with --update-loader: drop the logs of the boots so far')
    args = parser.parse_args()
    try:
        if sys.platform != 'darwin':
            raise Refused('This tool runs on macOS.')
        if args.new_data and not args.update_loader:
            raise Refused('--new-data goes with --update-loader and --bundle.')
        if args.move and (args.update_loader or args.dump_log or args.list or args.images_only):
            raise Refused('--move goes with --ipsw and --bundle only.')
        if args.clear_logs and not args.update_loader:
            raise Refused('--clear-logs goes with --update-loader and --bundle.')
        if args.for_internal and not args.update_loader:
            raise Refused('--for-internal goes with --update-loader and --bundle.')
        if args.list:
            list_disks()
            return
        if args.dump_log:
            if os.geteuid() != 0:
                raise Refused('Reading the disk needs root: run the same command with sudo.')
            name, _ = check_disk(args.disk or find_disk())
            run('diskutil', 'unmountDisk', 'force', f'/dev/{name}', check=False, capture=True)
            fd = open_disk(name, write=False)
            try:
                parts = read_gpt(fd)
                if 3 not in parts or parts[3][1] != LOG_SECTORS:
                    raise Refused(f'{name} does not carry the layout of this tool.')
                if 4 not in parts or parts[4][1] != JOURNAL_SECTORS:
                    raise Refused(f'{name} does not carry the layout of this tool.')
                boots, note, taken = read_boots(fd, parts), read_note(fd, parts), read_taken(fd, parts)
            finally:
                os.close(fd)
            if taken:
                # An installation carries this disk's logs over to the internal one; what is here already is not given twice.
                here = {raw for _, raw in boots}
                taken = taken[0], taken[1], [boot for boot in taken[2] if boot[1] not in here]
            if not boots and not (taken and taken[2]):
                raise Refused('No boot has written a log on this disk since it was prepared.')
            if args.dump_log.suffix == '.zip':
                for item in pack_boots(boots, args.dump_log, note):
                    say(item)
                if taken and taken[2]:
                    say(f'From the internal disk, copied on the Surface {time.strftime("%Y-%m-%d %H:%M", time.localtime(taken[0]))} (in the folder "internal"):')
                    for item in pack_boots(taken[2], args.dump_log, taken[1], 'internal/'):
                        say(item)
            elif not boots:
                raise Refused('Only logs of the internal disk are here: export them into a .zip.')
            else:
                args.dump_log.write_bytes(boots[-1][1])
            if os.environ.get('SUDO_UID', '').isdigit() and os.environ.get('SUDO_GID', '').isdigit():
                os.chown(args.dump_log, int(os.environ['SUDO_UID']), int(os.environ['SUDO_GID']))
            say(f'Wrote {args.dump_log} ({args.dump_log.stat().st_size} bytes). It holds information about this machine: do not publish it.')
            return
        if args.update_loader:
            if not args.bundle or not args.bundle.exists():
                raise Refused('Give --bundle with --update-loader.')
            if os.geteuid() != 0:
                raise Refused('Reading the disk layout needs root: run the same command with sudo.')
            with tempfile.TemporaryDirectory() as scratch:
                bundle = open_bundle(args.bundle, Path(scratch))
                manifest, files, config, line = check_bundle(bundle)
                name, info = check_disk(args.disk or find_disk())
                seed = seed_identity(bundle / 'esp/EFI/UniXNU/Payloads/scratch-data.img')
                fd = open_disk(name, write=False)
                try:
                    parts = inspect_disk(fd)[0]
                    check_system(read_at(fd, parts[2][0] * SECTOR, HEADER_SIZE))
                    state = data_state(fd, parts, seed)
                    place = plan_data(fd, parts, seed[0]) if args.new_data else None
                finally:
                    os.close(fd)
                if args.new_data:
                    confirm_data(name, state, place[1], args.yes)
                elif state == 'other':
                    raise Refused('The Data saved on this disk belongs to another first-install volume than the one in this bundle '
                                  '(add-macos-account.py was run again, or this bundle has no account). Nothing was changed. Use the bundle '
                                  'it was made with, or add --new-data to drop the saved Data and start over.')
                elif state == 'unknown':
                    raise Refused('Partition 5 holds no Data this port knows. Nothing was changed; --new-data starts it over.')
                run('diskutil', 'unmountDisk', 'force', f'/dev/{name}', check=False, capture=True)
                fd = open_disk(name, write=True)
                try:
                    if args.new_data:
                        if state == 'none':
                            add_data_partition(fd, *place)
                        mark_data_new(fd, place[0])
                    starts, total, _ = inspect_disk(fd)
                    log_id, kept = prepare_logs(fd, starts, args.clear_logs)
                    write_firmware(fd, starts, bundle, manifest)
                    write_note(fd, starts, manifest)
                    # An older version's volume must not stay beside this one's kernel: an update on the Surface would take it for this one.
                    write_at(fd, starts[4][0] * SECTOR + IMAGE_OFFSET, bytes(4096))
                    if args.for_internal:
                        say('Laying down the loader volume for the internal disk')
                        volume = Path(scratch) / 'internal.img'
                        internal_volume(bundle, files, config, line, manifest, volume)
                        say(f'  {write_internal(fd, starts, volume) / 1e6:.0f} MB')
                finally:
                    os.close(fd)
                if args.new_data:
                    time.sleep(3)        # macOS reads the partition table again when the writable node is closed
                wait_for(name, f'/dev/r{name}s1')
                storage_args = storage_arguments(starts, total, log_id, bool(manifest.get('boot_logs')))
                report = {
                    'disk_bytes': int(info.get('TotalSize') or 0),
                    'partitions': {str(index): {'start_lba': start, 'sectors': sectors}
                                   for index, (start, sectors) in starts.items()},
                    'root': {'bytes': total}, 'log': {'blocks': LOG_BLOCKS, 'id': log_id},
                    'boot_args_added': storage_args, 'loader_updated': True,
                }
                if args.entry:
                    report['default_entry'] = args.entry
                extra = args.args.split()
                for item in extra:
                    # Plain name or name=value only; the three names are the ones the kernel's seal does not allow for.
                    if not re.fullmatch(r'-?[A-Za-z0-9_.-]+(=[A-Za-z0-9_.,:/+-]*)?', item):
                        raise Refused(f'--args: {item!r} is not a plain boot argument')
                    if item.lstrip('-').split('=', 1)[0] in ('validation_disables', 'serverperfmode', 'lcks'):
                        raise Refused(f'--args: {item} is not allowed with this kernel')
                if extra:
                    report['extra_args'] = ' '.join(extra)
                say(f'Replacing the loader, kernel and boot menu on {name}s1')
                mount = mount_esp(name)
                if (mount / 'EFI').is_dir():
                    shutil.rmtree(mount / 'EFI')
                install_esp(bundle, files, config, line, storage_args, mount, report, INTERNAL_FIRST if args.for_internal else '')
                run('diskutil', 'unmountDisk', f'/dev/{name}', check=False, capture=True)
                run('diskutil', 'eject', f'/dev/{name}', check=False, capture=True)
            say('')
            say(f'Done. Boot arguments: {storage_args}')
            say(f'Logs: {kept} boots kept on the disk' if kept else 'Logs: empty; each boot from now on keeps its own')
            say({True: 'Data: starts new on partition 5 at the next boot; from then on it is kept.',
                 False: 'Data: kept on partition 5.' if 5 in starts else
                        'Data: in memory only, lost at power-off (--new-data makes a partition for it).'}[args.new_data])
            entries = ['xnu', *manifest.get('boot_args_variants', {})]
            if len(entries) > 1:
                say('Menu entries (number keys in the menu): ' + ', '.join(f'{n + 1} = {name}' for n, name in enumerate(entries))
                    + f'; starts by itself: {args.entry or "xnu"}')
            if args.args.split():
                say('Added to every entry: ' + ' '.join(args.args.split()))
            say('The disk is ejected and can be moved to the Surface.')
            return
        if not args.ipsw or not args.ipsw.is_file():
            raise Refused('Give the IPSW with --ipsw.')
        work = args.work or args.ipsw.parent / 'surface-macos-images'
        images = prepare_images(args.ipsw, work)
        placed, header, total = root_layout(images)
        say(f'Root windows: {total / 1e9:.1f} GB in {len(placed)} images')
        if args.images_only:
            return
        if not args.bundle or not args.bundle.exists() or not (args.disk or args.move):
            raise Refused('Give --bundle and --disk, or --images-only.')
        if os.geteuid() != 0:
            raise Refused('Writing the disk needs root: run the same command with sudo.')
        with tempfile.TemporaryDirectory() as scratch:
            bundle = open_bundle(args.bundle, Path(scratch))
            manifest, files, config, line = check_bundle(bundle)
            source = None
            if args.move:
                source, target = find_move(args.disk.replace('/dev/', '') if args.disk else None)
                seed = seed_identity(bundle / 'esp/EFI/UniXNU/Payloads/scratch-data.img')
            name, info = check_disk(target if args.move else args.disk)
            end = ESP_START + ESP_SECTORS + total // SECTOR + LOG_SECTORS + JOURNAL_SECTORS + 2048
            if args.move:
                run('diskutil', 'unmountDisk', 'force', f'/dev/{source}', check=False, capture=True)
                old = open_disk(source, write=False)
                old_parts = inspect_disk(old)[0]
                if data_state(old, old_parts, seed) != 'ours':
                    raise Refused(f'What is saved on {source} does not belong to the first-install volume in this bundle. Nothing was changed.')
                end += store_sectors(seed[0]) + 2048
                other = disk_info(source)
                say(f'Copied from (only read): {source}  "{other.get("MediaName", "?")}"  {int(other.get("TotalSize") or 0) / 1e9:.1f} GB')
            confirm(name, info, end * SECTOR, args.yes)
            run('diskutil', 'unmountDisk', 'force', f'/dev/{name}', check=False, capture=True)
            fd = open_disk(name, write=True)
            try:
                say('Writing the partition table')
                starts = write_gpt(fd, total // SECTOR)
                say('Writing the root windows (several minutes)')
                write_root(fd, starts[2][0] * SECTOR, placed, header, total)
                log_id = prepare_logs(fd, starts, True)[0]
                write_firmware(fd, starts, bundle, manifest)
                write_note(fd, starts, manifest)
                if args.move:
                    say(f'Copying what is saved on {source}')
                    place = plan_data(fd, starts, seed[0])
                    add_data_partition(fd, *place)
                    copy_data(old, old_parts[5][0], fd, place[0], seed[0])
                    sensors = read_at(old, old_parts[4][0] * SECTOR + SENSORS_OFFSET, MIB)
                    write_at(fd, starts[4][0] * SECTOR + SENSORS_OFFSET, sensors)
                    os.fsync(fd)
                    starts = inspect_disk(fd)[0]
                    os.close(old)
                    run('diskutil', 'eject', f'/dev/{source}', check=False, capture=True)
            finally:
                os.close(fd)   # the last close of the writable whole-disk node makes macOS read the new table
            format_esp(name)
            storage_args = storage_arguments(starts, total, log_id, bool(manifest.get('boot_logs')))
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
        if source:
            say(f'Data: everything saved on {source} is on {name} too, on partition 5. {source} is as it was. Start with one of the two attached, not both.')
        say('The disk is ejected and can be moved to the Surface.')
    except Refused as error:
        say(f'STOPPED: {error}')
        sys.exit(1)


if __name__ == '__main__':
    main()
