#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""patches/xnu/surface-compressor-fit.patch: the sizing code of the patch itself, compiled here, with the figures of boots 27 to 30."""
import os
from pathlib import Path
import subprocess
import tempfile

patch = (Path(__file__).resolve().parents[1] / 'patches/xnu/surface-compressor-fit.patch').read_text()
parts = {p.split('\n', 1)[0].split(' b/')[1]: p for p in patch.split('diff --git ')[1:]}


def added(name):
    return '\n'.join(l[1:] for l in parts[name].splitlines() if l.startswith('+') and not l.startswith('+++'))


code = added('osfmk/vm/vm_compressor.c')
start, end = code.index('static uint64_t vm_compressor_kva_budget'), code.index('	/* A second call')
assert 'vm_compressor_apply_kva_budget();' in code[end:]
MAIN = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "policy.h"
typedef uint64_t vm_map_size_t; typedef uint64_t vm_size_t;
union c_segu { void *a; uintptr_t b; };
#define CONFIG_FREEZE 1
#define PAGE_SIZE 4096
#define __startup_func
#define kernel_map 0
#define VM_MAP_PAGE_SIZE(m) 4096ull
#define VM_MAP_PAGE_MASK(m) 4095ull
#define vm_map_round_page(x, m) (((x) + (m)) & ~(m))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define G (1ull << 30)
static uint32_t vm_compression_limit, c_segments_limit, c_segments_incore_limit, c_segments_nearing_limit, compressor_pool_multiplier = 1;
static uint32_t c_segment_pages_compressed_limit, c_segment_pages_compressed_nearing_limit, c_seg_bufsize = 256 << 10, c_seg_allocsize = (256 << 10) + 4096;
static uint64_t max_mem, compressor_size, compressor_pool_size, c_buffers_size;
#define printf(...) (void)0
CODE
#undef printf
static void kernel_sizing(uint64_t memory, uint64_t swap) {      /* vm_compressor_set_size(), small layout with CONFIG_FREEZE */
    max_mem = memory;
    compressor_pool_size = vm_compression_limit ? vm_compression_limit * 4096ull : memory;
    c_segments_incore_limit = (uint32_t)(compressor_pool_size / c_seg_allocsize);
    c_segments_limit = c_segments_incore_limit + (uint32_t)(swap / c_seg_allocsize);
    c_buffers_size = (uint64_t)c_seg_allocsize * c_segments_limit;
    compressor_size = vm_compressor_kva_total_size(c_segments_limit, c_seg_allocsize, 8, c_seg_bufsize, 4096);
    vm_compressor_apply_kva_budget();
}
static void holds(uint64_t budget) {     /* what vm_compressor_init() allocates inside the range must fit it */
    assert(compressor_size <= budget && compressor_size % 4096 == 0);
    assert(vm_map_round_page(8ull * c_segments_limit, 4095ull) + c_buffers_size + c_seg_bufsize <= compressor_size);
}
int main(void) {
    /* boots 27 and 30: what the other claims left, from the three ranges and the compressor's own */
    const uint64_t left6 = 11 * G + 3 * (3957ull << 20), left14 = 6 * G + 3 * (2883ull << 20), swap = 5 * G;
    kernel_sizing(6 * G, swap);
    uint64_t before = compressor_size;
    assert(vm_compressor_fit_kva(left6) == before && vm_compressor_kva_budget == 0);                       /* the everyday window: as it was */
    assert(vm_compressor_fit_kva(before) == before);
    vm_compression_limit = 262144; kernel_sizing(27 * G / 2, swap); before = compressor_size;
    assert(vm_compressor_fit_kva(left14) == before && before < 6 * G + (1 << 20)); vm_compression_limit = 0;    /* boot 30's argument: as it was */
    kernel_sizing(27 * G / 2, swap);
    assert(compressor_size > left14);                                                                     /* boot 28: refused */
    const uint32_t files = c_segments_limit - c_segments_incore_limit;
    vm_compressor_fit_kva(left14); holds(left14 / 2);
    assert(c_segments_limit - c_segments_incore_limit == files && c_segments_nearing_limit < c_segments_incore_limit);
    assert(c_segment_pages_compressed_limit == 27 * G / 2 / 4096 && compressor_pool_size > 2 * G);
    const uint64_t range = compressor_size, each = (left14 - range) / 3;
    assert(each > (2300ull << 20));
    printf("PASS: 14 GiB window: compressor %llu MiB, its pool %llu MiB, three ranges of %llu MiB; 6 GiB unchanged\n", (unsigned long long)range >> 20,
        (unsigned long long)compressor_pool_size >> 20, (unsigned long long)each >> 20);
    kernel_sizing(27 * G / 2, swap); assert(compressor_size == range);                                         /* the second sizing, app swap */
    kernel_sizing(27 * G / 2, 4 * G); assert(compressor_size <= range); holds(left14 / 2);
    for (uint64_t left = 10 * G + 600 * (1 << 20); left < 40 * G; left += 123457 * 4096ull) {
        vm_compressor_kva_budget = 0; kernel_sizing(27 * G / 2, swap); vm_compressor_fit_kva(left); holds(MAX(left / 2, 0)); }
    vm_compressor_kva_budget = 0; kernel_sizing(27 * G / 2, swap); before = compressor_size;
    assert(vm_compressor_fit_kva(8 * G) == before && c_segments_incore_limit);                               /* not even the swap files fit: left alone, the claim says so */
}
'''
with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    (work / 'policy.h').write_text(added('osfmk/vm/vm_compressor_kva_policy.h') + '\n')
    (work / 'main.c').write_text(MAIN.replace('CODE', code[start:end].rsplit('/* A second', 1)[0]))
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-fsanitize=undefined', str(work / 'main.c'), '-o', str(work / 'main')], check=True)
    subprocess.run([str(work / 'main')], check=True)
