#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The declarations SurfaceUsbApple.cpp compiles against: AppleUSBXHCI of one kernel collection, from abi/<build>/usb-xhci-<build>.json
(slot numbers, authentication numbers, names; no code of Apple's). The recipe is UniXNU-sheng's (scripts/build-gop-legacy-display-27.py,
the "Host mode" part, BSD-2-Clause-Patent), which UniXNU's QcomDwc3 component is built with; the table is that of
yzddmr6/onepluspad-2pro-macos for this same collection (the table's own "source" says which file).

    surface-usb-xhci-abi.py TABLE OUT.h          writes the header
    surface-usb-xhci-abi.py --check TABLE        every declaration signs as the table says; exits 1 with the first that does not

The class has opaque storage of the original's size, the IOService methods the original makes itself (so that a class on top reaches
them and not IOService's), and one virtual method per slot above IOService's, under a made-up name whose authentication number is the
slot's. A few of them have a second name this port's class uses (the table's "macros")."""
import json
import struct
import sys
from pathlib import Path

# The IOService methods the original makes itself, as the table names them, and how each is declared.
SERVICE = {
    '__ZN12AppleUSBXHCI4freeEv': 'void free() override;',
    '__ZN12AppleUSBXHCI4initEP12OSDictionary': 'bool init(OSDictionary *properties=nullptr) override;',
    '__ZN12AppleUSBXHCI5startEP9IOService': 'bool start(IOService *) override;',
    '__ZN22AppleUSBHostController10handleOpenEP9IOServicejPv': 'bool handleOpen(IOService *,IOOptionBits,void *) override;',
    '__ZN22AppleUSBHostController11handleCloseEP9IOServicej': 'void handleClose(IOService *,IOOptionBits) override;',
    '__ZN22AppleUSBHostController12didTerminateEP9IOServicejPb': 'bool didTerminate(IOService *,IOOptionBits,bool *) override;',
    '__ZN22AppleUSBHostController13setPowerStateEmP9IOService': 'IOReturn setPowerState(unsigned long,IOService *) override;',
    '__ZN22AppleUSBHostController13setPropertiesEP8OSObject': 'IOReturn setProperties(OSObject *) override;',
    '__ZN22AppleUSBHostController15registerServiceEj': 'void registerService(IOOptionBits options=0) override;',
    '__ZN22AppleUSBHostController18matchPropertyTableEP12OSDictionaryPi': 'bool matchPropertyTable(OSDictionary *,SInt32 *) override;',
    '__ZN22AppleUSBHostController18systemWillShutdownEj': 'void systemWillShutdown(IOOptionBits) override;',
    '__ZN22AppleUSBHostController21powerStateDidChangeToEmmP9IOService': 'IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;',
    '__ZN22AppleUSBHostController22powerStateWillChangeToEmmP9IOService': 'IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;',
    '__ZN22AppleUSBHostController27maxCapabilityForDomainStateEm': 'unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;',
    '__ZN22AppleUSBHostController31initialPowerStateForDomainStateEm': 'unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;',
    '__ZN22AppleUSBHostController4openEP9IOServicejPv': 'bool open(IOService *,IOOptionBits options=0,void *arg=nullptr) override;',
    '__ZN22AppleUSBHostController4stopEP9IOService': 'void stop(IOService *) override;',
    '__ZN22AppleUSBHostController5closeEP9IOServicej': 'void close(IOService *,IOOptionBits options=0) override;',
    '__ZN22AppleUSBHostController6PMstopEv': 'void PMstop() override;',
    '__ZN22AppleUSBHostController6attachEP9IOService': 'bool attach(IOService *) override;',
    '__ZN22AppleUSBHostController7messageEjP9IOServicePv': 'IOReturn message(UInt32,IOService *,void *arg=nullptr) override;',
    '__ZN22AppleUSBHostController9terminateEj': 'bool terminate(IOOptionBits options=0) override;',
    '__ZNK22AppleUSBHostController11getWorkLoopEv': 'IOWorkLoop *getWorkLoop() const override;',
    '__ZNK22AppleUSBHostController12handleIsOpenEPK9IOService': 'bool handleIsOpen(const IOService *) const override;',
}
# How the few kinds of parameters the table has are written in a method's linked name.
PARAMETERS = {'': 'v', 'IOInterruptEventSource *,int': 'P22IOInterruptEventSourcei', 'void *,uint32_t': 'Pvj', 'void *,uint32_t,uint64_t': 'Pvjy'}
SLOTS, BASE, SIZE = 427, 272, 0xf88


class Refused(Exception):
    pass


def discriminator(name):
    """clang's ptrauth_string_discriminator: SipHash-2-4 with its fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    k0, k1 = struct.unpack('<2Q', bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4]))
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)

    data = name.encode()
    tail = len(data) & 7
    for at in range(0, len(data) - tail, 8):
        m = struct.unpack_from('<Q', data, at)[0]
        v[3] ^= m
        rounds(2)
        v[0] ^= m
    last = int.from_bytes(data[len(data) - tail:], 'little') | (len(data) & 0xff) << 56
    v[3] ^= last
    rounds(2)
    v[0] ^= last
    v[2] ^= 0xff
    rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


def load(path):
    table = json.loads(Path(path).read_text())
    if len(table['slots']) != SLOTS or table['base_slots'] != BASE or int(table['instance_size'], 16) != SIZE:
        raise Refused(f'{path}: {len(table["slots"])} slots, {table["base_slots"]} of IOService, size {table["instance_size"]}: not AppleUSBXHCI as this port knows it')
    if set(table['service_overrides']) != set(SERVICE):
        raise Refused(f'{path}: the IOService methods the original makes itself are not the {len(SERVICE)} this port declares')
    methods = {int(k): v for k, v in table['methods'].items()}
    if sorted(methods) != list(range(BASE, SLOTS)):
        raise Refused(f'{path}: a method for every slot from {BASE} on')
    for slot, method in methods.items():
        if method['parameters'] not in PARAMETERS:
            raise Refused(f'{path}: slot {slot}: parameters "{method["parameters"]}" this port cannot write as a linked name')
    for slot in table['macros']:
        if int(slot) not in methods:
            raise Refused(f'{path}: a second name for slot {slot}, which is not a method above IOService\'s')
    return table, methods


def linked(method):
    name = method['name']
    return f'_ZN12AppleUSBXHCI{len(name)}{name}E{PARAMETERS[method["parameters"]]}'


def check(table, methods):
    """Every declaration above IOService's signs with its slot's number. Returns how many were looked at."""
    for slot, method in sorted(methods.items()):
        want, have = int(table['slots'][slot][1], 16), discriminator(linked(method))
        if want != have:
            raise Refused(f'slot {slot} ({method["name"]}): signs with {have:#x}, the original\'s is {want:#x}')
    return len(methods)


def header(table, methods):
    text = '''// Generated by scripts/surface-usb-xhci-abi.py from the AppleUSBXHCI table of this kernel collection. Opaque storage only.
#pragma once
#include <IOKit/IOService.h>
class IOInterruptEventSource;
'''
    for slot, macro in sorted(table['macros'].items(), key=lambda kv: int(kv[0])):
        text += f'#define {macro} {methods[int(slot)]["name"]}\n'
    text += f'''class AppleUSBXHCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXHCI)
 unsigned char originalPrivate[{table["instance_size"]}-sizeof(IOService)];
public:
'''
    for name in sorted(SERVICE):
        text += f' {SERVICE[name]}\n'
    for slot in range(BASE, SLOTS):
        m = methods[slot]
        text += f' virtual {m["returns"]} {m["name"]}({m["parameters"]});\n'
    return text + f'}};\nstatic_assert(sizeof(AppleUSBXHCI)=={table["instance_size"]},"the original controller\'s instance size");\n'


def main(argv):
    try:
        if len(argv) == 3 and argv[1] == '--check':
            print(f'{check(*load(argv[2]))} declarations sign as the table says')
        elif len(argv) == 3:
            table, methods = load(argv[1])
            check(table, methods)
            Path(argv[2]).write_text(header(table, methods))
        else:
            raise Refused(__doc__)
    except Refused as refused:
        print(refused, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
