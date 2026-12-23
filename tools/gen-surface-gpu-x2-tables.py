#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate package/yoga-usb/SurfaceGpuX2Tables.h from drm/msm sources.

    gen-surface-gpu-x2-tables.py <a6xx.xml> <a8xx_catalog.c> <out.h>

The X2 (A8xx generation 2, Linux name "x285") register lists are data in the Linux driver:
x285_nonctxt_regs and x285_protect_regs in drivers/gpu/drm/msm/adreno/a8xx_catalog.c, with the
register names resolved through drivers/gpu/drm/msm/registers/adreno/a6xx.xml. This script turns
them into numbers so that nothing is transcribed by hand. The output records the SHA-256 of both
inputs. Run it again when the Linux tables change; the header is committed.
"""
import hashlib
import re
import sys
from pathlib import Path

PIPES = {'PIPE_NONE': 0, 'PIPE_BR': 1, 'PIPE_BV': 2, 'PIPE_LPAC': 3,
         'PIPE_AQE0': 4, 'PIPE_AQE1': 5, 'PIPE_DDE_BR': 6, 'PIPE_DDE_BV': 7}


def load_registers(text):
    table = {}
    for m in re.finditer(r'<(reg32|reg64|array)\s+([^>]*?)/?>', text):
        attrs = dict(re.findall(r'(\w+)="([^"]*)"', m.group(2)))
        if 'name' not in attrs or 'offset' not in attrs:
            continue
        variants = attrs.get('variants', 'A6XX-')
        first = variants.split(',')[0].split('-')[0] or 'A6XX'
        table.setdefault(first + '_' + attrs['name'], set()).add(int(attrs['offset'], 16))
    return table


def resolve(table, name):
    """REG_X, REG_X + n (second half of a 64-bit register) or REG_X(n) (array element, stride 1)."""
    m = re.fullmatch(r'(REG_\w+)(?:\((\d+)\)|\s*\+\s*(\d+))?', name.strip())
    if not m:
        sys.exit(f'not a register expression: {name}')
    found = table.get(m.group(1)[4:])
    if not found or len(found) != 1:
        sys.exit(f'{name}: expected exactly one definition, found {sorted(found or [])}')
    return next(iter(found)) + int(m.group(2) or m.group(3) or 0)


def reg_list(table, catalog, declaration):
    out = []
    for item in body(catalog, declaration).split(','):
        item = item.strip()
        if item:
            out.append(resolve(table, item))
    return out


def value(expr):
    expr = expr.strip()
    m = re.fullmatch(r'BIT\((\d+)\)', expr)
    if m:
        return 1 << int(m.group(1))
    if re.fullmatch(r'0x[0-9a-fA-F]+|\d+', expr):
        return int(expr, 0)
    sys.exit(f'unsupported value expression: {expr}')


def pipes(expr):
    mask = 0
    for part in expr.split('|'):
        m = re.fullmatch(r'\s*BIT\((PIPE_\w+)\)\s*', part)
        if not m or m.group(1) not in PIPES:
            sys.exit(f'unsupported pipe expression: {expr}')
        mask |= 1 << PIPES[m.group(1)]
    return mask


def body(text, declaration):
    m = re.search(re.escape(declaration) + r'\s*=\s*\{(.*?)\n\};', text, re.S)
    if not m:
        sys.exit(f'{declaration} not found')
    return re.sub(r'/\*.*?\*/', '', m.group(1), flags=re.S)


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    xml_path, catalog_path, out_path = map(Path, sys.argv[1:])
    xml, catalog = xml_path.read_text(), catalog_path.read_text()
    table = load_registers(xml)

    nonctxt = []
    for m in re.finditer(r'\{\s*(REG_\w+)\s*,\s*([^,]+?)\s*,\s*([^}]+?)\s*\}',
                         body(catalog, 'static const struct adreno_reglist_pipe x285_nonctxt_regs[]')):
        nonctxt.append((resolve(table, m.group(1)), value(m.group(2)), pipes(m.group(3)), m.group(1)[4:]))
    protect = []
    for m in re.finditer(r'A6XX_PROTECT_(RDONLY|NORDWR)\(\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*\)',
                         body(catalog, 'static const u32 x285_protect_regs[]')):
        reg, length = int(m.group(2), 16), int(m.group(3), 16)
        protect.append(((1 << 31 if m.group(1) == 'NORDWR' else 0) | ((length & 0x3fff) << 18) | (reg & 0x3ffff)))
    if len(nonctxt) != 39 or len(protect) != 52:
        sys.exit(f'unexpected table sizes: nonctxt={len(nonctxt)} protect={len(protect)}')
    # The lists a8xx_patch_pwrup_reglist walks for the x285 family: a840_ifpc_reglist, a840_pwrup_reglist and
    # x285_dyn_pwrup_reglist (the catalog entries of 0x44070001 and 0x44060000 name exactly these three).
    ifpc = reg_list(table, catalog, 'static const u32 a840_ifpc_reglist_regs[]')
    pwrup = reg_list(table, catalog, 'static const uint32_t a840_pwrup_reglist_regs[]')
    dyn = []
    for m in re.finditer(r'\{\s*(REG_\w+(?:\(\d+\))?)\s*,\s*0\s*,\s*([^}]+?)\s*\}',
                         body(catalog, 'static const struct adreno_reglist_pipe x285_dyn_pwrup_reglist_regs[]')):
        dyn.append((resolve(table, m.group(1)), pipes(m.group(2)), m.group(1)[4:]))
    if not ifpc or not pwrup or len(dyn) != 30:
        sys.exit(f'unexpected power-up list sizes: ifpc={len(ifpc)} pwrup={len(pwrup)} dyn={len(dyn)}')
    if not any(name == 'A8XX_RB_GC_GMEM_PROTECT' for _, _, _, name in nonctxt):
        sys.exit('x285_nonctxt_regs has no RB_GC_GMEM_PROTECT entry')

    def sha(path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    lines = [
        '// SPDX-License-Identifier: GPL-2.0-only',
        '// Generated by tools/gen-surface-gpu-x2-tables.py. Do not edit.',
        '// Source: Linux drm/msm a8xx_catalog.c: x285_nonctxt_regs, x285_protect_regs, a840_ifpc_reglist_regs,',
        '// a840_pwrup_reglist_regs and x285_dyn_pwrup_reglist_regs; register',
        '// offsets from registers/adreno/a6xx.xml. Offsets are dword indices from the GPU base.',
        f'//   a6xx.xml       sha256 {sha(xml_path)}',
        f'//   a8xx_catalog.c sha256 {sha(catalog_path)}',
        '#pragma once',
        '#include <stdint.h>',
        '',
        'struct SurfaceGpuX2Reg { uint32_t reg, value, pipes; };   // pipes: bit n = pipe id n',
        '',
        f'static constexpr SurfaceGpuX2Reg kSurfaceGpuX2Nonctxt[{len(nonctxt)}] = {{',
    ]
    for reg, val, mask, name in nonctxt:
        lines.append(f'    {{0x{reg:05x}u, 0x{val:08x}u, 0x{mask:02x}u}},   // {name}')
    lines += ['};', '', f'static constexpr uint32_t kSurfaceGpuX2Protect[{len(protect)}] = {{']
    for i in range(0, len(protect), 6):
        lines.append('    ' + ' '.join(f'0x{v:08x}u,' for v in protect[i:i + 6]))
    lines += ['};', '']
    for name, regs in (('Ifpc', ifpc), ('Pwrup', pwrup)):
        lines.append(f'static constexpr uint32_t kSurfaceGpuX2{name}[{len(regs)}] = {{')
        for i in range(0, len(regs), 8):
            lines.append('    ' + ' '.join(f'0x{v:05x}u,' for v in regs[i:i + 8]))
        lines += ['};', '']
    lines += ['struct SurfaceGpuX2DynReg { uint32_t reg, pipes; };', '',
              f'static constexpr SurfaceGpuX2DynReg kSurfaceGpuX2Dyn[{len(dyn)}] = {{']
    for reg, mask, name in dyn:
        lines.append(f'    {{0x{reg:05x}u, 0x{mask:02x}u}},   // {name}')
    lines += ['};', '']
    out_path.write_text('\n'.join(lines))
    print(f'wrote {out_path}: {len(nonctxt)} non-context registers, {len(protect)} protect entries, '
          f'{len(ifpc)} IFPC, {len(pwrup)} power-up and {len(dyn)} dynamic list registers')


if __name__ == '__main__':
    main()
