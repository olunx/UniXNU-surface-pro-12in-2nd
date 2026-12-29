#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fetch the wireless card's firmware (WCN7850: Wi-Fi and Bluetooth) from linux-firmware, each file pinned by size and SHA-256, and pack it
into the image tools/make-surface-usb-disk.py writes behind the boot logs on partition 4. The kernel reads it from there
(package/yoga-usb/SurfaceFirmware.cpp). The files are redistributable (linux-firmware WHENCE, LICENSE.qcom and the ath12k notice); they are
not committed to this repository. Files that are in --cache already and match are not fetched again.

    fetch-wireless-fw.py OUTPUT.img [--cache DIRECTORY] [--local DIRECTORY]

--local: the owner's own export of this machine's Windows drivers. The audio processor only takes firmware that Microsoft has signed for this machine, and
that is nowhere to be downloaded from; its two files are taken from there if they are there. They are not redistributable: an image with them, and the
bundle it goes into, stay with the owner. Since 2026-12-29 the video unit's firmware (qcvss8480.mbn, kern.surface_video) is taken from there as well, and so are
the settings of the motion and the light sensor (surfacepro_snscfgcrd8480), which the audio processor asks this side for (package/yoga-usb/SurfaceSensorFiles.h).

Since round 82 board data for the Wi-Fi card (its antennas, power tables and calibration layout) is taken from there too, when the export
has it (round 83: not the package's default file, which linux-firmware's firmware does not survive, but the one named at BOARD_FILE): linux-firmware has none for this machine (subsystem 1414:00ac), and with Qualcomm's reference module's the card joined a network
and not one of its data frames was acknowledged (boot 59 of 2026-12-23). The reference module's stays in the image as board-ref.bin
(the switch wifi-ref takes it: surface-wifi-ref=1, or wifi-ref in the list surface-on).
"""
import argparse
import hashlib
import importlib.util
import os
import re
from pathlib import Path
import struct
import zlib

spec = importlib.util.spec_from_file_location('gpu_fw', Path(__file__).resolve().parent / 'fetch-yoga-gpu-fw.py')
gpu = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gpu)                       # its COMMIT, mirrors and retry

BLOCK = 4096
FILES = (
    ('ath12k/WCN7850/hw2.0/amss.bin', 6090816, '43aadfd3df887f27de74020273aee484bac6a31dd53068f91baf2a9b094d6a68'),
    ('ath12k/WCN7850/hw2.0/m3.bin', 299660, '0e72f44df7defc269fe92dcea25d4d409046c04b77d41c510c52879b3dfc1055'),
    ('ath12k/WCN7850/hw2.0/board-2.bin', 2253964, '1abee7132dbccb523cca44a8de4e8968aa7bf5a5fcc032c338f687f94ea5bf4e'),
    ('qca/hmtbtfw20.tlv', 270120, 'f1c00f4640a5c4e5dc36a2574d3d1d0afcfd1ab58a84f217dce4b1bb73cba981'),
    ('qca/hmtnv20.bin', 9508, 'c26b340bbc8b617304610c774627ac4879194705eea7a7c7b13e3593903befd9'),
    ('qca/hmtnv20.b10f', 9556, 'f8d027c5f0ea54456d23b903c55e1a87b06df97ff26b83e3fd02ac6b265b5264'),
    ('qca/hmtnv20.b112', 9556, 'f8d027c5f0ea54456d23b903c55e1a87b06df97ff26b83e3fd02ac6b265b5264'),
)


def general_board_data(archive):
    """board.bin, which ath12k takes when board-2.bin has no entry for the machine (it has none for subsystem 1414:00ac): that file's entry for Qualcomm's own
    reference module (17cb:3378, board 255). Its antenna and power tables are not this Surface's."""
    wanted = b'bus=pci,vendor=17cb,device=1107,subsystem-vendor=17cb,subsystem-device=3378,qmi-chip-id=2,qmi-board-id=255'

    def records(data, at=0):
        while at + 8 <= len(data):
            kind, size = struct.unpack_from('<II', data, at)
            yield kind, data[at + 8:at + 8 + size]
            at += 8 + (size + 3 & ~3)

    for kind, entry in records(archive, 20):
        parts = list(records(entry)) if kind == 0 else []
        if any(k == 0 and value.rstrip(b'\0') == wanted for k, value in parts):
            return next(value for k, value in parts if k == 1)
    raise SystemExit('board-2.bin: no entry for the reference module')


