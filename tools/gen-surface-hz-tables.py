#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate package/yoga-usb/SurfaceHzTables.h from Linux: what has to be written for the built-in screen to run at 90 Hz in place of 60.

    gen-surface-hz-tables.py <linux source tree> <out.h>

Two kinds of numbers. Register numbers, each found by the name Linux gives it. And how the panel's link packs the pixels (its transfer
units), which Linux works out with an algorithm of its own (dp_ctrl.c): that part of the file is compiled here as it is, on the building
machine, and asked for the panel's two timings (its own list, read on the device in boot 46); only the resulting six words are written
out. The script stops when a file no longer has the shape it expects. The output records the SHA-256 of every file read and carries
their licence (GPL-2.0-only): the owner's decision of 2026-12-28 (AGENTS.md), which names the built-in screen's controller.
"""
import hashlib
import re
import subprocess
import sys
import tempfile
from pathlib import Path

tree, out = Path(sys.argv[1]), Path(sys.argv[2])
FILES = {'dp': 'drivers/gpu/drm/msm/dp/dp_reg.h', 'ctrl': 'drivers/gpu/drm/msm/dp/dp_ctrl.c', 'rcg': 'drivers/clk/qcom/clk-rcg2.c',
         'pll': 'drivers/clk/qcom/clk-alpha-pll.c', 'fixed': 'include/drm/drm_fixed.h',
         'hwio': 'drivers/gpu/drm/msm/disp/dpu1/dpu_hwio.h', 'pipe': 'drivers/gpu/drm/msm/disp/dpu1/dpu_hw_sspp.c', 'intf': 'drivers/gpu/drm/msm/disp/dpu1/dpu_hw_intf.c',
         'chip': 'drivers/gpu/drm/msm/disp/dpu1/catalog/dpu_12_2_glymur.h', 'ctl': 'drivers/gpu/drm/msm/disp/dpu1/dpu_hw_ctl.c'}
text = {k: (tree / v).read_text() for k, v in FILES.items()}
PANEL = {60: 213460, 90: 320190}                            # kHz of pixels; 2196 of 2356 pixels a line in both
FOUND = {'m': 2938, 'of': 18581, 'lines': 1510}             # the pixel clock's divider as the firmware leaves it (boots 46 to 51): M of N, of five times the link's 270 MHz
# Timings to tell apart what the panel does not take (kern.surface_hz=94). The seven of build 1621796 changed several things at once and
# every one but the firmware's own came out wrong on the machine, so these start from the firmware's own and change one thing each:
# the divider's M; the lines of a frame (more than 1510: the rest after the picture); what the link is told of the clock, in thousandths
# of what is true; whether the panel is told that the timing may vary; and the units: 'found' the firmware's, 'linux' the algorithm's,
# 'first' those of its first pass (before its search for two alternating fillings), or three words written out.
PROBES = [(2938, 1510, 1000, 0, 'found', 0, 'the firmware\'s own'),
          (2938, 1510, 1500, 0, 'found', 0, 'only: the link told the clock of 90 Hz while the pixels come as for 60'),
          (2938, 1510, 1000, 0, 'found', 1, 'only: the clock\'s ratio measured by the sender itself, not told'),
          (3020, 1510, 1000, 1, 'linux', 0, 'the clock 2.8 % faster: less than the blanking of a frame (46 of 1510 lines, 3.05 %)'),
          (3041, 1510, 1000, 1, 'linux', 0, 'the clock 3.5 % faster: more than that'),
          (4407, 1510, 1000, 0, 'linux', 0, '90 Hz as before'),
          (4407, 1510, 667, 0, 'linux', 0, '90 Hz, the link told the clock of 60'),
          (4407, 1510, 1000, 0, 'linux', 1, '90 Hz, the ratio measured by the sender'),
          (4407, 1510, 1000, 0, 'linux', 2, '90 Hz, the panel asleep for 0.3 s before'),
          (2938, 1510, 1000, 0, 'found', 3, 'only: the panel asleep and the link dark for 0.3 s before'),
          (4407, 1510, 1000, 0, 'linux', 3, '90 Hz, the panel asleep and the link dark before')]
LINK = {'lclk': 270, 'hactive': 2196, 'hporch': 160, 'nlanes': 4, 'bpp': 24}


def one(pattern, where, flags=re.S):
    found = re.findall(pattern, text[where], flags)
    if len(found) != 1:
        sys.exit(f'{FILES[where]}: {len(found)} matches for {pattern}')
    return found[0]


def define(where, name):
    value = one(r'^#define\s+' + name + r'\s+(\(?0x[0-9a-fA-F]+\)?|\d+|BIT\(\d+\))', where, re.M)
    return 1 << int(value[4:-1]) if value.startswith('BIT') else int(value.strip('()'), 0)


def function(name):                                         # a whole function, as it stands
    return one(r'\n(static [^\n;]*\b' + name + r'\([^;{]*\)\n\{.*?\n\}\n)', 'ctrl')


def transfer_units(clocks, plain=False):
    inputs = one(r'\n(struct msm_dp_tu_calc_input \{.*?\n\};)', 'ctrl')
    table = one(r'\n(struct msm_dp_vc_tu_mapping_table \{.*?\n\};)', 'ctrl')
    state = one(r'\n(struct tu_algo_data \{.*?\n\};)', 'ctrl')
    if 'valid_boundary |= (tu_calc_table.delay_start_link << 16);' not in text['ctrl'] or 'valid_boundary2 |= (tu_calc_table.lower_boundary_count << 20);' not in text['ctrl']:
        sys.exit('dp_ctrl.c packs the transfer units another way')
    fixed = '\n'.join(line for line in text['fixed'].splitlines() if not line.startswith('#include'))
    source = '''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <limits.h>
typedef int64_t s64; typedef uint64_t u64, __u64; typedef uint32_t u32; typedef int32_t s32; typedef uint16_t u16; typedef uint8_t u8; typedef unsigned uint;
#define div64_s64(a, b) ((s64)(a) / (s64)(b))
#define div64_u64(a, b) ((u64)(a) / (u64)(b))
#define div_s64(a, b) ((s64)(a) / (s64)(b))
#define do_div(n, b) ({ u32 r_ = (n) % (b); (n) /= (b); r_; })
#define lower_32_bits(n) ((u32)((n) & 0xffffffff))
#define upper_32_bits(n) ((u32)((u64)(n) >> 32))
#define abs64(x) llabs(x)
#define BIT_ULL(n) (1ULL << (n))
#define WARN_ON(x) (x)
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define max_t(t, a, b) ((t)(a) > (t)(b) ? (t)(a) : (t)(b))
#define kzalloc(size, how) calloc(1, size)
#define kzalloc_obj(what, ...) calloc(1, sizeof(what))
#define kfree free
#define GFP_KERNEL 0
#define DRM_DEBUG_DP(...) do {} while (0)
#define drm_dbg_dp(...) do {} while (0)
#define pr_info(...) do {} while (0)
static inline u64 div64_u64_rem(u64 a, u64 b, u64 *rest) { *rest = a % b; return a / b; }
static inline unsigned fls64(u64 v) { return v ? 64 - __builtin_clzll(v) : 0; }
struct msm_dp_ctrl_private { void *drm_dev; };
''' + '\n'.join([fixed, inputs, table, state, '']) + ''.join(function(n) for n in ('_tu_param_compare', 'msm_dp_panel_update_tu_timings', '_tu_valid_boundary_calc', '_dp_ctrl_calc_tu')) + '''
int main(int argc, char **argv)
{
    struct msm_dp_ctrl_private ctrl = {0};
    struct msm_dp_tu_calc_input in = {.lclk = %(lclk)d, .hactive = %(hactive)d, .hporch = %(hporch)d, .nlanes = %(nlanes)d, .bpp = %(bpp)d, .pixel_enc = 444, .compress_ratio = 100};
    for (int i = 1; i < argc; i++) {
        struct msm_dp_vc_tu_mapping_table t;
        memset(&t, 0, sizeof t);
        in.pclk_khz = strtoull(argv[i], 0, 10);
        _dp_ctrl_calc_tu(&ctrl, &in, &t);
        printf("%%u %%u %%u\\n", t.valid_boundary_link | (unsigned)t.delay_start_link << 16, t.tu_size_minus1,
               (unsigned)t.boundary_moderation_en | (unsigned)t.valid_lower_boundary_link << 1 | (unsigned)t.upper_boundary_count << 16 | (unsigned)t.lower_boundary_count << 20);
    }
    return 0;
}
''' % LINK
    if plain:                                               # the first pass alone: the search that follows it is not entered
        search = 'if ((tu->diff_abs_fp != 0 &&'
        if source.count(search) != 1:
            sys.exit('dp_ctrl.c enters its search another way')
        source = source.replace(search, 'if (0 && (tu->diff_abs_fp != 0 &&')
    with tempfile.TemporaryDirectory() as work:
        (Path(work) / 'tu.c').write_text(source)
        subprocess.run(['cc', '-std=gnu11', '-O1', '-w', '-Werror=implicit-function-declaration', '-o', f'{work}/tu', f'{work}/tu.c'], check=True)
        lines = subprocess.run([f'{work}/tu', *(str(k) for k in clocks)], check=True, capture_output=True, text=True).stdout.split('\n')
    return {khz: tuple(int(v) for v in line.split()) for khz, line in zip(clocks, lines)}


def fitting(found):                                         # sanity: what goes in a unit is what the timing needs, and no less
    for khz, (boundary, size, second) in found.items():
        need = (size + 1) * khz * LINK['bpp'] / 8 / (LINK['lclk'] * 1000 * LINK['nlanes'])
        most, alternating = boundary & 0xff, second & 1
        up, low = (second >> 16 & 0xf, second >> 20 & 0xf) if alternating else (1, 0)
        mean = (up * most + low * (most - 1)) / (up + low)
        if alternating and (second >> 1 & 0x7f) != most - 1 or not alternating and second:
            sys.exit(f'{khz} kHz: {boundary:#x} {size:#x} {second:#x}: the second word is not of the shape expected')
        if not (size in range(31, 64) and need <= mean <= size + 1 and most - need < 1.01 and (boundary >> 16) in range(1, LINK['hporch'] * LINK['lclk'] * 1000 // khz)):
            sys.exit(f'{khz} kHz: {boundary:#x} {size:#x} {second:#x} does not fit the timing ({need:.2f} of {size + 1})')
    return found


pixels = lambda m: round(LINK['lclk'] * 5000 * m / FOUND['of'])     # kHz
if pixels(FOUND['m']) != PANEL[60] or pixels(FOUND['m'] * 3 // 2) != PANEL[90]:
    sys.exit('the divider found does not make the panel\'s clocks')
units = {hz: u for hz, u in zip(PANEL, fitting(transfer_units(PANEL.values())).values())}
searched = fitting(transfer_units(sorted({pixels(m) for m, *_, kind, _, _ in PROBES if kind == 'linux'} | set(PANEL.values()))))
first = fitting(transfer_units(sorted({pixels(m) for m, *_, kind, _, _ in PROBES if kind == 'first'}), plain=True)) if any(p[4] == 'first' for p in PROBES) else {}
if searched[PANEL[60]] != units[60] or searched[PANEL[90]] != units[90] or any(u[2] for u in first.values()):
    sys.exit('the probes\' units are not what they are meant to be')
fitting({pixels(m): units[60] for m, *_, kind, _, _ in PROBES if kind == 'found'})     # the firmware's still fit a clock moved that little
taycan = one(r'\[CLK_ALPHA_PLL_TYPE_TAYCAN_ELU\] = \{(.*?)\n\t\}', 'pll')
offset = lambda name: int(re.search(r'\[' + name + r'\] = (0x[0-9a-f]+)', taycan).group(1), 16)

screen = one(r'\.name = "intf_5", \.id = INTF_5,(.*?)\n\t\}', 'chip')   # the interface of the built-in screen's controller
if 'MSM_DP_CONTROLLER_3' not in screen:
    sys.exit('the built-in screen is on another interface')
note = lambda name: 1 << int(re.search(r'\.intr_' + name + r' = DPU_IRQ_IDX\(MDP_SSPP_TOP0_INTR, (\d+)\)', screen).group(1))

rows = [('kDpStatus2', define('dp', 'REG_DP_INTR_STATUS2'), 'REG_DP_INTR_STATUS2'),
        ('kDpVideoReady', define('dp', 'DP_INTR_READY_FOR_VIDEO'), 'DP_INTR_READY_FOR_VIDEO; its acknowledgement is one bit up, its mask two'),
        ('kDpIdleSent', define('dp', 'DP_INTR_IDLE_PATTERN_SENT'), 'DP_INTR_IDLE_PATTERN_SENT'),
        ('kDpState', 0x1000 + define('dp', 'REG_DP_STATE_CTRL'), 'REG_DP_STATE_CTRL, in the controller\'s link block, as the ones below'),
        ('kDpSendVideo', define('dp', 'DP_STATE_CTRL_SEND_VIDEO'), 'DP_STATE_CTRL_SEND_VIDEO'),
        ('kDpPushIdle', define('dp', 'DP_STATE_CTRL_PUSH_IDLE'), 'DP_STATE_CTRL_PUSH_IDLE'),
        ('kDpBoundary', 0x1000 + define('dp', 'REG_DP_VALID_BOUNDARY'), 'REG_DP_VALID_BOUNDARY'),
        ('kDpBoundary2', 0x1000 + define('dp', 'REG_DP_VALID_BOUNDARY_2'), 'REG_DP_VALID_BOUNDARY_2'),
        ('kDpReady', 0x1000 + define('dp', 'REG_DP_MAINLINK_READY'), 'REG_DP_MAINLINK_READY'),
        ('kDpUnit', 0x1000 + define('dp', 'REG_DP_TU'), 'REG_DP_TU'),
        ('kDpLinkReset', define('dp', 'DP_MAINLINK_CTRL_RESET'), 'DP_MAINLINK_CTRL_RESET, in kDpMainLink'),
        ('kDpLinkOn', define('dp', 'DP_MAINLINK_CTRL_ENABLE') | define('dp', 'DP_MAINLINK_FB_BOUNDARY_SEL'), 'DP_MAINLINK_CTRL_ENABLE and DP_MAINLINK_FB_BOUNDARY_SEL'),
        ('kDpClockTold', define('dp', 'DP_CONFIGURATION_CTRL_SYNC_ASYNC_CLK') | define('dp', 'DP_CONFIGURATION_CTRL_STATIC_DYNAMIC_CN'), 'DP_CONFIGURATION_CTRL_SYNC_ASYNC_CLK and _STATIC_DYNAMIC_CN, in kDpSetup: the pixel clock is tied to the link\'s and its ratio is the one written'),
        ('kDpPattern1', define('dp', 'DP_STATE_CTRL_LINK_TRAINING_PATTERN1'), 'DP_STATE_CTRL_LINK_TRAINING_PATTERN1, in kDpState'),
        ('kDpPattern4', define('dp', 'DP_STATE_CTRL_LINK_TRAINING_PATTERN4'), 'DP_STATE_CTRL_LINK_TRAINING_PATTERN4'),
        ('kDpPatternOut', define('dp', 'DP_MAINLINK_READY_LINK_TRAINING_SHIFT'), 'DP_MAINLINK_READY_LINK_TRAINING_SHIFT: in kDpReady the pattern\'s bit this much higher says that it is going out'),
        ('kSourceUpdate', define('rcg', 'CMD_UPDATE'), 'CMD_UPDATE, in a clock source\'s first word'),
        ('kSourceM', define('rcg', 'M_REG'), 'M_REG'), ('kSourceN', define('rcg', 'N_REG'), 'N_REG'), ('kSourceD', define('rcg', 'D_REG'), 'D_REG'),
        ('kPllL', offset('PLL_OFF_L_VAL'), 'PLL_OFF_L_VAL of the display block\'s own oscillator (Taycan), which is at the start of its clock block'),
        ('kPllAlpha', offset('PLL_OFF_ALPHA_VAL'), 'PLL_OFF_ALPHA_VAL, in 1/65536'),
        ('kNotes', define('hwio', 'INTR_STATUS'), 'INTR_STATUS, of the display block'),
        ('kNotesClear', define('hwio', 'INTR_CLEAR'), 'INTR_CLEAR'),
        ('kNoteUnderrun', note('underrun'), 'intr_underrun of INTF_5, the built-in screen\'s: a line was due and its pixels were not there'),
        ('kNoteFrame', note('vsync'), 'intr_vsync of INTF_5'),
        ('kIntfUnderrunColour', define('intf', 'INTF_UNDERFLOW_COLOR'), 'INTF_UNDERFLOW_COLOR'),
        ('kIntfFetch', define('intf', 'INTF_PROG_FETCH_START'), 'INTF_PROG_FETCH_START'),
        ('kPipeDanger', define('pipe', 'SSPP_DANGER_LUT'), 'SSPP_DANGER_LUT'), ('kPipeSafe', define('pipe', 'SSPP_SAFE_LUT'), 'SSPP_SAFE_LUT'),
        ('kPipeOrder', define('pipe', 'SSPP_CREQ_LUT_0'), 'SSPP_CREQ_LUT_0, and _1 behind it'), ('kPipeOrderHow', define('pipe', 'SSPP_QOS_CTRL'), 'SSPP_QOS_CTRL'),
        ('kCtlFlush', define('ctl', 'CTL_FLUSH'), 'CTL_FLUSH, of a path: which blocks take up what was written for them at the next frame'),
        ('kCtlFlushIntf', 1 << define('ctl', 'INTF_IDX'), 'INTF_IDX in it: the timing interfaces named in CTL_INTF_FLUSH'),
        ('kCtlIntfFlush', define('ctl', 'CTL_INTF_FLUSH'), 'CTL_INTF_FLUSH'),
        ('kCtlScreen', 1 << 5, 'INTF_5 in CTL_INTF_FLUSH and CTL_INTF_ACTIVE (BIT(intf - INTF_0)), the built-in screen\'s'),
        ('kFoundM', FOUND['m'], 'the pixel clock\'s divider as the firmware leaves it, which the probes below are worked out for'),
        ('kFoundOf', FOUND['of'], 'and what it divides by')]
if 'ctx->pending_intf_flush_mask |= BIT(intf - INTF_0);' not in text['ctl'] or 'DPU_REG_WRITE(&ctx->hw, CTL_FLUSH, ctx->pending_flush_mask);' not in text['ctl']:
    sys.exit('dpu_hw_ctl.c flushes a timing interface another way')
sums = '\n'.join(f'//   {FILES[k]} sha256 {hashlib.sha256(text[k].encode()).hexdigest()}' for k in FILES)
body = '\n'.join(f'constexpr uint32_t {n} = {v:#x};'.ljust(56) + f'// {w}' for n, v, w in rows)
lines = '\n'.join(f'constexpr Units kUnits{hz} = {{{b:#x}, {s:#x}, {t:#x}}};'.ljust(56) + f'// {PANEL[hz]} kHz' for hz, (b, s, t) in units.items())
probes = []
for m, down, told, vary, kind, how, what in PROBES:
    khz = pixels(m)
    b, s, t = units[60] if kind == 'found' else searched[khz] if kind == 'linux' else first[khz] if kind == 'first' else kind
    hz = khz * 1000 / (2356 * down)
    probes.append(f'    {{{m}, {down}, {khz}, {told}, {vary}, {how}, {{{b:#x}, {s:#x}, {t:#x}}}}},'.ljust(68) + f'// {what}: {hz:.2f} Hz, {khz * LINK["bpp"] / 8 / (LINK["lclk"] * 10 * LINK["nlanes"]):.1f} % of the link')
probes = '\n'.join(probes)
out.write_text(f'''// SPDX-License-Identifier: GPL-2.0-only
// Generated by tools/gen-surface-hz-tables.py. Do not edit.
// Sources, all of Linux:
{sums}
#pragma once
#include <stdint.h>

namespace surfaceHz {{
{body}
// How the panel's link (four lanes of 2.7 Gbit/s, 24 bits a pixel) packs the pixels: the words for kDpBoundary, kDpUnit and kDpBoundary2,
// worked out by Linux's own algorithm for the panel's two timings.
struct Units {{ uint32_t boundary, unit, boundary2; }};
{lines}
// Timings to tell apart what the panel does not take, each one thing away from the firmware's own: the divider's M, the lines of a frame
// (more than 1510: the rest after the picture), the pixel clock in kHz, what the link is told of that clock in thousandths of the truth,
// whether the panel is told that the timing may vary, how the change is made (0 as ever; 1 the sender measures the clock's ratio itself
// and says so; 2 the panel is told to sleep for 0.3 s first; 3 that, and the link's sender off for that time), and the units.
struct Probe {{ uint32_t m, lines, khz, told, vary, how; Units units; }};
constexpr Probe kProbes[] = {{
{probes}
}};
}}  // namespace surfaceHz
''')
print(f'{out}: {len(rows)} registers, transfer units {units}, {len(PROBES)} probes')
