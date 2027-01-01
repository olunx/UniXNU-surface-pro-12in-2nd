/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-backlight.c package/yoga-usb/surface_backlight.c */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "surface_backlight.h"

/* An arbiter of version 8 with 16 channels and the power chip's blocks behind it. It refuses what the real one refuses, and it notes
 * every byte written to the chip: the test checks that nothing but the pulse width and the sync bit ever is. */
enum { kChannels = 16 };
static uint32_t version = 0x80000000u, map[kChannels], owner[kChannels], command[2][kChannels], data[2][kChannels], status[2][kChannels];
static uint8_t chip[256][256], written[256][256];
static uint64_t clock_us;
static unsigned silent, failing, forgetful, transfers;

static void run(unsigned window, unsigned channel)
{
    const uint32_t c = command[window][channel], block = map[channel] & 0x1fff, address = c >> 4 & 0xff, count = (c & 7) + 1;
    ++transfers;
    assert(block < 256 && count <= 4 && address + count <= 256);
    status[window][channel] = 0;
    if (silent) return;
    if (failing) { status[window][channel] = 1 | failing; return; }
    if (window == 0) {
        assert(c >> 27 == 1);                               /* read, long address */
        uint32_t v = 0;
        for (unsigned n = 0; n < count; ++n) v |= (uint32_t)chip[block][address + n] << (8 * n);
        data[0][channel] = v;
    } else {
        assert(c >> 27 == 0);                               /* write, long address */
        assert(!(owner[channel] & 7));                      /* the code must not try a channel that is not its own */
        for (unsigned n = 0; n < count; ++n) {
            if (!forgetful) chip[block][address + n] = (uint8_t)(data[1][channel] >> (8 * n));
            written[block][address + n] = 1;
        }
    }
    status[window][channel] = 1;
}

static uint32_t rd(void *context, unsigned window, uint32_t offset)
{
    (void)context;
    switch (window) {
    case SURFACE_SPMI_CORE: assert(offset == 0 || offset == 4); return offset ? kChannels : version;
    case SURFACE_SPMI_MAP: assert(offset < 4 * kChannels && offset % 4 == 0); return map[offset / 4];
    case SURFACE_SPMI_OWNER: assert(offset < 4 * kChannels && offset % 4 == 0); return owner[offset / 4];
    case SURFACE_SPMI_OBSERVER: {
        const unsigned channel = offset / 0x20, at = offset % 0x20;
        assert(channel < kChannels && (at == 0x08 || at == 0x18));
        clock_us += 7;
        return at == 0x08 ? status[0][channel] : data[0][channel];
    }
    case SURFACE_SPMI_CHANNELS: {
        const unsigned channel = offset / 0x200, at = offset % 0x200;
        assert(channel < kChannels && at == 0x08);
        clock_us += 7;
        return status[1][channel];
    }
    }
    assert(0);
    return 0;
}

static void wr(void *context, unsigned window, uint32_t offset, uint32_t value)
{
    (void)context;
    if (window == SURFACE_SPMI_OBSERVER) {
        const unsigned channel = offset / 0x20;
        assert(channel < kChannels && offset % 0x20 == 0);
        command[0][channel] = value;
        run(0, channel);
        return;
    }
    assert(window == SURFACE_SPMI_CHANNELS);                /* the tables and the core are never written */
    const unsigned channel = offset / 0x200, at = offset % 0x200;
    assert(channel < kChannels && (at == 0x00 || at == 0x10));
    if (at == 0x10) { data[1][channel] = value; return; }
    command[1][channel] = value;
    run(1, channel);
}

static uint64_t now(void *context) { (void)context; return clock_us; }

static void machine(void)
{
    memset(map, 0, sizeof(map)); memset(owner, 0, sizeof(owner)); memset(chip, 0, sizeof(chip)); memset(written, 0, sizeof(written));
    silent = failing = forgetful = 0;
    map[3] = 0x13;                                          /* the power key's block */
    map[5] = 0xe8; owner[5] = 2;                            /* the output, for another side */
    map[9] = 0xe8;                                          /* and for this one */
    map[11] = 0xbc;
    map[12] = 0x1e8;                                        /* the same block of chip 1: not it */
    chip[0xe8][0x05] = 0x0c;                                /* fine pulse width */
    chip[0xe8][0x41] = 4 << 4 | 3;                          /* 12 bits, 19.2 MHz */
    chip[0xe8][0x42] = 1 << 5 | 3;                          /* divided by 3 and by 2^3 */
    chip[0xe8][0x44] = 0x00; chip[0xe8][0x45] = 0x08;       /* half */
    chip[0xe8][0x46] = 0x80 | 0x20 | 0x04;                  /* on, from the register */
    chip[0xbc][0x40] = 0x01; chip[0xbc][0x44] = 0x04;
}

