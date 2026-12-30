#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""scripts/surface-usb-xhci-abi.py against abi/26C91/usb-xhci-26C91.json: every declaration of Apple's xHCI class signs with its
slot's number, the header has what the class on top needs, and a table that is not this collection's is refused."""
import copy
import importlib.util
import json
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('xhci_abi', ROOT / 'scripts/surface-usb-xhci-abi.py')
gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gen)
TABLE = ROOT / 'abi/26C91/usb-xhci-26C91.json'

# clang's own answer for a known name: IOService::start's slot in every table of this collection (hid-event has it too).
hid = json.loads((ROOT / 'abi/26C91/hid-event-26C91.json').read_text())
assert any(int(d, 16) == gen.discriminator('_ZN9IOService5startEPS_') for _, d in hid['slots']), 'the discriminator is clang\'s'

table, methods = gen.load(TABLE)
assert gen.check(table, methods) == 155
text = gen.header(table, methods)
assert text.count(' virtual ') == 155 and text.count(' override;') == 24
for macro, slot in (('XHCI_DESIRED_POWER', 292), ('XHCI_MANUAL', 397), ('XHCI_READ64', 419), ('XHCI_WRITE64', 421)):
    assert f'#define {macro} {methods[slot]["name"]}\n' in text, macro
assert 'unsigned char originalPrivate[0xf88-sizeof(IOService)];' in text and 'static_assert(sizeof(AppleUSBXHCI)==0xf88' in text
# The names of the slots this port relies on are what the table's own list of the collection's names says they are.
names = table['slot_names']
for slot, part in ((260, '27maxCapabilityForDomainStateEm'), (292, '17defaultPowerStateEv'), (397, '25manuallyProcessInterruptsEv'), (419, '9regRead64Eyj'),
                   (421, '10regWrite64Eyjy'), (392, '17ioFilterInterruptE'), (390, '26isochronousFilterInterruptE'), (394, '22primaryFilterInterruptE')):
    assert part in names[slot], (slot, names[slot])
# Every IOService method the collection's own extensions make (its address is below the kernel's code) is one the header declares.
low, high = (int(x, 16) for x in table['kernel_text'])
theirs = {names[i] for i, (t, _) in enumerate(table['slots'][:table['base_slots']]) if not low <= int(t, 16) < high and i not in (0, 1, 7)}
assert theirs == set(gen.SERVICE), theirs ^ set(gen.SERVICE)


def refused(change, why):
    other = copy.deepcopy(json.loads(TABLE.read_text()))
    change(other)
    with tempfile.TemporaryDirectory() as d:
        path = Path(d) / 'table.json'
        path.write_text(json.dumps(other))
        try:
            gen.check(*gen.load(path))
        except gen.Refused as e:
            assert re.search(why, str(e)), (why, str(e))
            return
    raise AssertionError(f'not refused: {why}')


refused(lambda t: t['slots'][300].__setitem__(1, '0x1234'), 'slot 300 .*signs with')
refused(lambda t: t['slots'].pop(), '426 slots')
refused(lambda t: t.__setitem__('instance_size', '0xf90'), 'size 0xf90')
refused(lambda t: t['service_overrides'].pop(), 'IOService methods')
refused(lambda t: t['methods'].pop('300'), 'a method for every slot')
refused(lambda t: t['methods']['300'].__setitem__('parameters', 'int'), 'cannot write')
refused(lambda t: t['macros'].__setitem__('100', 'X'), 'second name for slot 100')
print('surface-usb-xhci-abi: 155 declarations sign as the table says, 24 IOService methods declared, 7 changed tables refused: PASS')
