#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Where a kernel collection has IOHIDFamily's IOHIDEventService: abi/<build>/hid-event-<build>.json.

    hid-event-table.py KERNELCACHE BUILD OUT_DIRECTORY [DIRECTORY_OF_kc_image.py]

The light sensor's service for macOS (package/yoga-usb/SurfaceLight.cpp) is a class of this port's own on top of that class, compiled
against Apple's public headers of the family, as the keyboard's is on top of IOHIDDevice (hid-device-<build>.json). The table has the
layout of that one: the class's table of methods with the pointers' authentication numbers, the few of the family's functions the
service calls by name, and the class's size. All of it comes from the collection's own names and pointers; the size is the one constant its metaclass's
constructor passes, read as tools/read-new-system.py reads the others. The collection's code is not taken apart.
"""
import hashlib
import json
import sys
from pathlib import Path

PART, KERNEL, CLASS = 'com.apple.iokit.IOHIDFamily', 'com.apple.kernel', 'IOHIDEventService'
NATIVE_LINK_ADDRESS = 0xfffffff007004000
EVENTS = ('__ZN10IOHIDEvent23ambientLightSensorEventEyjhdddj', '__ZN10IOHIDEvent23ambientLightSensorEventEyjjjjjj')     # with a colour, without


def table(data, image_class):
    whole = image_class(data)
    pointers = whole.fixups()
    part, kernel = (image_class(data, whole.entries[name][1]) for name in (PART, KERNEL))
    places = {}
    for address, names in part.symbols().items():
        for name in names:
            places.setdefault(name, set()).add(address)
    starts = {address for address in part.symbols()}

    def one(name, where=places):
        found = where.get(name, set())
        if len(found) != 1:
            raise SystemExit(f'{name}: {len(found)} places')
        return next(iter(found))

    vtable = one(f'__ZTV{len(CLASS)}{CLASS}')
    slots, at = [], vtable + 16
    while at not in starts or at == vtable + 16:
        entry = pointers.get(at)
        if not entry or not entry[1]:
            break
        if entry[2] or not entry[4]:
            raise SystemExit(f'method {len(slots)}: signed otherwise than a method')
        slots.append([hex(entry[0]), hex(entry[3])])
        at += 8
    in_kernel = {}
    for address, names in kernel.symbols().items():
        for name in names:
            in_kernel.setdefault(name, set()).add(address)
    base, count = one('__ZTV9IOService', in_kernel) + 16, 0
    kernels = {address for address in kernel.symbols()}
    while pointers.get(base + 8 * count, (0, 0))[1] and (base + 8 * count not in kernels or not count):
        count += 1
    code = part.read(one(f'__ZN{len(CLASS)}{CLASS}9MetaClassC2Ev'), 128)
    words = [int.from_bytes(code[i:i + 4], 'little') for i in range(0, len(code), 4)]
    size = next((w >> 5 & 0xffff for w in words if w & 0xffe0001f == 0x52800003), None)
    if not size or len(slots) <= count:
        raise SystemExit(f'the class: {size} bytes, {len(slots)} methods over {count}')
    own = (f'__ZTV{len(CLASS)}{CLASS}', f'__ZN{len(CLASS)}{CLASS}10gMetaClassE', f'__ZN{len(CLASS)}{CLASS}C2EPK11OSMetaClass', f'__ZN{len(CLASS)}{CLASS}D2Ev')
    bindings = {name: hex(one(name)) for name in own + EVENTS}
    return {'kernelcache_sha256': hashlib.sha256(data).hexdigest(), 'collection_slide': hex(NATIVE_LINK_ADDRESS - whole.base), 'vtable': hex(vtable + 16),
            'instance_size': hex(size), 'slots': slots, 'base_slots': count, 'pure_target': hex(one('___cxa_pure_virtual', in_kernel)), 'bindings': bindings}


def write(data, image_class, build, out):
    path = Path(out) / f'hid-event-{build}.json'
    path.write_text(json.dumps(table(data, image_class), indent=1) + '\n')
    return path


if __name__ == '__main__':
    if len(sys.argv) not in (4, 5):
        raise SystemExit(__doc__)
    if len(sys.argv) == 5:
        sys.path.insert(0, sys.argv[4])
    from kc_image import Image
    print(write(Path(sys.argv[1]).read_bytes(), Image, sys.argv[2], sys.argv[3]))