def text_of(inf):
    raw = inf.read_bytes()
    return raw.decode('utf-16' if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else 'latin-1', 'replace')


# Round 83. Boot 62 (2026-12-24): bdwlan.elf, the package's default file, was given to the card and linux-firmware's firmware went down
# 177 ms into its download ("ignore reset dev flags", then the download timed out): that file belongs with the Windows package's own
# firmware. The package (qcwlanhmt8480) names no Surface; its files for this chip generation are bdwlan_wcn785x_2p0_<module>[_<maker>].elf,
# the kind linux-firmware's board-2.bin entries are made from. The one tried is the plain NCM825 module's; SURFACE_WIFI_BOARD=<file name>
# in the environment of the build names another.
BOARD_FILE = 'bdwlan_wcn785x_2p0_ncm825.elf'


def surface_board_data(drivers, reference=None, wanted=None):
    """Board data for the Wi-Fi card (PCI 17CB:1107) from the owner's exported Windows driver packages: the file named `wanted`, or
    BOARD_FILE, from the newest package whose INF names the card (one that names this machine's subsystem, 00AC1414, first).
    None when there is none, when it is not board data, or when it is byte for byte the reference already in use; what was found is said."""
    name = (wanted or BOARD_FILE).lower()
    best, seen = None, []
    for folder in sorted(p for p in drivers.iterdir() if p.is_dir()) if drivers and drivers.is_dir() else ():
        infs = [(f, text_of(f)) for f in folder.iterdir() if f.is_file() and f.suffix.lower() == '.inf']
        infs = [(f, t) for f, t in infs if re.search(r'VEN_17CB&DEV_1107', t, re.I)]
        if not infs:
            continue
        data = [f for f in folder.iterdir() if f.is_file() and f.name.lower().startswith('bdwlan')]
        seen.append((folder.name, sorted(f.name for f in data)))
        chosen = next((f for f in data if f.name.lower() == name), None)
        if not chosen:
            continue
        for _, text in infs:
            dated = re.search(r'(?mi)^\s*DriverVer\s*=\s*(\d+)/(\d+)/(\d+)', text)
            key = (bool(re.search(r'SUBSYS_00AC1414', text, re.I)), (int(dated[3]), int(dated[1]), int(dated[2])) if dated else (0, 0, 0))
            if best is None or key > best[0]:
                best = key, chosen, folder.name
    if not best:
        for folder, files in seen:
            print(f'Wi-Fi board data: {folder} names the card and holds {len(files)} bdwlan files, none called {name}. Tell Claude this line.')
        return None
    data = best[1].read_bytes()
    if data[:4] != b'\x7fELF' or not 16384 <= len(data) <= 1 << 20:
        print(f'Wi-Fi board data: {best[2]}/{best[1].name} is not board data as expected ({len(data)} bytes): left alone. Tell Claude this line.')
        return None
    if reference is not None and data == reference:
        print(f'Wi-Fi board data: {best[1].name} is byte for byte the reference already in use ({len(data)} bytes): nothing new to try. Tell Claude this line.')
        return None
    print('Wi-Fi board data: {}, {} bytes ({}) from {} (driver of {}-{:02}-{:02}), for the entry under test; the reference stays for the others. '
          'From the owner\'s own drivers: this image and the bundle with it are not for passing on'.format(
              best[1].name, len(data), 'the reference has %d' % len(reference) if reference is not None else 'no reference to compare', best[2], *best[0][1]))
    return data


