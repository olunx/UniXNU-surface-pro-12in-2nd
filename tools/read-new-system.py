#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read from a macOS restore image what this port has to know about it before it can be built for (run on the owner's Mac).

    read-new-system.py --ipsw UniversalMac_27.3.1_26C91_Restore.ipsw --work ~/surface-macos-build --out ~/surface-macos-build/logs/system-26C91

It reads only the image and the framework's checkout, writes to OUT and to the framework's cache for this system
(UniXNU/out/ipsw/<build>, where the build looks later, about 32 GB), attaches the unpacked system image read-only for one file, and
touches no disk. OUT gets:

    pins.json        checksums of the trust caches, the kernel collection and the three system images, and the images' APFS volume numbers
    tables/*.json    where the kernel collection has what this port's drivers bind to: the tables UniXNU-sheng has for the collection of
                     26C5035r (display, encryption unit, Ethernet, input) and the framework's one (GPU), carried over to this one
    bluetoothd       the system's Bluetooth service, for the changed copy tools/build-bluetooth-service.py makes. It is Apple's: it stays
                     on this Mac and goes into no repository

How a table is carried over. A kernel collection of this machine type keeps its symbols, so an address of the old one has a name and an
extension it belongs to, and the new address is where the new collection has that name in that extension. Nothing is guessed: a name that is
missing or stands for two places, a class whose table of methods has another length, or one method declared otherwise (its pointer's
authentication number differs) ends the run. Where a table holds the first instructions of a small function (as proof that a field did
not move), the new collection must have the same bytes there. The kernel's code is not taken apart for any of it.
"""
import argparse
import hashlib
import importlib.util
import json
import mmap
import shutil
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

OLD = '26C5035r'
SHENG_TABLES = ('legacy-display', 'software-aes', 'net-ether', 'hid-device')
IMAGES = (('os', 'OS'), ('systemos', 'Cryptex1,SystemOS'), ('app', 'Cryptex1,AppOS'))
TRUST = ('StaticTrustCache', 'Cryptex1,SystemTrustCache', 'Cryptex1,AppTrustCache')
IDENTITY = {'product': 'Mac17,11', 'device_class': 'k114cap', 'chip_id': 24656, 'board_id': 4}


class Stop(Exception):
    pass


def digest(path):
    result = hashlib.sha256()
    with open(path, 'rb') as stream:
        while block := stream.read(8 << 20):
            result.update(block)
    return result.hexdigest()


class Collection:
    """A kernel collection: names by extension, and its pointers with their authentication numbers."""

    def __init__(self, data, image_class):
        self.sha256 = hashlib.sha256(data).hexdigest()
        whole = image_class(data)
        self.pointers = whole.fixups()
        self.places, self.names, self.parts = {}, {}, {}
        for part, (_, at) in whole.entries.items():
            image = self.parts[part] = image_class(data, at)
            table = self.places[part] = {}
            for address, names in image.symbols().items():
                for name in names:
                    table.setdefault(name, set()).add(address)
                    self.names.setdefault(address, []).append((part, name))
        self.symbol_at = frozenset(self.names)

    def code(self, address, length):
        for image in self.parts.values():
            try:
                return image.read(address, length)
            except ValueError:
                continue
        raise Stop(f'{address:#x} is in no part of the collection')

    def text(self, part):
        for segment in self.parts[part].segments:
            if segment['name'] == '__TEXT_EXEC':
                return segment['va'], segment['va'] + segment['size']
        raise Stop(f'{part} has no code')


class Move:
    def __init__(self, old, new):
        self.old, self.new, self.done = old, new, 0

    def address(self, text):
        """Where the new collection has what the old one has at this address. Offsets behind a name are kept only for a class's
        table of methods, whose name is 16 bytes in front of its first entry."""
        at = int(text, 16)
        named, behind = self.old.names.get(at), 0
        if not named:
            named, behind = [n for n in self.old.names.get(at - 16, []) if n[1].startswith('__ZTV')], 16
        found = set()
        for part, name in named:
            there = self.new.places.get(part, {}).get(name, set())
            if len(there) == 1 and len(self.old.places[part][name]) == 1:
                found |= there
        if len(found) != 1:
            raise Stop(f'{text} ({", ".join(sorted({n for _, n in named})) or "without a name"}): {len(found)} places in the new collection')
        self.done += 1
        return hex(found.pop() + behind)

    def methods(self, table, slots):
        """A class's table of methods. The number a slot of the old table has is kept as the old table has it (sheng's for a slot the family
        leaves empty is the caller's, not the collection's): what must agree is what the two collections themselves have."""
        first_old, first_new = int(table, 16), int(self.address(table), 16)
        if first_old in self.old.symbol_at and first_old not in self.old.pointers:
            first_old, first_new = first_old + 16, first_new + 16
        moved = []
        for index, (target, number) in enumerate(slots):
            was, now = self.old.pointers.get(first_old + 8 * index), self.new.pointers.get(first_new + 8 * index)
            if not was or not now or not was[1] or not now[1]:
                raise Stop(f'method {index} of {table}: no signed pointer')
            if was[0] != int(target, 16):
                raise Stop(f'method {index} of {table}: the old table does not fit the old collection')
            if was[2:] != now[2:]:
                raise Stop(f'method {index} of {table} is declared otherwise in the new collection')
            moved.append([hex(now[0]), number])
        behind = first_new + 8 * len(slots)
        after = self.new.pointers.get(behind)
        if after and after[1] and behind not in self.new.symbol_at:
            was = self.old.pointers.get(first_old + 8 * len(slots))
            if not (was and was[1]):
                raise Stop(f'{table}: the class has more methods in the new collection')
        self.done += len(slots)
        return moved

    def table(self, source, build):
        """One of sheng's tables. Every field is known here: a new one ends the run and is looked at first."""
        out = {}
        for key, value in source.items():
            if key == 'kernelcache_sha256':
                if value != self.old.sha256:
                    raise Stop('the table is not of the old collection')
                value = self.new.sha256
            elif key == 'build':
                value = build
            elif key in ('vtable', 'interface_vtable', 'pure_target'):
                value = self.address(value)
            elif key in ('slots', 'interface_slots'):
                value = self.methods(source['vtable' if key == 'slots' else 'interface_vtable'], value)
            elif key == 'bindings':
                value = {name: self.address(at) for name, at in value.items()}
            elif key == 'checks':
                moved = []
                for at, code in value:
                    there = self.address(at)
                    if self.new.code(int(there, 16), len(code) // 2).hex() != code:
                        raise Stop(f'the function at {at} has other code in the new collection')
                    moved.append([there, code])
                value = moved
            elif key in ('family_text', 'kernel_text'):
                parts = [p for p in self.old.parts if [hex(a) for a in self.old.text_or_none(p)] == value]
                if len(parts) != 1:
                    raise Stop(f'{key}: {len(parts)} parts of the old collection have this range')
                value = [hex(a) for a in self.new.text(parts[0])]
            elif key not in ('collection_slide', 'instance_size', 'interface_instance_size', 'base_slots', 'methods', 'leaves', 'prototypes', 'display', 'request',
                             'notify', 'names', 'caller_diversity', 'abi'):
                raise Stop(f'the table has a field this tool does not know: {key}')
            out[key] = value
        return out

    def accelerator(self, source, build):
        out = dict(source, kernelcache_sha256=self.new.sha256, metaclass=self.address(source['metaclass']),
                   nondeleting_destructor=self.address(source['nondeleting_destructor']),
                   protected_compatible_constructor_aliases=[self.address(a) for a in source['protected_compatible_constructor_aliases']])
        part = 'com.apple.iokit.IOGraphicsFamily'
        first = [next(iter(c.places[part]['__ZTV13IOAccelerator'])) + 16 for c in (self.old, self.new)]
        for index in range(source['virtual_entries']):
            was, now = (c.pointers.get(at + 8 * index) for c, at in zip((self.old, self.new), first))
            if not was or not now or was[1:] != now[1:]:
                raise Stop(f'method {index} of IOAccelerator is declared otherwise in the new collection')
        out['evidence'] = (f'{build}: carried over from the table of {OLD} by name (tools/read-new-system.py of the Surface Pro 12-inch port): vtable '
                           f'{first[1] - 16:#x}, {source["virtual_entries"]} entries with the same authentication numbers as in {self.old.sha256[:16]}.')
        return out

    def sizes(self, source, names):
        """The size of each class, from the constant its metaclass's constructor passes: the same instruction bytes in both."""
        for part, cls, key in names:
            symbol = f'__ZN{len(cls)}{cls}9MetaClassC2Ev'
            sizes = []
            for collection in (self.old, self.new):
                place = collection.places[part].get(symbol, set())
                if len(place) != 1:
                    raise Stop(f'{cls}: no constructor by name')
                code = collection.code(next(iter(place)), 128)
                words = [int.from_bytes(code[i:i + 4], 'little') for i in range(0, len(code), 4)]
                sizes.append(next((w >> 5 & 0xffff for w in words if w & 0xffe0001f == 0x52800003), None))
            if sizes[0] is None or sizes[0] != sizes[1] or sizes[0] != int(source[key], 16):
                raise Stop(f'{cls}: size {sizes} against {source[key]}')


def text_or_none(self, part):
    try:
        return self.text(part)
    except Stop:
        return ()


Collection.text_or_none = text_or_none
CLASSES = {'legacy-display': [('com.apple.iokit.IOMobileGraphicsFamily', 'IOMobileFramebufferLegacy', 'instance_size')],
           'software-aes': [('com.apple.iokit.IOCryptoAcceleratorFamily', 'IOAESAccelerator', 'instance_size')],
           'net-ether': [('com.apple.iokit.IONetworkingFamily', 'IOEthernetController', 'instance_size'),
                         ('com.apple.iokit.IONetworkingFamily', 'IOEthernetInterface', 'interface_instance_size')],
           'hid-device': [('com.apple.iokit.IOHIDFamily', 'IOHIDDevice', 'instance_size')]}


def carry(old, new, sheng, framework, build, out):
    """All five tables. sheng: the directory of its scripts; framework: the framework's."""
    out.mkdir(parents=True, exist_ok=True)
    counts = {}
    for name in SHENG_TABLES:
        source = json.loads((sheng / f'{name}-{OLD}.json').read_text())
        move = Move(old, new)
        move.sizes(source, CLASSES[name])
        table = move.table(source, build)
        (out / f'{name}-{build}.json').write_text(json.dumps(table, indent=1) + '\n')
        counts[name] = move.done
    move = Move(old, new)
    table = move.accelerator(json.loads((framework / f'scripts/data/ioaccelerator-base-abi-{OLD}.json').read_text()), build)
    (out / f'ioaccelerator-base-abi-{build}.json').write_text(json.dumps(table, indent=2) + '\n')
    counts['ioaccelerator-base-abi'] = move.done
    table = sites(old, new, json.loads((framework / f'kits/XnuPrelink/fixtures/fileset-{OLD}-symbols.json').read_text()), build)
    (out / f'fileset-{build}-symbols.json').write_text(json.dumps(table, indent=1) + '\n')
    counts['reviewed pointers'] = len(table['sites'])
    return counts


def sites(old, new, source, build):
    """The prelink step's reviewed pointers (XnuPrelink fixtures/fileset-<build>-symbols.json): single pointers of an extension that names
    alone do not pair, or pair with the wrong object. A pointer has no name of its own, so it is found by what it points to: the same
    extension's one pointer to the same place (a kernel name and the bytes behind it)."""
    if source['inputs']['kernelcache_sha256'] != old.sha256:
        raise Stop('the reviewed pointers are of another collection')
    kernel = source['inputs']['entry']

    def owner(collection, address):
        return [part for part, image in collection.parts.items() if part != kernel
                and any(s['size'] and s['name'] != '__LINKEDIT' and s['va'] <= address < s['va'] + s['size'] for s in image.segments)]

    def place(collection, address, name):
        """The section an address is in."""
        section = collection.parts[name].section(address)
        return section['segment'], section['name']

    result = json.loads(json.dumps(source))
    result['inputs']['kernelcache_sha256'] = new.sha256
    for entry in result['sites']:
        at = int(entry['site'], 16)
        target, (part,) = old.pointers[at][0], owner(old, at)
        starts = [(a, n) for a in range(target, target - 8, -1) for p, n in old.names.get(a, ()) if p == kernel]
        if not starts:
            raise Stop(f'{entry["site"]} points to {target:#x}, at or behind no name of the kernel')
        start, name = starts[0]
        there = new.places[kernel].get(name, set())
        if len(there) != 1:
            raise Stop(f'{name}: {len(there)} places in the new collection')
        wanted = there.pop() + target - start
        was = [a for a, p in old.pointers.items() if p[0] == target and owner(old, a) == [part]]
        now = [a for a, p in new.pointers.items() if p[0] == wanted and owner(new, a) == [part]]
        if was != [at] or len(now) != 1 or place(old, at, part) != place(new, now[0], part):
            raise Stop(f'{part}: {len(was)} pointers to {name}+{target - start} in the old collection, {len(now)} in the new one')
        entry['site'] = f'{now[0]:#x}'
        entry['evidence'] = (f'{build}: carried over from {OLD} (site {at:#x}) by tools/read-new-system.py of the Surface Pro 12-inch port: the only '
                             f'pointer of {part} to {name}+{target - start}, in the same section. What was reviewed for {OLD}: ' + entry['evidence'])
    return result


def volume_numbers(path):
    """The APFS volume numbers (UUIDs) in a plain image: every block with a volume superblock (object type 0xd, magic APSB)."""
    found = set()
    with open(path, 'rb') as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        at = data.find(b'APSB')
        while at >= 0:
            if at % 4096 == 32 and int.from_bytes(data[at - 8:at - 6], 'little') == 0x0d:
                found.add(str(uuid.UUID(bytes=bytes(data[at - 32 + 0xf0:at - 32 + 0x100]))).upper())
            at = data.find(b'APSB', at + 4)
    return sorted(found)


class Context:
    """What the framework's image reader asks of its caller."""

    def __init__(self, ipsw, root, version, build):
        self.ipsw, self.out_root = str(ipsw), root / 'out'
        self.board = {'ipsw': dict(IDENTITY, version=version, build=build)}

    def option_text(self, *_):
        return self.ipsw


def read_image(ipsw, work, out):
    framework = work / 'UniXNU'
    sys.path[:0] = [str(framework / 'scripts'), str(framework / 'kits/XnuPrelink')]
    from kc_image import Image
    from unixnu import ipsw as reader
    import plistlib
    import zipfile
    with zipfile.ZipFile(ipsw) as archive:
        manifest = plistlib.loads(archive.read('BuildManifest.plist'))
    version, build = manifest['ProductVersion'], manifest['ProductBuildVersion']
    print(f'{ipsw.name}: macOS {version} ({build})')
    context = Context(ipsw, framework, version, build)
    source = reader.Ipsw(context)
    pins = {'version': version, 'build': build, 'trust': {}, 'members': {}}

    # The kernel collections, and the tables: the quick part, and the one that may end the run.
    old_path = framework / f'out/ipsw/{OLD}/kernelcache.decompressed'
    if not old_path.is_file():
        raise Stop(f'{old_path} is missing: the present system has to have been built on this Mac once')
    new_path = reader.kernelcache(context, source)
    new_path = Path(new_path) if new_path else source.cache / 'kernelcache.decompressed'
    pins['kernelcache_sha256'] = digest(new_path)
    print('kernel collections: reading both')
    old, new = Collection(old_path.read_bytes(), Image), Collection(new_path.read_bytes(), Image)
    print('tables carried over:', carry(old, new, work / 'display-reference/scripts', framework, build, out / 'tables'))
    # The input service's class (abi/README.md, hid-event) is read from the new collection itself: there is no older table of it.
    spec = importlib.util.spec_from_file_location('hid_event_table', Path(__file__).resolve().with_name('hid-event-table.py'))
    hid_event = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(hid_event)
    print('table made:', hid_event.write(new_path.read_bytes(), Image, build, out / 'tables'))
    amfi = 'com.apple.driver.AppleMobileFileIntegrity'
    entry = new.places[amfi].get('__amfi_register_mac_policy', set()) | new.places[amfi].get('_amfi_register_mac_policy', set())
    pins['early_security_init'] = [f'{amfi}={a:#x}' for a in sorted(entry)]

    paths = []
    for component in TRUST:
        path = source.extract(component)
        pins['trust'][component] = digest(path)
        paths.append(path)
    with tempfile.TemporaryDirectory() as scratch:
        bundle = Path(scratch) / 'bundle'
        subprocess.run([sys.executable, framework / 'scripts/bundle-ipsw-trust.py', bundle, *paths], check=True)
        pins['trust_bundle_sha256'] = digest(bundle)

    (out / 'pins.json').write_text(json.dumps(pins, indent=2) + '\n')     # what is known so far, should the large part not end
    needed, free = sum(source.info(c)[1] * (2 if source.member(c).endswith('.aea') else 1) for _, c in IMAGES), shutil.disk_usage(framework).free
    if not (source.cache / 'images-read').is_file() and free < needed + (8 << 30):
        raise Stop(f'{needed / 1e9:.0f} GB are needed for the unpacked system images and some to spare; {free / 1e9:.0f} GB are free')
    for key, component in IMAGES:
        plain = source.disk_image(component)
        pins['members'][key] = Path(source.member(component)).name
        pins[f'{key}_image_sha256'] = digest(plain)
        numbers = volume_numbers(plain)
        pins[f'{key}_volume_uuid'] = numbers[0] if len(numbers) == 1 else numbers
        print(f'{component}: {pins[f"{key}_image_sha256"]} volume {numbers}')
        if key == 'os':
            system = plain
    (out / 'pins.json').write_text(json.dumps(pins, indent=2) + '\n')
    (source.cache / 'images-read').write_text('')

    # The Bluetooth service: one file of the system image, attached read-only (with the administrator's password if it does not work without).
    with tempfile.TemporaryDirectory() as mount:
        for admin in ([], ['sudo']):
            attached = subprocess.run([*admin, 'hdiutil', 'attach', '-readonly', '-nobrowse', '-mountpoint', mount, '-plist', system], stdout=subprocess.PIPE, stderr=subprocess.PIPE if not admin else None)
            if not attached.returncode:
                break
        if attached.returncode:
            print('the system image cannot be attached; the Bluetooth service is left out')
        else:
            try:
                shutil.copyfile(Path(mount) / 'usr/sbin/bluetoothd', out / 'bluetoothd')
                pins['bluetoothd_sha256'] = digest(out / 'bluetoothd')
            finally:
                subprocess.run([*admin, 'hdiutil', 'detach', mount], capture_output=True)
    (out / 'pins.json').write_text(json.dumps(pins, indent=2) + '\n')
    return pins


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--ipsw', type=Path, required=True)
    parser.add_argument('--work', type=Path, default=Path.home() / 'surface-macos-build')
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    if not args.ipsw.is_file():
        raise SystemExit(f'{args.ipsw}: no such file')
    args.out.mkdir(parents=True, exist_ok=True)
    try:
        pins = read_image(args.ipsw.resolve(), args.work.resolve(), args.out.resolve())
    except Stop as error:
        raise SystemExit(f'STOPPED: {error}')
    print(json.dumps(pins, indent=2))
    print(f'== Read. Everything is in {args.out}')


if __name__ == '__main__':
    main()