static unsigned writes(void)
{
    unsigned n = 0;
    for (unsigned block = 0; block < 256; ++block)
        for (unsigned at = 0; at < 256; ++at) {
            if (!written[block][at]) continue;
            assert(block == 0xe8 && (at == 0x44 || at == 0x45 || at == 0x47));
            ++n;
        }
    return n;
}

int main(void)
{
    struct surface_spmi bus = {{rd, wr, now, NULL}, 0, 0, 0};
    struct surface_backlight light;
    int channel = -1, who = -1;
    uint8_t byte = 0;

    machine();
    assert(surface_spmi_open(&bus) == 0 && bus.count == kChannels);
    assert(surface_spmi_find(&bus, 0xe8, &channel, &who) == 0 && channel == 9 && who == 0);
    assert(surface_spmi_find(&bus, 0x13, &channel, &who) == 0 && channel == 3);
    assert(surface_spmi_find(&bus, 0x77, &channel, &who) == SURFACE_SPMI_ABSENT);
    assert(surface_spmi_read(&bus, 9, 0x05, &byte, 1) == 0 && byte == 0x0c);
    assert(surface_spmi_read(&bus, 16, 0x05, &byte, 1) == SURFACE_SPMI_ARGUMENT && surface_spmi_read(&bus, 9, 0x05, &byte, 5) == SURFACE_SPMI_ARGUMENT);
    assert(surface_spmi_write(&bus, 5, 0x44, &byte, 1) == SURFACE_SPMI_FOREIGN && !writes());

    /* As the firmware leaves it: the period is the device tree's. */
    assert(surface_backlight_look(&light, &bus) == 0 && light.usable && !writes());
    assert(light.channel == 9 && light.pin == 11 && light.bits == 12 && light.most == 4095 && light.least == 41);
    assert(light.clock_hz == 19200000 && light.period_ns == 5118750 && light.found == 0x800 && light.value == 0x800);
    assert(light.pin_mode == 0x01 && light.pin_source == 0x04);

    /* A brightness: two bytes and the sync bit, nothing else, and within the range. */
    assert(surface_backlight_set(&light, 1000) == 0 && light.value == 1000 && chip[0xe8][0x44] == 0xe8 && chip[0xe8][0x45] == 0x03 && chip[0xe8][0x47] == 1);
    assert(writes() == 3);
    assert(surface_backlight_set(&light, 0) == 0 && light.value == 41);
    assert(surface_backlight_set(&light, 70000) == 0 && light.value == 4095);
    assert(chip[0xe8][0x41] == (4 << 4 | 3) && chip[0xe8][0x42] == (1 << 5 | 3) && chip[0xe8][0x46] == 0xa4 && light.sets == 3);
    assert(writes() == 3);

    /* The eye's scale: there and back, never falling. */
    uint32_t last = 0;
    for (uint32_t percent = 0; percent <= 100; ++percent) {
        const uint32_t value = surface_backlight_for_percent(&light, percent);
        assert(value >= light.least && value <= light.most && value >= last && (percent < 2 || value > last));
        last = value;
        assert(surface_backlight_set(&light, value) == 0);
        const uint32_t back = surface_backlight_percent(&light);
        assert(percent < 10 ? back + 1 >= percent && back <= percent + 1 : back == percent);   /* the lowest steps are less than one of 4095 apart */
    }
    assert(surface_backlight_for_percent(&light, 0) == 41 && surface_backlight_for_percent(&light, 100) == 4095 && surface_backlight_for_percent(&light, 400) == 4095);

    /* Luminance: linear, never below the least, never dark. */
    assert(surface_backlight_for_nits(&light, 400 << 16, 400) == 4095 && surface_backlight_for_nits(&light, 200 << 16, 400) == 2048);
    assert(surface_backlight_for_nits(&light, 0, 400) == 41 && surface_backlight_for_nits(&light, -5 * 65536, 400) == 41 && surface_backlight_for_nits(&light, 1 << 16, 400) == 41);
    assert(surface_backlight_for_nits(&light, 900 << 16, 400) == 4095 && surface_backlight_for_nits(&light, 4 << 16, 400) == 41);
    assert(surface_backlight_millinits(&light, 4095, 400) == 400000 && surface_backlight_millinits(&light, 41, 400) == 4005);

    /* The arbiter says no, or nothing, or the chip did not take it: reported, and the value kept is the last one that held. */
    assert(surface_backlight_set(&light, 2000) == 0);
    failing = 4;
    assert(surface_backlight_set(&light, 3000) == SURFACE_SPMI_FAILED && light.value == 2000 && light.failures == 1 && bus.status == 5);
    failing = 0; silent = 1;
    const uint64_t before = clock_us;
    assert(surface_backlight_set(&light, 3000) == SURFACE_SPMI_SILENT && light.value == 2000 && clock_us - before < 1200);
    silent = 0; forgetful = 1;
    assert(surface_backlight_set(&light, 3000) == SURFACE_BACKLIGHT_MISMATCH && light.value == 2000 && light.failures == 3);
    forgetful = 0;
    assert(surface_backlight_set(&light, 3000) == 0 && light.value == 3000);
    /* The panel dark for the display's own sleep: no pulse, the brightness remembered, and the next one set lights it again. */
    assert(surface_backlight_out(&light) == 0 && light.value == 3000 && !chip[0xe8][0x44] && !chip[0xe8][0x45]);
    assert(surface_backlight_set(&light, light.value) == 0 && chip[0xe8][0x44] == (3000 & 255) && chip[0xe8][0x45] == 3000 >> 8);

    /* What it must leave alone. */
    machine(); owner[9] = 1;                                /* only another side may write */
    assert(surface_backlight_look(&light, &bus) == SURFACE_SPMI_FOREIGN && !light.usable && light.channel == 5 && light.bits == 12);
    assert(surface_backlight_set(&light, 100) == SURFACE_SPMI_FOREIGN && light.refused == 1 && !writes());
    machine(); chip[0xe8][0x46] = 0x80; chip[0xe8][0x44] = 0x90; chip[0xe8][0x45] = 0x02;   /* as the owner's machine has it: the output bit alone, 656 of 4095 */
    assert(surface_backlight_look(&light, &bus) == 0 && light.usable && light.found == 656 && surface_backlight_set(&light, 1200) == 0 && chip[0xe8][0x46] == 0x80);
    machine(); chip[0xe8][0x46] = 0x24;                     /* output off */
    assert(surface_backlight_look(&light, &bus) == SURFACE_BACKLIGHT_IDLE && surface_backlight_set(&light, 100) == SURFACE_BACKLIGHT_IDLE && !writes());
    machine(); chip[0xe8][0x46] = 0xa2;                     /* fed from a ramp */
    assert(surface_backlight_look(&light, &bus) == SURFACE_BACKLIGHT_IDLE);
    machine(); chip[0xe8][0x41] = 4 << 4;                   /* no clock */
    assert(surface_backlight_look(&light, &bus) == SURFACE_BACKLIGHT_IDLE && light.period_ns == 0);
    machine(); chip[0xe8][0x05] = 0x02;                     /* a pattern generator */
    assert(surface_backlight_look(&light, &bus) == SURFACE_BACKLIGHT_KIND && !writes());
    machine(); map[5] = map[9] = 0;
    assert(surface_backlight_look(&light, &bus) == SURFACE_SPMI_ABSENT && surface_backlight_set(&light, 100) == SURFACE_SPMI_ABSENT);
    machine(); silent = 1;
    assert(surface_backlight_look(&light, &bus) == SURFACE_SPMI_SILENT && !light.usable);
    machine(); map[11] = 0;                                 /* no pin to read: no matter */
    assert(surface_backlight_look(&light, &bus) == 0 && light.pin == -1);

    /* The plain kind: 9 or 6 bits. */
    machine(); chip[0xe8][0x05] = 0x0b; chip[0xe8][0x41] = 4 | 3; chip[0xe8][0x42] = 0; chip[0xe8][0x44] = 0xff; chip[0xe8][0x45] = 0xff;
    assert(surface_backlight_look(&light, &bus) == 0 && light.bits == 9 && light.most == 511 && light.found == 511 && light.least == 5);
    assert(light.period_ns == 26615);                       /* 511 / 19.2 MHz, rounded up */
    chip[0xe8][0x41] = 2;
    assert(surface_backlight_look(&light, &bus) == 0 && light.bits == 6 && light.most == 63 && light.least == 1 && light.clock_hz == 32768);

    /* Full brightness asked for by a change of size is left aside; a person's own is not. */
    machine(); assert(surface_backlight_look(&light, &bus) == 0);
    assert(surface_backlight_stays(&light, light.most, 900, 90000, 90300) && surface_backlight_stays(&light, light.most, 900, 90000, 91499));
    assert(!surface_backlight_stays(&light, light.most, 900, 90000, 91500) && !surface_backlight_stays(&light, light.most - 1u, 900, 90000, 90300));
    assert(!surface_backlight_stays(&light, light.most, light.most, 90000, 90300) && !surface_backlight_stays(&light, light.most, 900, 25000, 25040));
    assert(!surface_backlight_stays(&light, light.most, 900, 0, 300));

    version = 0x70000000u;
    assert(surface_spmi_open(&bus) == SURFACE_SPMI_VERSION);
    printf("PASS: backlight over the power chip's arbiter (%u transfers)\n", transfers);
    return 0;
}