def audio_firmware(drivers):
    """adsp.mbn and adsp_dtb.elf of the newest driver package for this machine's audio processor (ACPI QCOM0F1B, subsystem MSHW0827), or nothing."""
    newest = None
    for folder in sorted(drivers.glob('surfacepro_ext_adsp8480.inf*')) if drivers and drivers.is_dir() else ():
        code, tree, inf = folder / 'qcadsp8480.mbn', folder / 'adsp_dtbs.elf', folder / 'surfacepro_ext_adsp8480.inf'
        if not (code.is_file() and tree.is_file() and inf.is_file()):
            continue
        raw = inf.read_bytes()
        text = raw.decode('utf-16' if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else 'latin-1')
        dated = re.search(r'(?mi)^\s*DriverVer\s*=\s*(\d+)/(\d+)/(\d+)', text)
        if not dated or not re.search(r'DEV_0F1B&SUBSYS_MSHW0827', text, re.I):
            continue
        date = (int(dated[3]), int(dated[1]), int(dated[2]))
        if newest is None or date > newest[0]:
            newest = date, code, tree
    if not newest:
        return []
    found = []
    # Loaded where they were made for, and nowhere else (Linux's glymur.dtsi: adspslpi, q6-adsp-dtb).
    for name, path, base, room in (('adsp.mbn', newest[1], 0x89e00000, 0x3a00000), ('adsp_dtb.elf', newest[2], 0x8d800000, 0x80000)):
        data = path.read_bytes()
        if data[:5] != b'\x7fELF\x01':
            raise SystemExit(f'{path}: not a 32-bit ELF image')
        at, count = struct.unpack_from('<I', data, 28)[0], struct.unpack_from('<H', data, 44)[0]
        parts = [struct.unpack_from('<8I', data, at + 32 * i) for i in range(count)]
        loaded = [(p[3], p[3] + p[5]) for p in parts if p[0] == 1 and p[6] >> 24 & 7 != 2 and p[5]]
        if not loaded or min(low for low, _ in loaded) != base or max(high for _, high in loaded) > base + room:
            raise SystemExit(f'{path}: made for other memory than this machine has for it')
        found.append((name, data))
    print('audio processor: firmware of {}-{:02}-{:02}, from the owner\'s own drivers: this image and the bundle with it are not for passing on'.format(*newest[0]))
    return found


def video_firmware(drivers):
    """vss.mbn: qcvss8480.mbn, the video unit's firmware, of the newest graphics driver among the owner's own that has it, or nothing. The secure world
    starts only what Microsoft or Qualcomm has signed; package/video/README.md says what is known about the versions."""
    newest = None
    for folder in sorted(drivers.glob('qcdx8480.inf*')) if drivers and drivers.is_dir() else ():
        code, inf = folder / 'qcvss8480.mbn', folder / 'qcdx8480.inf'
        if not (code.is_file() and inf.is_file()):
            continue
        raw = inf.read_bytes()
        text = raw.decode('utf-16' if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else 'latin-1')
        dated = re.search(r'(?mi)^\s*DriverVer\s*=\s*(\d+)/(\d+)/(\d+)', text)
        date = (int(dated[3]), int(dated[1]), int(dated[2])) if dated else (0, 0, 0)
        if newest is None or date > newest[0]:
            newest = date, code
    if not newest:
        return []
    data = newest[1].read_bytes()
    if data[:5] != b'\x7fELF\x01':
        raise SystemExit(f'{newest[1]}: not a 32-bit ELF image')
    at, count = struct.unpack_from('<I', data, 28)[0], struct.unpack_from('<H', data, 44)[0]
    loaded = [(p[3], p[3] + p[5], p[6]) for p in (struct.unpack_from('<8I', data, at + 32 * i) for i in range(count)) if p[0] == 1 and p[6] >> 24 & 7 != 2 and p[5]]
    # It goes anywhere (bit 27 of a part's flags), into the 12 MiB kept for it at 0x92900000 (glymur.dtsi video_mem).
    if not loaded or max(high for _, high, _ in loaded) - min(low for low, _, _ in loaded) > 0xc00000 or not any(flags >> 27 & 1 for _, _, flags in loaded):
        raise SystemExit(f'{newest[1]}: does not go into the memory this machine has for it')
    version = re.search(rb'QC_IMAGE_VERSION_STRING=([\x21-\x7e]+)', data)
    print('video unit: firmware {} of {}-{:02}-{:02}, from the owner\'s own drivers: this image and the bundle with it are not for passing on'.format(
        version[1].decode() if version else 'without a version', *newest[0]))
    return [('vss.mbn', data)]


