#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate package/yoga-usb/SurfaceDpTu.h: how a picture is packed into the DisplayPort link (transfer units), as Linux works it out.

    gen-surface-dp-tu.py <linux tree> <out.h>

The DisplayPort controller of this SoC wants three numbers for every picture and link (transfer unit size, valid boundary with its
start delay, and the second boundary's moderation). Linux works them out in drivers/gpu/drm/msm/dp/dp_ctrl.c (_dp_ctrl_calc_tu,
about 700 lines of fixed-point steps "without coding comments"); nothing shorter gives the same numbers for every case. So this
script does not copy the method: it takes those functions out of the driver, as they are, compiles them on this machine beside
include/drm/drm_fixed.h with a few stand-ins for the kernel's helpers, runs them for the pictures listed below and writes the
results down as a table. It stops when the driver no longer has the shape it expects. The output records the SHA-256 of both files.

The header carries the licence of the file its numbers come from (GPL-2.0-only): the owner's decision of 2026-12-23 for settings
that exist nowhere else, which names the external display.
"""
import hashlib
import re
import subprocess
import sys
import tempfile
from pathlib import Path

# pixel clock (kHz), active width, total width, then every link it is worked out for: (rate in units of 10 MHz as the driver counts, lanes).
# The first is the owner's display (Apple Studio Display over DisplayPort without compression: its preferred picture, build fc58fa2).
PICTURES = (
    (529190, 3840, 3920, ((540, 4), (810, 4), (810, 2))),
    # What else that display names (build 1cd2d8c). Its log gives their size, rate and pixel clock and not their blanking; each has one
    # total width that makes its rate come out whole: 2640 x 1500, 2000 x 1125, 2680 x 3000.
    (237600, 2560, 2640, ((540, 4), (540, 2), (270, 4), (810, 4))),
    (135000, 1920, 2000, ((540, 4), (540, 2), (270, 4), (270, 2), (162, 4), (810, 4))),
    (482400, 2560, 2680, ((540, 4), (810, 4))),
    (533250, 3840, 4000, ((540, 4), (810, 4), (810, 2))),      # 3840 x 2160 at 60 Hz, reduced blanking (CVT)
    (594000, 3840, 4400, ((540, 4), (810, 4), (810, 2))),      # 3840 x 2160 at 60 Hz (CTA)
    (297000, 3840, 4400, ((540, 4), (540, 2), (270, 4), (810, 4), (810, 2))),   # 3840 x 2160 at 30 Hz
    (241500, 2560, 2720, ((540, 4), (540, 2), (270, 4), (810, 2))),             # 2560 x 1440 at 60 Hz, reduced blanking
    (148500, 1920, 2200, ((540, 4), (540, 2), (270, 4), (270, 2), (162, 4), (810, 2))),   # 1920 x 1080 at 60 Hz (CTA)
    (138500, 1920, 2080, ((540, 4), (540, 2), (270, 4), (270, 2), (162, 4))),             # 1920 x 1080 at 60 Hz, reduced blanking
    (74250, 1280, 1650, ((540, 4), (540, 2), (270, 4), (270, 2), (162, 4), (162, 2), (162, 1))),   # 1280 x 720 at 60 Hz
    (25175, 640, 800, ((540, 4), (270, 4), (270, 2), (162, 4), (162, 2), (162, 1))),               # 640 x 480 at 60 Hz
)

SHIMS = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef int64_t s64; typedef uint64_t u64; typedef uint64_t __u64; typedef int64_t __s64; typedef uint32_t __u32; typedef uint32_t u32; typedef int32_t s32; typedef uint16_t u16; typedef uint8_t u8; typedef unsigned int uint;
#define BIT(n) (1u << (n))
#define GFP_KERNEL 0
#define unlikely(x) (x)
#define lower_32_bits(n) ((u32)(n))
#define upper_32_bits(n) ((u32)((u64)(n) >> 32))
#define drm_dbg_dp(dev, ...) do { (void)(dev); } while (0)
#define pr_info(...) do { } while (0)
#define pr_err(...) do { } while (0)
#define DRM_ERROR(...) do { } while (0)
#define kzalloc(size, flags) calloc(1, size)
#define kzalloc_obj(what, ...) calloc(1, sizeof(what))
#define kfree(p) free(p)
#define abs(x) ((x) < 0 ? -(x) : (x))
static inline s64 div64_s64(s64 a, s64 b) { return a / b; }
static inline s64 div_s64(s64 a, s32 b) { return a / b; }
static inline u64 div64_u64(u64 a, u64 b) { return a / b; }
static inline u64 div64_u64_rem(u64 a, u64 b, u64 *r) { *r = a % b; return a / b; }
static inline int fls64(u64 x) { return x ? 64 - __builtin_clzll(x) : 0; }
struct drm_device; struct device;
struct msm_dp_ctrl_private { struct drm_device *drm_dev; };
'''

MAIN = r'''
int main(int argc, char **argv)
{
    for (int n = 1; n + 5 <= argc; n += 5) {
        struct msm_dp_tu_calc_input in = {0};
        struct msm_dp_vc_tu_mapping_table out = {0};
        struct msm_dp_ctrl_private ctrl = {0};
        in.pclk_khz = strtoull(argv[n], 0, 10); in.hactive = strtoull(argv[n + 1], 0, 10);
        in.hporch = strtoull(argv[n + 2], 0, 10) - in.hactive; in.lclk = strtoull(argv[n + 3], 0, 10); in.nlanes = atoi(argv[n + 4]);
        in.bpp = 24; in.pixel_enc = 444; in.compress_ratio = 100;
        _dp_ctrl_calc_tu(&ctrl, &in, &out);
        printf("%u %u %u %u %u %u\n", out.tu_size_minus1, out.valid_boundary_link, out.delay_start_link, out.boundary_moderation_en ? 1u : 0u,
               out.valid_lower_boundary_link, (unsigned)(out.upper_boundary_count | out.lower_boundary_count << 8));
    }
    return 0;
}
'''


def main():
    tree, out = Path(sys.argv[1]), Path(sys.argv[2])
    driver = (tree / 'drivers/gpu/drm/msm/dp/dp_ctrl.c').read_text()
    fixed = (tree / 'include/drm/drm_fixed.h').read_text()
    try:
        types = driver[driver.index('struct msm_dp_tu_calc_input {'):driver.index('struct msm_dp_ctrl_private {')]
        algo = driver[driver.index('struct tu_algo_data {'):driver.index('static void msm_dp_ctrl_calc_tu_parameters(')]
    except ValueError:
        sys.exit('dp_ctrl.c: the transfer unit code is not where it was')
    if 'static void _dp_ctrl_calc_tu(struct msm_dp_ctrl_private *ctrl,' not in algo or algo.count('\nstatic ') != 4:
        sys.exit('dp_ctrl.c: the transfer unit code has another shape than expected')
    # The use the driver makes of the result: the three registers, as msm_dp_ctrl_setup_tr_unit puts them together.
    use = driver[driver.index('static void msm_dp_ctrl_setup_tr_unit('):driver.index('static int msm_dp_ctrl_wait4video_ready(')]
    for line in ('valid_boundary |= (tu_calc_table.delay_start_link << 16);', 'valid_boundary2 |= (tu_calc_table.valid_lower_boundary_link << 1);',
                 'valid_boundary2 |= (tu_calc_table.upper_boundary_count << 16);', 'valid_boundary2 |= (tu_calc_table.lower_boundary_count << 20);',
                 'valid_boundary2 |= BIT(0);', 'msm_dp_tu |= tu_calc_table.tu_size_minus1;'):
        if line not in use:
            sys.exit(f'dp_ctrl.c: msm_dp_ctrl_setup_tr_unit no longer has: {line}')
    fixed = re.sub(r'#include <linux/[a-z0-9_]+\.h>\n', '', fixed)
    with tempfile.TemporaryDirectory() as work:
        source = Path(work) / 'tu.c'
        source.write_text(SHIMS + fixed + types + algo + MAIN)
        built = subprocess.run(['cc', '-O1', '-w', '-o', str(Path(work) / 'tu'), str(source)], capture_output=True, text=True)
        if built.returncode:
            sys.exit('the transfer unit code does not compile here:\n' + built.stderr[:2000])
        # A link that cannot carry the picture (24 bits a pixel against eight of every ten bits on each lane) is left out.
        wanted = [(pclk, width, total, rate, lanes) for pclk, width, total, links in PICTURES for rate, lanes in links if pclk * 24 <= rate * 8000 * lanes]
        arguments = [str(v) for row in wanted for v in row]
        lines = subprocess.run([str(Path(work) / 'tu'), *arguments], capture_output=True, text=True, check=True).stdout.split('\n')
    text = ['// SPDX-License-Identifier: GPL-2.0-only', '// Generated by tools/gen-surface-dp-tu.py. Do not edit.',
            '// Source: Linux, _dp_ctrl_calc_tu of drivers/gpu/drm/msm/dp/dp_ctrl.c run for the pictures and links below (24 bits a pixel, no compression).',
            f'//   dp_ctrl.c sha256 {hashlib.sha256(driver.encode()).hexdigest()}',
            f'//   include/drm/drm_fixed.h sha256 {hashlib.sha256((tree / "include/drm/drm_fixed.h").read_bytes()).hexdigest()}', '#pragma once', '#include <stdint.h>', '',
            '// rate: the link rate in units of 10 MHz a lane (162, 270, 540, 810). tu: REG_DP_TU. boundary: REG_DP_VALID_BOUNDARY. second: REG_DP_VALID_BOUNDARY_2.',
            'struct SurfaceDpTuRow { uint32_t pixel_khz; uint16_t width, total, rate; uint8_t lanes; uint32_t tu, boundary, second; };', '']
    rows = []
    for (pclk, width, total, rate, lanes), line in zip(wanted, lines):
        tu, valid, delay, moderated, lower, counts = (int(v) for v in line.split())
        if not 31 <= tu <= 63 or not valid or valid > tu + 1:
            sys.exit(f'{pclk} kHz {width}/{total} at {rate} x {lanes}: not a usable result ({line})')
        second = moderated | lower << 1 | (counts & 255) << 16 | (counts >> 8) << 20
        rows.append(f'    {{{pclk}, {width}, {total}, {rate}, {lanes}, {tu:#04x}, {valid | delay << 16:#010x}, {second:#010x}}},')
    text += [f'static constexpr SurfaceDpTuRow kDpTu[{len(rows)}] = {{', *rows, '};']
    out.write_text('\n'.join(text) + '\n')
    print(f'{out}: {len(rows)} rows')


main()
