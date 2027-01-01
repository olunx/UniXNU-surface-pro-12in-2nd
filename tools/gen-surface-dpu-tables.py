#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate package/yoga-usb/SurfaceDpuTables.h from Linux: the blocks of the display processor that a second picture path for the
external display uses (a control path, a mixer, its ping-pong, the timing interface of the USB-C port's DisplayPort controller), their
registers by the names Linux gives them, the picture pipes with their registers, bits and the mixers' merge block (a picture from
memory, stage 4's second part), the display block's stream at the I/O memory unit, and the region of memory the SoC keeps for the
compute processor's firmware, which this port never loads (SurfaceDp.cpp, stage 4).

    gen-surface-dpu-tables.py <linux source tree> <out.h>

Numbers only, each found by name, nothing transcribed by hand; the script stops when a file no longer has the shape it expects. The
output records the SHA-256 of every file read and carries their licence (GPL-2.0-only): AGENTS.md names the external display and the
built-in screen's display controller among what may be taken from Linux this way.
"""
import hashlib
import re
import sys
from pathlib import Path

tree, out = Path(sys.argv[1]), Path(sys.argv[2])
D = 'drivers/gpu/drm/msm/disp/dpu1/'
FILES = {'soc': 'arch/arm64/boot/dts/qcom/glymur.dtsi', 'catalog': D + 'catalog/dpu_12_2_glymur.h', 'common': D + 'dpu_hw_catalog.c', 'ctl': D + 'dpu_hw_ctl.c', 'lm': D + 'dpu_hw_lm.c', 'sspp': D + 'dpu_hw_sspp.c', 'merge': D + 'dpu_hw_merge3d.c', 'util': D + 'dpu_hw_util.c', 'mdss': D + 'dpu_hw_mdss.h', 'hwio': D + 'dpu_hwio.h', 'clocks': 'drivers/clk/qcom/dispcc-glymur.c', 'intf': D + 'dpu_hw_intf.c'}
text = {k: (tree / v).read_text() for k, v in FILES.items()}


def one(pattern, where, flags=re.S):
    found = re.findall(pattern, text[where], flags)
    if len(found) != 1:
        sys.exit(f'{FILES[where]}: {len(found)} matches for {pattern}')
    return found[0]


def define(where, name):
    value = one(r'^#define\s+' + name + r'\s+(0x[0-9a-fA-F]+|\d+|BIT\(\d+\))\s*(?:/\*.*)?$', where, re.M)
    return 1 << int(value[4:-1]) if value.startswith('BIT') else int(value, 0)


def blocks(kind):
    rows = re.findall(r'\.name = "' + kind + r'_(\d+)", \.id = \w+,\s*\.base = (0x[0-9a-fA-F]+)', text['catalog'])
    if [int(n) for n, _ in rows] != list(range(len(rows))) or not rows:
        sys.exit(f'{kind}: not numbered from 0 in order')
    return [int(b, 16) for _, b in rows]


ctl, mixer, pingpong, merge = blocks('ctl'), blocks('lm'), blocks('pingpong'), blocks('merge_3d')
# Each mixer's ping-pong and partner, and each ping-pong's merge block.
pairs = re.findall(r'\.name = "lm_(\d+)".*?\.lm_pair = LM_(\d+),\s*\.pingpong = PINGPONG_(\d+)', text['catalog'], re.S)
merges = re.findall(r'\.name = "pingpong_(\d+)".*?\.merge_3d = MERGE_3D_(\d+)', text['catalog'], re.S)
if len(pairs) != len(mixer) or len(merges) != len(pingpong):
    sys.exit('mixers or ping-pongs without their partners')
# The timing interface of a DisplayPort controller: the first the catalog gives it (a second one is for a second stream on one cable).
interfaces = re.findall(r'\.name = "intf_(\d+)", \.id = \w+,\s*\.base = (0x[0-9a-fA-F]+), \.len = 0x400,\s*\.type = INTF_DP,\s*\.controller_id = MSM_DP_CONTROLLER_(\d)', text['catalog'])


def interface(controller):
    mine = [(int(n), int(b, 16)) for n, b, c in interfaces if int(c) == controller]
    if not mine:
        sys.exit(f'no interface for DisplayPort controller {controller}')
    return mine[0]


stages = one(r'static const struct dpu_lm_sub_blks sm8750_lm_sblk = \{\s*\.maxblendstages = (\d+),.*?\.blendstage_base = \{(.*?)\}', 'common')
if 'sm8750_lm_sblk' not in text['catalog']:
    sys.exit('the mixers are not of the kind whose stages were read')
stage = [int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', re.sub(r'/\*.*?\*/', '', stages[1], flags=re.S))]
if len(stage) != int(stages[0]):
    sys.exit('stage count and stage list differ')
flush = dict((int(n), int(b)) for n, b in re.findall(r'case LM_(\d):\s*ctx->pending_flush_mask \|= BIT\((\d+)\);', text['ctl']))
active = [int(x) for x in one(r'static const u32 lm_tbl\[LM_MAX\] = \{CTL_INVALID_BIT, ([\d, ]+)\};', 'ctl').split(',')]
if sorted(flush) != list(range(len(mixer))) or len(active) < len(mixer):
    sys.exit('the mixers\' flush or active bits are not all there')
if one(r'\.max_mixer_width = (\w+),', 'catalog') != 'DEFAULT_DPU_OUTPUT_LINE_WIDTH':
    sys.exit('the widest mixer is no longer the default')
stream = one(r'\n\t+mdss: display-subsystem@[0-9a-f]+ \{.*?iommus = <&apps_smmu (0x[0-9a-f]+) (0x[0-9a-f]+)>;', 'soc')
unit = one(r'\n\t+apps_smmu: iommu@([0-9a-f]+) \{', 'soc')


# The picture pipes, in the catalog's order: where each is, its kind, and its bits in a control path's lists and flush word.
pipes = re.findall(r'\.name = "sspp_\d+", \.id = SSPP_(VIG|DMA)(\d),\s*\.base = (0x[0-9a-fA-F]+)', text['catalog'])
fetch = [x.strip() for x in one(r'static const u32 fetch_tbl\[SSPP_MAX\] = \{(.*?)\};', 'ctl').split(',')]
if len(fetch) != 15 or fetch[0] != 'CTL_INVALID_BIT' or not pipes:
    sys.exit('the pipes\' table of bits is not as it was read')
ENUM = {'VIG': 1, 'DMA': 9}                      # enum dpu_sspp: none, four VIG, four RGB, six DMA
pipe_flush = dict(((k, int(n)), int(b)) for k, n, b in re.findall(r'case SSPP_(VIG|DMA)(\d):\s*ctx->pending_flush_mask \|=\s+BIT\((\d+)\);', text['ctl']))
pipe_rows = []
for kind, n, base in pipes:
    bit = fetch[ENUM[kind] + int(n)]
    if bit == 'CTL_INVALID_BIT' or (kind, int(n)) not in pipe_flush:
        sys.exit(f'pipe {kind}{n} has no bit')
    pipe_rows.append((int(base, 16), 1 if kind == 'VIG' else 0, int(n), int(bit), pipe_flush[(kind, int(n))]))
vig = one(r'#define _VIG_SBLK\(scaler_ver\) \\\n.*?\.scaler_blk = \{\.name = "scaler", \\\n.*?\.base = (0x[0-9a-fA-F]+), \.len = 0x[0-9a-fA-F]+,\}, \\\n\s*\.csc_blk = \{\.name = "csc", \\\n\s*\.base = (0x[0-9a-fA-F]+)', 'common')
if text['catalog'].count('.sblk = &dpu_vig_sblk_qseed3_3_4,') != sum(1 for r in pipe_rows if r[1]) or 'dpu_vig_sblk_qseed3_3_4 =\n\t\t\t\t_VIG_SBLK(' not in re.sub(r'static const struct dpu_sspp_sub_blks ', '', text['common']):
    sys.exit('the VIG pipes are not of the kind whose sub-blocks were read')
# The settings of a pipe that one pipe can take over from another: every register Linux's driver sets for a picture, by its name.
SETTINGS = ('SSPP_SRC_SIZE', 'SSPP_SRC_XY', 'SSPP_OUT_SIZE', 'SSPP_OUT_XY', 'SSPP_SRC_YSTRIDE0', 'SSPP_SRC_YSTRIDE1', 'SSPP_SRC_FORMAT', 'SSPP_SRC_UNPACK_PATTERN', 'SSPP_SRC_OP_MODE',
            'SSPP_SRC_CONSTANT_COLOR', 'SSPP_EXCL_REC_CTL', 'SSPP_UBWC_STATIC_CTRL', 'SSPP_FETCH_CONFIG', 'SSPP_DANGER_LUT', 'SSPP_SAFE_LUT', 'SSPP_CREQ_LUT', 'SSPP_QOS_CTRL',
            'SSPP_CREQ_LUT_0', 'SSPP_CREQ_LUT_1', 'SSPP_DECIMATION_CONFIG', 'SSPP_SW_PIX_EXT_C0_LR', 'SSPP_SW_PIX_EXT_C0_TB', 'SSPP_SW_PIX_EXT_C0_REQ_PIXELS',
            'SSPP_SW_PIX_EXT_C1C2_LR', 'SSPP_SW_PIX_EXT_C1C2_TB', 'SSPP_SW_PIX_EXT_C1C2_REQ_PIXELS', 'SSPP_SW_PIX_EXT_C3_LR', 'SSPP_SW_PIX_EXT_C3_TB',
            'SSPP_SW_PIX_EXT_C3_REQ_PIXELS', 'SSPP_TRAFFIC_SHAPER', 'SSPP_CDP_CNTL', 'SSPP_TRAFFIC_SHAPER_PREFILL', 'SSPP_MULTIRECT_OPMODE')
settings = [define('sspp', name) for name in SETTINGS]
# Two mixers side by side are joined by their merge block in the mode Linux calls BLEND_3D_H_ROW_INT; the word is Linux's
# dpu_hw_merge_3d_setup_3d_mode: bit 0 and the mode less one above it.
modes = [x.strip().split(' ')[0] for x in one(r'enum dpu_3d_blend_mode \{(.*?)\};', 'mdss').split(',') if x.strip()]
if modes[0] != 'BLEND_3D_NONE' or 'BLEND_3D_H_ROW_INT' not in modes or 'data = BIT(0) | ((mode_3d - 1) << 1);' not in text['merge']:
    sys.exit('the merge block\'s modes are not as they were read')
side = 1 | (modes.index('BLEND_3D_H_ROW_INT') - 1) << 1
# Where the display processor says that an interface ran out of pixels: its first status word, and the port's interface's bit in it.
under = one(r'\.name = "intf_' + str(interface(1)[0]) + r'",.*?\.intr_underrun = DPU_IRQ_IDX\((\w+), (\d+)\),', 'catalog')
if under[0] != 'MDP_SSPP_TOP0_INTR':
    sys.exit('the interface\'s underrun is no longer in the first status word')
# The display processor's own clock in the display clock block: its source's settings word, and the PLL it is divided from (read only).
core = one(r'static struct clk_rcg2 disp_cc_mdss_mdp_clk_src = \{\s*\.cmd_rcgr = (0x[0-9a-fA-F]+),', 'clocks')
pll = one(r'static struct clk_alpha_pll disp_cc_pll0 = \{\s*\.offset = (0x[0-9a-fA-F]+),', 'clocks')
if not re.search(r'F\(\d+, P_DISP_CC_PLL0_OUT_MAIN, 3, 0, 0\),\s*\{ \}\s*\};\s*static struct clk_rcg2 disp_cc_mdss_mdp_clk_src', text['clocks']):
    sys.exit('the display processor\'s clock is no longer a third of its PLL')
reserved = one(r'\n\t+cdsp_mem: cdsp@([0-9a-f]+) \{\s*reg = <0x0 (0x[0-9a-f]+) 0x0 (0x[0-9a-f]+)>;\s*no-map;', 'soc')
if int(reserved[0], 16) != int(reserved[1], 16):
    sys.exit('the compute processor\'s region is not where its name says')


def row(values):
    return '{' + ', '.join(f'0x{v:x}' for v in values) + '}'


lines = ['// SPDX-License-Identifier: GPL-2.0-only', '// Generated by tools/gen-surface-dpu-tables.py. Do not edit.', '// Sources, all of Linux:']
lines += [f'//   {FILES[k]} sha256 {hashlib.sha256(text[k].encode()).hexdigest()}' for k in FILES]
lines += ['#pragma once', '#include <stdint.h>', '', 'namespace surfaceDpu {',
          '// The display processor\'s blocks, as offsets in it (mdss_mdp).',
          f'constexpr uint32_t kCtl[{len(ctl)}] = {row(ctl)};                 // control paths',
          f'constexpr uint32_t kMixer[{len(mixer)}] = {row(mixer)};               // layer mixers',
          f'constexpr uint8_t kMixerPingPong[{len(mixer)}] = {row(int(p) for _, _, p in pairs)};          // each mixer\'s ping-pong',
          f'constexpr uint8_t kMixerPartner[{len(mixer)}] = {row(int(p) for _, p, _ in pairs)};           // the mixer it is paired with for a wide picture',
          f'constexpr uint32_t kPingPong[{len(pingpong)}] = {row(pingpong)};',
          f'constexpr uint8_t kPingPongMerge[{len(pingpong)}] = {row(int(m) for _, m in merges)};          // each ping-pong\'s merge block',
          f'constexpr uint32_t kMerge[{len(merge)}] = {row(merge)};',
          f'constexpr uint32_t kMixerWidth = {define("common", "DEFAULT_DPU_OUTPUT_LINE_WIDTH")};                          // the widest picture one mixer makes',
          f'constexpr uint32_t kMixerStage[{len(stage)}] = {row(stage)};          // the mixer\'s blend stages',
          f'constexpr uint8_t kMixerFlush[{len(mixer)}] = {row(flush[n] for n in range(len(mixer)))};             // each mixer\'s bit in CTL_FLUSH',
          f'constexpr uint8_t kMixerActive[{len(mixer)}] = {row(active[:len(mixer)])};            // and in CTL_LAYER_ACTIVE']
for controller, what in ((1, 'the port without the system disk'), (0, 'the port with the system disk'), (3, 'the built-in panel: never written')):
    n, base = interface(controller)
    lines.append(f'constexpr uint32_t kInterface{controller} = 0x{base:x}, kInterface{controller}Number = {n};      // the timing interface of MSM_DP_CONTROLLER_{controller}, {what}')
for where, names in (('ctl', ('CTL_TOP', 'CTL_FLUSH', 'CTL_START', 'CTL_MERGE_3D_ACTIVE', 'CTL_DSC_ACTIVE', 'CTL_WB_ACTIVE', 'CTL_CWB_ACTIVE', 'CTL_INTF_ACTIVE',
                              'CTL_CDM_ACTIVE', 'CTL_FETCH_PIPE_ACTIVE', 'CTL_MERGE_3D_FLUSH', 'CTL_INTF_FLUSH', 'CTL_PIPE_ACTIVE', 'CTL_LAYER_ACTIVE',
                              'CTL_INTF_MASTER', 'CTL_FLUSH_MASK_CTL', 'CTL_DEFAULT_GROUP_ID', 'INTF_IDX', 'MERGE_3D_IDX')),
                     ('lm', ('LM_OP_MODE', 'LM_OUT_SIZE', 'LM_BG_SRC_SEL_V12', 'LM_BG_SRC_SEL_V12_RESET_VALUE', 'LM_BORDER_COLOR_0_V12', 'LM_BORDER_COLOR_1_V12',
                             'LM_BLEND0_FG_SRC_SEL_V12')),
                     ('intf', ('INTF_TIMING_ENGINE_EN', 'INTF_CONFIG', 'INTF_HSYNC_CTL', 'INTF_VSYNC_PERIOD_F0', 'INTF_VSYNC_PULSE_WIDTH_F0', 'INTF_DISPLAY_V_START_F0',
                               'INTF_DISPLAY_V_END_F0', 'INTF_ACTIVE_V_START_F0', 'INTF_ACTIVE_V_END_F0', 'INTF_DISPLAY_HCTL', 'INTF_ACTIVE_HCTL', 'INTF_BORDER_COLOR',
                               'INTF_UNDERFLOW_COLOR', 'INTF_HSYNC_SKEW', 'INTF_POLARITY_CTL', 'INTF_CONFIG2', 'INTF_DISPLAY_DATA_HCTL', 'INTF_ACTIVE_DATA_HCTL',
                               'INTF_PANEL_FORMAT', 'INTF_FRAME_LINE_COUNT_EN', 'INTF_FRAME_COUNT', 'INTF_LINE_COUNT', 'INTF_TPG_ENABLE', 'INTF_MUX', 'INTF_STATUS',
                               'INTF_CFG_ACTIVE_H_EN', 'INTF_CFG_ACTIVE_V_EN', 'INTF_CFG2_DATABUS_WIDEN', 'INTF_CFG2_DATA_HCTL_EN'))):
    for name in names:
        lines.append(f'constexpr uint32_t k{name.title().replace("_", "")} = 0x{define(where, name):x};      // {name}')
lines += ['// The picture pipes (sspp_0 and on, in the catalog\'s order): where, 1 for a VIG pipe and 0 for a DMA pipe, its number among its kind, its bit in',
          '// CTL_PIPE_ACTIVE and CTL_FETCH_PIPE_ACTIVE, its bit in CTL_FLUSH.',
          f'constexpr uint32_t kPipe[{len(pipe_rows)}] = {row(r[0] for r in pipe_rows)};',
          f'constexpr uint8_t kPipeVig[{len(pipe_rows)}] = {row(r[1] for r in pipe_rows)};',
          f'constexpr uint8_t kPipeNumber[{len(pipe_rows)}] = {row(r[2] for r in pipe_rows)};',
          f'constexpr uint8_t kPipeActive[{len(pipe_rows)}] = {row(r[3] for r in pipe_rows)};',
          f'constexpr uint8_t kPipeFlush[{len(pipe_rows)}] = {row(r[4] for r in pipe_rows)};',
          '// A pipe\'s settings, each a register Linux\'s driver sets for a picture (dpu_hw_sspp.c), in the order of: ' + ', '.join(n[5:] for n in SETTINGS[:4]) + ' ...',
          f'constexpr uint16_t kPipeSettings[{len(settings)}] = {row(settings)};',
          f'constexpr uint32_t kVigScaler = {vig[0]}, kVigColour = {vig[1]};      // a VIG pipe\'s scaler and colour conversion (_VIG_SBLK)']
for where, names in (('sspp', ('SSPP_SRC_SIZE', 'SSPP_SRC_XY', 'SSPP_OUT_SIZE', 'SSPP_OUT_XY', 'SSPP_SRC0_ADDR', 'SSPP_SRC_YSTRIDE0', 'SSPP_SRC_FORMAT', 'SSPP_SRC_UNPACK_PATTERN',
                               'SSPP_SRC_OP_MODE', 'SSPP_SRC_ADDR_SW_STATUS', 'SSPP_UBWC_ERROR_STATUS', 'SSPP_MULTIRECT_OPMODE', 'SSPP_VIG_CSC_10_OP_MODE')),
                     ('util', ('QSEED3_OP_MODE',)), ('merge', ('MERGE_3D_MUX', 'MERGE_3D_MODE')), ('lm', ('LM_BLEND0_OP', 'LM_BLEND0_CONST_ALPHA_V12'))):
    for name in names:
        lines.append(f'constexpr uint32_t k{name.title().replace("_", "")} = 0x{define(where, name):x};      // {name}')
lines += [f'constexpr uint32_t kTopStatus = 0x{define("hwio", "INTR_STATUS"):x}, kInterface1Underrun = {under[1]};      // INTR_STATUS, and in it the bit that says this port\'s interface ran out of pixels (read only here)']
lines += [f'constexpr uint32_t kCoreClock = {core}, kCorePll = {pll};      // in the display clock block: disp_cc_mdss_mdp_clk_src (a third of disp_cc_pll0 at every rate Linux has) and that PLL']
lines += [f'constexpr uint32_t kMergeSideBySide = 0x{side:x};      // MERGE_3D_MODE for two mixers side by side (BLEND_3D_H_ROW_INT)']
lines += [f'// Memory the SoC\'s map keeps for the compute processor\'s firmware (glymur.dtsi, cdsp_mem), which nothing on this port loads.',
          f'constexpr uint64_t kSpare = {reserved[1]}, kSpareBytes = {reserved[2]};']
lines += [f'// The display block\'s stream at the I/O memory unit (glymur.dtsi, mdss: iommus = <&apps_smmu {stream[0]} {stream[1]}>).',
          f'constexpr uint64_t kUnit = 0x{unit};', f'constexpr uint32_t kStream = {stream[0]}, kStreamIgnored = {stream[1]};', '}  // namespace surfaceDpu', '']
out.write_text('\n'.join(lines))
print(f'{out}: {len(lines)} lines')