def sensor_sum(data):
    """SurfaceSensorFiles.h, Store::sum."""
    value = 2166136261
    for byte in data:
        value = (value ^ byte) * 16777619 & 0xffffffff
    return value


def sensor_settings(drivers):
    """sensors.pak: the settings of this machine's sensors, of the newest driver package for them among the owner's own (ACPI sensors of subsystem
    MSHW0828), under the names the audio processor asks for (the package's INF names them), or nothing. The number of the chip and its version
    are left out: those in the package are another chip's, and the kernel puts in the running one's. The package's text files end their lines the
    Windows way. The sensor part reads its settings' list and the platform's names with C's fgets and takes the carriage return for a part of the
    path: on this machine it asked for one file with it and then for nothing more (build 8d4626a). Omarchy's packages for the Surface Laptop 8
    take it out of these files, and so does this; the settings themselves (.json) stay as they are."""
    newest = None
    for folder in sorted(drivers.glob('surfacepro_snscfgcrd8480.inf*')) if drivers and drivers.is_dir() else ():
        inf = next((f for f in folder.iterdir() if f.name.lower() == 'surfacepro_snscfgcrd8480.inf'), None)
        text = text_of(inf) if inf else ''
        dated = re.search(r'(?mi)^\s*DriverVer\s*=\s*(\d+)/(\d+)/(\d+)', text)
        if not dated or not re.search(r'SUBSYS_MSHW0828', text, re.I) or not (folder / 'json.lst').is_file() or not (folder / 'sns_reg_config').is_file():
            continue
        date = (int(dated[3]), int(dated[1]), int(dated[2]))
        if newest is None or date > newest[0]:
            newest = date, folder
    if not newest:
        return []
    packed = []
    for path in sorted(p for p in newest[1].iterdir() if p.is_file()):
        name = path.name
        if name == 'sns_reg_config':
            places = ['vendor/etc/sensors/']
        elif name in ('hw_platform', 'platform_subtype', 'platform_subtype_id', 'platform_version'):
            places = ['sys/devices/soc0/']
        elif name.lower().endswith(('.json', '.lst', '.bin')):
            places = ['vendor/etc/sensors/config/']
        elif name.lower().endswith('.pb'):
            places = ['vendor/etc/sensors/config/', 'rfs/msm/adsp/readonly/']
        else:
            continue                                        # soc_id and revision, the INF and its catalogue
        data = path.read_bytes()
        if not name.lower().endswith(('.json', '.lst', '.bin', '.pb')):
            data = data.replace(b'\r', b'').rstrip(b'\n') + b'\n'
        packed += [(place + name, data) for place in places]
    listed = [line.strip() for line in (newest[1] / 'json.lst').read_text('latin-1').splitlines()]
    have = {name.rsplit('/', 1)[1].lower() for name, _ in packed}
    lacking = [name for name in listed if name and not name.startswith('#') and name.lower() not in have]
    body = b''
    for name, data in packed:
        if len(name) > 119 or len(data) > 1 << 20:
            raise SystemExit(f'{newest[1]}: {name}: {len(data)} bytes, more than the kernel takes')
        entry = struct.pack('<II', len(name), len(data)) + name.encode() + data
        body += entry + bytes(-len(entry) % 4)
    print('sensors: settings of {}-{:02}-{:02}, {} files, {} bytes{}; from the owner\'s own drivers: this image and the bundle with it are not for passing on'.format(
        *newest[0], len(packed), len(body), f' (named and not there: {", ".join(lacking)})' if lacking else ''))
    return [('sensors.pak', struct.pack('<8sIIIIQ', b'SURFSNS1', 0, len(packed), len(body), sensor_sum(body), 0) + body)]


