#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The boot program's date arithmetic (tools/patch-darwinboot-el2.py, CLOCK) against Python's, and that rtc= is left out when the line is full."""
import datetime
import os
from pathlib import Path
import random
import runpy
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
clock = runpy.run_path(str(root / 'tools/patch-darwinboot-el2.py'))['CLOCK']
STUB = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define STATIC static
#define VOID void
typedef uint64_t UINT64; typedef int64_t INT64; typedef size_t UINTN; typedef char CHAR8;
typedef struct { uint16_t Year; uint8_t Month, Day, Hour, Minute, Second; int16_t TimeZone; } EFI_TIME;
static EFI_TIME given;
static int GetTimeStub(EFI_TIME *t, void *n) { (void)n; *t = given; return 0; }
static struct { struct { int (*GetTime)(EFI_TIME *, void *); } *RuntimeServices; } table, *gST = &table;
static uint64_t cntpct_el0 = 24000000, cntfrq_el0 = 1000000;
#define READ_SYSREG(x) x
#define EFI_ERROR(x) (x)
#define AsciiStrLen strlen
#define AsciiSPrint(to, size, text, value) snprintf(to, size, " rtc=%llu", (unsigned long long)(value))
'''
MAIN = r'''
int main(void) {
    __typeof__(*gST->RuntimeServices) rt = {GetTimeStub};
    gST->RuntimeServices = &rt;
    int y, mo, d, h, mi, s, z;
    while (scanf("%d %d %d %d %d %d %d", &y, &mo, &d, &h, &mi, &s, &z) == 7) { given = (EFI_TIME){y, mo, d, h, mi, s, z}; printf("%llu\n", (unsigned long long)SurfaceClock()); }
    char line[1024];
    given = (EFI_TIME){2026, 12, 22, 0, 0, 0, 0};
    memset(line, 'a', 1008); line[1008] = 0; SurfaceAddClock(line, sizeof line); printf("%zu\n", strlen(line));
    memset(line, 'a', 1009); line[1009] = 0; SurfaceAddClock(line, sizeof line); printf("%zu\n", strlen(line));
    return 0;
}
'''
cases = []
for n in range(4000):
    zone = random.choice((2047, 0, -480, 300))
    cases.append((datetime.datetime(2026, 1, 1) + datetime.timedelta(seconds=random.randrange(73 * 365 * 86400)), zone))
with tempfile.TemporaryDirectory() as temp:
    (Path(temp) / 'c.c').write_text(STUB + clock + MAIN)
    subprocess.run([os.environ.get('CC', 'cc'), '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers', str(Path(temp) / 'c.c'), '-o', temp + '/c'], check=True)
    out = subprocess.run([temp + '/c'], input=''.join(f'{t:%Y %m %d %H %M %S} {z}\n' for t, z in cases) + '1980 1 1 0 0 0 0\n', capture_output=True, text=True, check=True).stdout.split()
for (t, zone), got in zip(cases, out):
    assert int(got) == int((t - datetime.datetime(1970, 1, 1)).total_seconds()) + (0 if zone == 2047 else zone * 60) - 24, (t, zone, got)
assert out[len(cases):] == ['0', '1023', '1009'], out[len(cases):]
print(f'PASS: firmware clock, {len(cases)} dates')
