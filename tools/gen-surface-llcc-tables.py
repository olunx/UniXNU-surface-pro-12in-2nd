#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate package/yoga-usb/SurfaceLlccTables.h from Linux's driver of the chip's system cache.

    gen-surface-llcc-tables.py <llcc-qcom.c> <glymur.dtsi> <out.h>

The last-level cache of the Snapdragon X2 is shared out in slices; the GPU has two (its data and its page table walks). Where the
controller's registers are, and what Linux sets for those two slices on this chip family, is data in
drivers/soc/qcom/llcc-qcom.c (llcc_v6_reg_offset, the LLCC_TRP_* and LLCC_V6_TRP_* macros, glymur_data) and in
arch/arm64/boot/dts/qcom/glymur.dtsi (the controller's regions). This script turns them into numbers so that nothing is transcribed by
hand. The output records the SHA-256 of both inputs. Run it again when the Linux tables change; the header is committed.
"""
import hashlib
import re
import sys
from pathlib import Path

SIZES = {'SZ_4': 4, 'SZ_8': 8, 'SZ_64': 64, 'SZ_1K': 1024, 'SZ_4K': 4096}
USES = ('LLCC_GPU', 'LLCC_GPUHTW')
FIELDS = ('slice_id', 'max_cap', 'priority', 'fixed_size', 'bonus_ways', 'res_ways', 'cache_mode', 'write_scid_en',
          'write_scid_cacheable_en', 'stale_en', 'vict_prio', 'stale_cap_en', 'mru_uncap_en', 'mru_rollover', 'alloc_oneway_en',
          'ovcap_en', 'ovcap_prio', 'probe_target_ways', 'parent_slice_id', 'activate_on_init')
# _qcom_llcc_cfg_program_v6's registers of one bit a slice, in its order, and the field each takes.
BITS = (('LLCC_TRP_WRS_EN', 'write_scid_en'), ('LLCC_TRP_WRS_CACHEABLE_EN', 'write_scid_cacheable_en'), ('LLCC_TRP_ALGO_STALE_EN', 'stale_en'),
        ('LLCC_TRP_ALGO_STALE_CAP_EN', 'stale_cap_en'), ('LLCC_TRP_ALGO_MRU0', 'mru_uncap_en'), ('LLCC_TRP_ALGO_MRU1', 'mru_rollover'),
        ('LLCC_TRP_ALGO_ALLOC0', 'alloc_oneway_en'), ('LLCC_TRP_ALGO_ALLOC1', 'ovcap_en'), ('LLCC_TRP_ALGO_ALLOC2', 'ovcap_prio'),
        ('LLCC_TRP_ALGO_ALLOC3', 'vict_prio'))


def number(text):
    text = text.strip()
    m = re.fullmatch(r'BIT\((\d+)\)', text)
    if m:
        return 1 << int(m.group(1))
    if text in ('true', 'false'):
        return int(text == 'true')
    return int(text, 0)


def macro(source, name):
    m = re.search(rf'^#define {name}\b(?:\(n\))?\s+(.+)$', source, re.M)
    if not m:
        sys.exit(f'{name} is not defined')
    return m.group(1).strip()


def per_slice(source, name):
    """(first, step) of a register that exists once a slice: "(4 + n * SZ_4K)" and "(n * SZ_4K)"."""
    m = re.fullmatch(r'\((?:(\d+) \+ )?n \* (SZ_\w+)\)', macro(source, name))
    if not m:
        sys.exit(f'{name}: not of the form (a + n * SZ_x)')
    return int(m.group(1) or 0), SIZES[m.group(2)]


def main():
    driver, tree, out = (Path(p) for p in sys.argv[1:4])
    source, dts = driver.read_text(), tree.read_text()

    offsets = dict(re.findall(r'\[(LLCC_\w+)\]\s*=\s*(0x[0-9a-fA-F]+)', re.search(r'llcc_v6_reg_offset\[\] = \{(.*?)\};', source, re.S).group(1)))
    step = {}
    for n in range(4):
        m = re.fullmatch(rf'\(cfg->reg_offset\[LLCC_TRP_ATTR{n}_CFG\] \+ (SZ_\w+) \* \(n\)\)', macro(source, f'LLCC_V6_TRP_ATTR{n}_CFGn'))
        if not m:
            sys.exit(f'LLCC_V6_TRP_ATTR{n}_CFGn: not of the expected form')
        step[n] = SIZES[m.group(1)]
    if len(set(step.values())) != 1:
        sys.exit('the four attribute registers do not share one step')

    if not re.search(r'glymur_cfg\[\] = \{\s*\{\s*\.sct_data\s*=\s*glymur_data,.*?\.reg_offset\s*=\s*llcc_v6_reg_offset,', source, re.S):
        sys.exit('glymur_cfg does not use glymur_data with llcc_v6_reg_offset any more')
    table = re.search(r'glymur_data\[\] = \{(.*?)\n\};', source, re.S).group(1)
    slices = {}
    for entry in re.findall(r'\{([^{}]*)\}', table):
        fields = dict(re.findall(r'\.(\w+)\s*=\s*([^,\n]+),', entry))
        if fields.get('usecase_id') in USES:
            unknown = set(fields) - set(FIELDS) - {'usecase_id'}
            if unknown:
                sys.exit(f'{fields["usecase_id"]}: fields this script does not know: {sorted(unknown)}')
            slices[fields['usecase_id']] = {name: number(fields.get(name, '0')) for name in FIELDS}
    if set(slices) != set(USES):
        sys.exit('glymur_data has not both of the GPU\'s slices')

    node = re.search(r'system-cache-controller@[0-9a-f]+ \{(.*?)\n\t\t\};', dts, re.S).group(1)
    regions = [int(a, 16) for a in re.findall(r'<0x0 (0x[0-9a-f]+) 0x0 0x[0-9a-f]+>', re.search(r'reg = (.*?);', node, re.S).group(1))]
    names = re.findall(r'"(\w+)"', re.search(r'reg-names = (.*?);', node, re.S).group(1))
    if len(regions) != len(names):
        sys.exit('the controller\'s regions and their names do not match')
    where = dict(zip(names, regions))

    # The writing follows _qcom_llcc_cfg_program_v6 and llcc_update_act_ctrl as they are at this revision: stop when they change.
    program = re.search(r'static int _qcom_llcc_cfg_program_v6\(.*?\n\}', source, re.S).group(0)
    order = re.findall(r'cfg->reg_offset\[(LLCC_TRP_\w+)\] \+ reg_offset', program)
    if order != [name for name, _ in BITS]:
        sys.exit(f'_qcom_llcc_cfg_program_v6 writes other registers of one bit a slice now: {order}')
    for field in (name for _, name in BITS):
        if not re.search(rf'config->{field} << slice_offset', program):
            sys.exit(f'_qcom_llcc_cfg_program_v6: {field} is no longer a bit at the slice\'s place')
    if 'attr3_val = MAX_CAP_TO_BYTES(config->max_cap);\n\tattr3_val /= drv_data->num_banks;\n\tattr3_val >>= CACHE_LINE_SIZE_SHIFT;' not in program:
        sys.exit('_qcom_llcc_cfg_program_v6: the fourth word is worked out another way now')
    if macro(source, 'MAX_CAP_TO_BYTES') != '(n * SZ_1K)' or number(macro(source, 'LLCC_LB_CNT_SHIFT')) != 28 or macro(source, 'LLCC_LB_CNT_MASK') != 'GENMASK(31, 28)':
        sys.exit('the size of a share or the place of the bank count changed')
    if not re.search(r'regmap_read\(regmap, cfg->reg_offset\[LLCC_COMMON_STATUS0\], &num_banks\)', source):
        sys.exit('the bank count is no longer read from STATUS0')
    act = re.search(r'static int llcc_update_act_ctrl\(.*?\n\}', source, re.S).group(0)
    if [m for m in re.findall(r'(regmap_write|regmap_read_poll_timeout)\((?:drv_data->)?(\w+)', act)] != [
            ('regmap_write', 'bcast_regmap'), ('regmap_write', 'bcast_regmap'), ('regmap_read_poll_timeout', 'regmap'),
            ('regmap_read_poll_timeout', 'bcast_regmap'), ('regmap_write', 'bcast_regmap')]:
        sys.exit('llcc_update_act_ctrl has other steps now')
    if 'act_ctrl_val = ACT_CTRL_OPCODE_ACTIVATE << ACT_CTRL_OPCODE_SHIFT;\n\tret = llcc_update_act_ctrl(desc->slice_id, act_ctrl_val,\n\t\t\t\t  DEACTIVATE);' not in source:
        sys.exit('llcc_slice_activate asks another way now')

    control, status, clear = (per_slice(source, name) for name in ('LLCC_TRP_ACT_CTRLn', 'LLCC_TRP_STATUSn', 'LLCC_TRP_ACT_CLEARn'))
    lines = ['// SPDX-License-Identifier: GPL-2.0-only',
             '// Generated by tools/gen-surface-llcc-tables.py. Do not edit.',
             '// Source: Linux drivers/soc/qcom/llcc-qcom.c (llcc_v6_reg_offset, the LLCC_TRP_* macros, glymur_data) and',
             '// arch/arm64/boot/dts/qcom/glymur.dtsi (system-cache-controller). Offsets are bytes from a region\'s start.',
             f'//   llcc-qcom.c  sha256 {hashlib.sha256(driver.read_bytes()).hexdigest()}',
             f'//   glymur.dtsi  sha256 {hashlib.sha256(tree.read_bytes()).hexdigest()}',
             '#pragma once', '#include <stdint.h>', '',
             '// The regions Linux names for the 18-core chip: the one a write goes to (it reaches every instance) and the one a read',
             '// comes from (every instance\'s answer, and-ed), and how many instances there are.',
             f'#define SURFACE_LLCC_WRITE_REGION 0x{where["llcc_broadcast_base"]:08x}u',
             f'#define SURFACE_LLCC_READ_REGION  0x{where["llcc_broadcast_and_base"]:08x}u',
             f'#define SURFACE_LLCC_INSTANCES    {sum(1 for name in names if re.fullmatch(r"llcc\d+_base", name))}u', '',
             f'#define SURFACE_LLCC_HW_INFO      0x{int(offsets["LLCC_COMMON_HW_INFO"], 16):05x}u',
             f'#define SURFACE_LLCC_STATUS0      0x{int(offsets["LLCC_COMMON_STATUS0"], 16):05x}u',
             f'#define SURFACE_LLCC_VERSION_6    0x{number(macro(source, "LLCC_VERSION_6_0_0_0")):08x}u',
             '// Once a slice: asking for it, its state, and the four words of its share.',
             f'#define SURFACE_LLCC_ACT_CTRL(n)  (0x{control[0]:x}u + (n) * 0x{control[1]:x}u)',
             f'#define SURFACE_LLCC_ACT_STATUS(n) (0x{status[0]:x}u + (n) * 0x{status[1]:x}u)',
             f'#define SURFACE_LLCC_ACT_CLEAR(n) (0x{clear[0]:x}u + (n) * 0x{clear[1]:x}u)',
             f'#define SURFACE_LLCC_ACTIVE       0x{number(macro(source, "ACTIVATE")):x}u          /* in the state: the slice is in use */',
             f'#define SURFACE_LLCC_ACT_COMPLETE 0x{number(macro(source, "ACT_COMPLETE")):x}u         /* in the state: the last request is done */',
             f'#define SURFACE_LLCC_INACTIVE     0x{number(macro(source, "DEACTIVATE")):x}u          /* in the state: the slice is out of use */',
             '// Asking for a slice (llcc_slice_activate, llcc_update_act_ctrl): the request with its trigger, the request alone, then',
             '// the state is waited for and the request cleared.',
             f'#define SURFACE_LLCC_ASK          0x{number(macro(source, "ACT_CTRL_OPCODE_ACTIVATE")) << number(macro(source, "ACT_CTRL_OPCODE_SHIFT")):x}u',
             f'#define SURFACE_LLCC_ASK_TRIGGER  0x{number(macro(source, "ACT_CTRL_ACT_TRIG")):x}u',
             f'#define SURFACE_LLCC_ASK_CLEAR    0x{number(macro(source, "ACT_CLEAR")):x}u',
             f'#define SURFACE_LLCC_WAIT_US      {number(macro(source, "LLCC_STATUS_READ_DELAY"))}u',
             '// How many banks the cache has (STATUS0), and a share in KiB as the fourth word: bytes a bank, in cache lines.',
             '#define SURFACE_LLCC_BANKS(status0) ((status0) >> 28 & 0xfu)',
             f'#define SURFACE_LLCC_ATTR3_OF(kib, banks) ((kib) * 1024u / (banks) >> {number(macro(source, "CACHE_LINE_SIZE_SHIFT"))})']
    for n in range(4):
        lines.append(f'#define SURFACE_LLCC_ATTR{n}(n)     (0x{int(offsets[f"LLCC_TRP_ATTR{n}_CFG"], 16):05x}u + (n) * 0x{step[n]:x}u)')
    lines += ['// One bit a slice (slice n: bit n of the word, for n below 32).',
              f'#define SURFACE_LLCC_WRS_EN       0x{int(offsets["LLCC_TRP_WRS_EN"], 16):05x}u',
              f'#define SURFACE_LLCC_WRS_CACHEABLE 0x{int(offsets["LLCC_TRP_WRS_CACHEABLE_EN"], 16):05x}u',
              f'#define SURFACE_LLCC_STALE_EN     0x{int(offsets["LLCC_TRP_ALGO_STALE_EN"], 16):05x}u',
              '// All of them, in the order Linux writes them; bit k of a slice\'s "bits" below is what register k gets at the slice\'s place.',
              f'#define SURFACE_LLCC_BIT_REGISTERS {len(BITS)}u',
              f'static const uint32_t surface_llcc_bit_register[{len(BITS)}] = {{' + ', '.join(f'0x{int(offsets[name], 16):05x}u' for name, _ in BITS) + '};', '',
              '// What Linux sets for the GPU\'s two slices (glymur_data): the slice\'s number, its most in KiB, and its words.',
              'struct surface_llcc_slice {',
              '    const char *name;',
              '    uint32_t slice, max_kib, attr0, attr1, attr2, write_en, write_cacheable, stale, bits;',
              '};',
              f'static const struct surface_llcc_slice surface_llcc_gpu[{len(USES)}] = {{']
    for use, label in zip(USES, ('GPU', 'GPU page table walks')):
        s = slices[use]
        if s['slice_id'] >= 32:
            sys.exit(f'{use}: slice {s["slice_id"]} is not in the first word')
        # _qcom_llcc_cfg_program_v6: attr0 the reserved ways, attr1 the bonus ways, attr2 the mode, bit 8 fixed size, bits 12-14 priority.
        attr2 = s['cache_mode'] | s['fixed_size'] << 8 | s['priority'] << 12
        if s['probe_target_ways'] or s['parent_slice_id'] or s['activate_on_init']:
            sys.exit(f'{use}: a field this script does not turn into words is set')
        bits = sum(s[field] << k for k, (_, field) in enumerate(BITS))
        lines.append(f'    {{"{label}", {s["slice_id"]}u, {s["max_cap"]}u, 0x{s["res_ways"]:x}u, 0x{s["bonus_ways"]:x}u, 0x{attr2:x}u, '
                     f'{s["write_scid_en"]}u, {s["write_scid_cacheable_en"]}u, {s["stale_en"]}u, 0x{bits:x}u}},')
    lines += ['};', '']
    out.write_text('\n'.join(lines))


if __name__ == '__main__':
    main()