def pack(files):
    """Block 0: SURFFW01, count, total blocks, CRC-32 of the entries; then per file name[48], first block, bytes, CRC-32. Files follow on blocks."""
    entries, bodies, block = b'', b'', 1
    for name, data in files:
        if len(name.encode()) > 47:
            raise SystemExit(f'{name}: name too long')
        entries += struct.pack('<48sIII', name.encode(), block, len(data), zlib.crc32(data))
        padded = data + bytes(-len(data) % BLOCK)
        bodies += padded
        block += len(padded) // BLOCK
    head = struct.pack('<8sIII', b'SURFFW01', len(files), block, zlib.crc32(entries)) + entries
    if len(head) > BLOCK:
        raise SystemExit('too many files')
    return head + bytes(BLOCK - len(head)) + bodies


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('output', type=Path)
    parser.add_argument('--cache', type=Path)
    parser.add_argument('--local', type=Path)
    args = parser.parse_args()
    files = []
    for path, size, digest in FILES:
        name = path.rsplit('/', 1)[1]
        kept = args.cache / name if args.cache else None
        data = kept.read_bytes() if kept and kept.is_file() else b''
        if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
            data = gpu.download(path)
            if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
                raise SystemExit(f'{path}: {len(data)} bytes, not the pinned file')
            if kept:
                args.cache.mkdir(parents=True, exist_ok=True)
                kept.write_bytes(data)
        files.append((name, data))
        if name == 'board-2.bin':
            files.append(('board.bin', general_board_data(data)))
    audio = audio_firmware(args.local)
    if not audio:
        print('audio processor: no firmware found (--local): the entry for it will only look')
    video = video_firmware(args.local)
    if not video:
        print('video unit: no firmware found (--local): kern.surface_video goes to 2')
    sensors = sensor_settings(args.local)
    if not sensors:
        print('sensors: no settings found (--local): no automatic brightness, no turning with the tablet')
    # Round 85: only when a file is named. Both files tried from the owner's drivers (the package's default in boot 62, the NCM825 module's
    # in boot 66) ended the card's firmware 170 ms into taking them; they belong to another firmware than linux-firmware's.
    wanted = os.environ.get('SURFACE_WIFI_BOARD')
    own = surface_board_data(args.local, dict(files).get('board.bin'), wanted) if wanted else None
    if not wanted:
        print('Wi-Fi board data: the reference in every entry (SURFACE_WIFI_BOARD=<file name> tries one of the owner\'s drivers\' files in the entry under test)')
    if own:                                             # the card is given board.bin; the reference module's stays beside it
        files = [(('board-ref.bin', data) if name == 'board.bin' else (name, data)) for name, data in files] + [('board.bin', own)]
    else:
        print('Wi-Fi board data: nothing new from the owner\'s drivers (--local): Qualcomm\'s reference module\'s is used in every entry')
    image = pack([*files, *audio, *video, *sensors])
    args.output.write_bytes(image)
    if len(image) > 64 << 20:
        raise SystemExit('the image is larger than its place on the disk')
    print(f'{args.output}: {len(files) + len(audio) + len(video) + len(sensors)} files, {len(image)} bytes')


if __name__ == '__main__':
    main()
