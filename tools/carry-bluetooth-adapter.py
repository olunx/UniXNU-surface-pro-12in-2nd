#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Carry the Bluetooth component's description of macOS's daemon over to another build of the same daemon.

    carry-bluetooth-adapter.py COMPONENT OLD NEW [--output FILE]

COMPONENT  UniXNU/QcaBluetooth as tools/build-local.sh pins it; its tools/native_macos27.py names some ninety places of the daemon of 26C5035r
OLD, NEW   the arm64e slice (lipo -thin arm64e) of usr/sbin/bluetoothd of 26C5035r and of the release this port moves to
FILE       abi/<build>/bluetooth-adapter.json: every place's new address, the new file's SHA-256 and UUID. Numbers alone, nothing of the program's.

The owner's one exception to "no program of Apple's is changed" is this daemon (AGENTS.md), and the component pins it by checksum, so
a new release needs its places again. Nothing is judged here: the two files are laid side by side by machine. Functions whose
instructions are the same but for the addresses in them are pairs; between two pairs the rest is aligned instruction by instruction. An
address in the code is carried over only with its surroundings in the same function unchanged; an address in the data is where the paired instructions
that name it point in the new file, and all of them must agree, or, if none names it, where both of its nearest named neighbours of the
same section moved by the same distance and the bytes there are the same. Whatever does not come out so ends the tool, by name.
"""
import argparse
import bisect
import collections
import difflib
import hashlib
import importlib
import json
import re
import struct
import sys
from pathlib import Path

LITERAL = re.compile(r'\b0x100[0-9a-f]{6}\b')
AROUND = 6                                                  # instructions on each side of a place in the code that must be the same


def instructions(image, start, end):
    """The words of one function as (without the addresses in them, what they point at)."""
    result, pages = [], {}
    words = struct.unpack_from(f'<{(end - start) // 4}I', image.data, image.offset(start))
    for index, word in enumerate(words):
        pc, shape, target = start + 4 * index, word, None
        if word & 0x7c000000 == 0x14000000:                 # b, bl
            step = word & 0x3ffffff
            target = pc + 4 * (step - (1 << 26) if step >> 25 else step)
            shape = word & 0xfc000000 if not start <= target < end else word
            target = target if not start <= target < end else None
        elif word & 0x1f000000 == 0x10000000:               # adr, adrp
            step = (word >> 29 & 3) | (word >> 5 & 0x7ffff) << 2
            step = step - (1 << 21) if step >> 20 else step
            shape = word & 0x9f00001f
            if word >> 31:
                pages[word & 31] = (pc & ~4095) + (step << 12)
            else:
                target = pc + step
                pages.pop(word & 31, None)
            result.append((shape, target))
            continue
        elif word & 0x7f800000 == 0x11000000 and word >> 5 & 31 in pages:                       # add with an immediate
            target = pages[word >> 5 & 31] + (word >> 10 & 0xfff)
            shape = word & ~(0xfff << 10)
        elif word & 0x3b000000 == 0x39000000 and word >> 5 & 31 in pages:                       # load or store with an unsigned offset
            scale = word >> 30
            if word & 0x04800000 == 0x04800000:
                scale = 4
            target = pages[word >> 5 & 31] + ((word >> 10 & 0xfff) << scale)
            shape = word & ~(0xfff << 10)
        result.append((shape, target))
        if word & 0xfc000000 == 0x94000000 or word & 0xfffffc1f in (0xd63f0000,) or word & 0xfffff000 == 0xd73f0000:
            for register in range(19):                      # a call leaves nothing in these
                pages.pop(register, None)
        elif word & 0x3b000000 != 0x39000000 or word & 0x00c00000:                              # not a store: its first register has another value now
            pages.pop(word & 31, None)
    return result


class Side:
    def __init__(self, image):
        self.image = image
        text = next(s for s in image.sections if s['name'] == '__text')
        self.start, self.end = text['address'], text['address'] + text['size']
        starts = [f for f in image.functions if self.start <= f < self.end]
        self.functions = list(zip(starts, starts[1:] + [self.end]))
        self.code = [instructions(image, a, b) for a, b in self.functions]
        self.shape = [hash(tuple(s for s, _ in c)) for c in self.code]


def pairs(old, new):
    """Functions of the same shape, in the same order: first the shapes there is one of, then what lies between them."""
    here, there = collections.Counter(old.shape), collections.Counter(new.shape)
    place = {shape: n for n, shape in enumerate(new.shape) if there[shape] == 1}
    anchors, tails, links = [], [], {}
    for n, shape in enumerate(old.shape):                   # the longest run that rises on both sides
        if here[shape] == 1 and shape in place:
            m = place[shape]
            at = bisect.bisect_left(tails, (m,))
            links[n] = tails[at - 1][1] if at else None
            tails[at:at + 1] = [(m, n)]
    n = tails[-1][1] if tails else None
    while n is not None:
        anchors.append((n, place[old.shape[n]]))
        n = links[n]
    anchors = [(-1, -1), *reversed(anchors), (len(old.shape), len(new.shape))]
    same, changed = [], []
    for (a, b), (c, d) in zip(anchors, anchors[1:]):
        if a >= 0:
            same.append((a, b))
        left, right = list(range(a + 1, c)), list(range(b + 1, d))
        for tag, i, j, k, l in difflib.SequenceMatcher(None, [old.shape[x] for x in left], [new.shape[x] for x in right], autojunk=False).get_opcodes():
            if tag == 'equal':
                same += zip(left[i:j], right[k:l])
            elif tag == 'replace':
                changed.append((left[i:j], right[k:l]))
    return same, changed


def carry(component, old_path, new_path):
    sys.path.insert(0, str(component / 'tools'))
    native = importlib.import_module('native_macos27')
    inspect = importlib.import_module('native_ios27')._inspect
    source = (component / 'tools/native_macos27.py').read_text()
    if hashlib.sha256(Path(old_path).read_bytes()).hexdigest() != native.ORIGINAL_SHA256:
        raise SystemExit('OLD is not the daemon the component was written for')
    old, new = Side(inspect.Image(old_path)), Side(inspect.Image(new_path))
    same, changed = pairs(old, new)
    code, votes = {}, collections.defaultdict(collections.Counter)

    def together(a, i, b, j):                               # instruction i of function a is instruction j of function b
        code[old.functions[a][0] + 4 * i] = new.functions[b][0] + 4 * j
        x, y = old.code[a][i][1], new.code[b][j][1]
        if x is not None and y is not None:
            votes[x][y] += 1

    for a, b in same:
        for i in range(len(old.code[a])):
            together(a, i, b, i)
    for left, right in changed:
        one = [(a, i) for a in left for i in range(len(old.code[a]))]
        two = [(b, j) for b in right for j in range(len(new.code[b]))]
        matcher = difflib.SequenceMatcher(None, [old.code[a][i][0] for a, i in one], [new.code[b][j][0] for b, j in two], autojunk=False)
        for i, j, size in matcher.get_matching_blocks():
            for n in range(size if size >= AROUND else 0):
                together(*one[i + n], *two[j + n])
    print(f'{len(old.functions)} functions, {len(new.functions)} in the new file: {len(same)} the same but for addresses, '
          f'{sum(len(l) for l, _ in changed)} aligned with {sum(len(r) for _, r in changed)} by instruction')

    def section(image, address):
        return next((s for s in image.sections if s['address'] <= address < s['address'] + s['size']), None)
    known = sorted(x for x, y in votes.items() if len(y) == 1 and not old.start <= x < old.end)
    starts, whole = [a for a, _ in old.functions], {a for a, _ in same}
    names = {address: name for name, address in old.image.stubs.items()}

    def moved(address):
        """(new address, how it was found) or an explanation."""
        if old.start <= address < old.end:
            if address not in code:
                return None, 'its instruction has no counterpart'
            home = bisect.bisect_right(starts, address) - 1
            for step in range(-AROUND, AROUND + 1):
                near = address + 4 * step
                if old.functions[home][0] <= near < old.functions[home][1] and code.get(near) != code[address] + 4 * step:
                    return None, f'the instruction {step:+d} from it is another one'
            return code[address], 'code, its function the same' if home in whole else 'code, its surroundings the same, ITS FUNCTION CHANGED ELSEWHERE'
        if address in names:
            return (new.image.stubs[names[address]], f'the import {names[address]}') if names[address] in new.image.stubs else (None, 'the import is gone')
        home = section(old.image, address)
        if home is None:
            return None, 'in no section'
        if address in votes:
            if len(votes[address]) != 1:
                return None, f'the instructions that name it do not agree: {[(hex(k), v) for k, v in votes[address].items()]}'
            target, times = next(iter(votes[address].items()))
            return target, f'named by {times} paired instructions'
        at = bisect.bisect_left(known, address)
        near = [k for k in (known[at - 1] if at else None, known[at] if at < len(known) else None) if k is not None and section(old.image, k) is home]
        steps = {next(iter(votes[k])) - k for k in near}
        if len(near) != 2 or len(steps) != 1:
            return None, f'not named, and its neighbours moved by {[hex(s) for s in steps]}'
        return address + steps.pop(), f'between {near[0]:#x} and {near[1]:#x}, which moved by the same'

    result, bad = {}, []
    # Places the component chose itself: the empty end of the code, and the empty end of the data.
    text_old, text_new = (next(s for s in side.image.segments if s[0] == '__TEXT') for side in (old, new))
    last = max(s['address'] + s['size'] for s in new.image.sections if s['segment'] == '__TEXT')
    cave = last + 15 & ~15
    own = {native.CAVE: cave, native.CAVE_END: text_new[1] + text_new[2]}
    if native.CAVE_END != text_old[1] + text_old[2] or any(new.image.data[new.image.offset(cave):new.image.offset(own[native.CAVE_END] - 1) + 1]):
        raise SystemExit('the end of the code is not empty')
    data = next(s for s in new.image.segments if s[0] == '__DATA')
    filled = max(s['address'] + s['size'] for s in new.image.sections if s['segment'] == '__DATA')
    if not filled <= native.NATIVE_STATE or native.NATIVE_STATE + native.NATIVE_STATE_BYTES > data[1] + data[2]:
        raise SystemExit('the end of the data is not empty')
    own[native.NATIVE_STATE] = native.NATIVE_STATE

    wanted = {int(text, 16) for text in LITERAL.findall(re.sub(r'\([^()]*0x10095d553[^()]*\)', '', source))}
    for address in sorted(wanted):
        target, how = (own[address], 'the component\'s own') if address in own else moved(address)
        if target is None:
            bad.append(f'{address:#x}: {how}')
            continue
        result[address] = target
        print(f'{address:#x} -> {target:#x}  {how}')

    # Tables are carried by their first address: the whole of each must have moved as one.
    for name, first, size in (('commands', native.DESCRIPTORS, native.DESCRIPTOR_COUNT * 24), ('vendor operations', native.VENDOR_OPS, native.VENDOR_OPS_BYTES),
                              ('commands supported', native.SUPPORT_TABLE, native.SUPPORT_BYTES)):
        if first not in result:
            continue
        inside = [k for k in known if first <= k < first + size]
        if any(next(iter(votes[k])) - k != result[first] - first for k in inside):
            bad.append(f'the table of {name} has not moved as one')
        print(f'{name}: {len(inside)} places in it are named, all moved by {result[first] - first:#x}')
    if native.MODEL_VTABLE in result:
        for name, slot in native.MODEL_CAPABILITIES.items():
            one, two = (struct.unpack_from('<Q', side.image.data, side.image.offset(table + slot))[0]
                        for side, table in ((old, native.MODEL_VTABLE), (new, result[native.MODEL_VTABLE])))
            here, there = old.image.base + (one & 0xffffffff), new.image.base + (two & 0xffffffff)
            if one >> 32 & 0xffff != two >> 32 & 0xffff or code.get(here) != there:
                bad.append(f'the model\'s method {name} is another one: {one:#x} {two:#x}')
        for slot in range(0, max(native.MODEL_CAPABILITIES.values()) + 8, 8):       # and the whole table up to there: a method's name is in its number
            one, two = (struct.unpack_from('<Q', side.image.data, side.image.offset(table + slot))[0]
                        for side, table in ((old, native.MODEL_VTABLE), (new, result[native.MODEL_VTABLE])))
            if one >> 32 & 0xffff != two >> 32 & 0xffff:
                bad.append(f'the model\'s table has another method at {slot:#x}')
    if bad:
        raise SystemExit('NOT CARRIED OVER:\n' + '\n'.join(bad))
    data = Path(new_path).read_bytes()
    return dict(made_by='tools/carry-bluetooth-adapter.py', component=native.ORIGINAL_SHA256, input_sha256=hashlib.sha256(data).hexdigest(), input_uuid=new.image.uuid,
                addresses={hex(k): hex(v) for k, v in sorted(result.items())})


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('component', type=Path)
    parser.add_argument('old', type=Path)
    parser.add_argument('new', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    result = carry(args.component.resolve(), args.old, args.new)
    if args.output:
        args.output.write_text(json.dumps(result, indent=1) + '\n')


if __name__ == '__main__':
    main()
