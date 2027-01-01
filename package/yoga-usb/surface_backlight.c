/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See surface_backlight.h. The arbiter's protocol follows Linux drivers/spmi/spmi-pmic-arb.c (version 8: pmic_arb_offset_v8,
 * pmic_arb_fmt_cmd_v2, _pmic_arb_read_apid_map, pmic_arb_check_chnl_status_v1 and _v8p5); the output's registers follow
 * drivers/leds/rgb/leds-qcom-lpg.c (lpg_pwm_get_state, lpg_apply_pwm_value, lpg_apply_sync). */
#include "surface_backlight.h"

enum {
    kVersion = 0x0, kFeatures = 0x4,                        /* core */
    kCommand = 0x00, kStatus = 0x08, kWriteData = 0x10, kReadData = 0x18,
    kObserverStride = 0x20, kChannelStride = 0x200,         /* this side is execution environment 0 */
    kReadLong = 1u << 27, kWriteLong = 0u << 27,
    kDone = 1u << 0, kWrong = 0x7e,                         /* failure, refusal, dropped; 8.5 adds CRC, parity and no answer */
    kMostChannels = 8192,
};

enum {
    kOutput = 0x00e8, kPin = 0x00bc,                        /* chip 0: the first pulse-width block; GPIO 5 */
    kSubtype = 0x05, kSizeClock = 0x41, kDivider = 0x42, kValue = 0x44, kControl = 0x46, kSync = 0x47,
    kPlain = 0x0b, kFine = 0x0c,                            /* LPG_SUBTYPE_PWM, LPG_SUBTYPE_HI_RES_PWM */
    kOutputOn = 1u << 7, kFromRamp = 1u << 1,
    kPinMode = 0x40, kPinSource = 0x44,                     /* pinctrl-spmi-gpio.c: MODE_CTL, LV_MV_DIG_OUT_SOURCE_CTL */
};

static uint32_t rd(struct surface_spmi *bus, unsigned window, uint32_t offset) { return bus->io.read(bus->io.context, window, offset); }
static void wr(struct surface_spmi *bus, unsigned window, uint32_t offset, uint32_t value) { bus->io.write(bus->io.context, window, offset, value); }

int surface_spmi_open(struct surface_spmi *bus)
{
    bus->version = rd(bus, SURFACE_SPMI_CORE, kVersion);
    bus->count = rd(bus, SURFACE_SPMI_CORE, kFeatures) & 0x1fff;
    bus->status = 0;
    return bus->version >> 28 == 8 && bus->count && bus->count <= kMostChannels ? SURFACE_SPMI_OK : SURFACE_SPMI_VERSION;
}

int surface_spmi_find(struct surface_spmi *bus, uint32_t block, int *channel, int *owner)
{
    int found = -1, who = -1;
    for (uint32_t n = 0; n < bus->count; ++n) {
        const uint32_t entry = rd(bus, SURFACE_SPMI_MAP, 4 * n);
        if (!entry || (entry & 0x1fff) != block) continue;
        const int side = (int)(rd(bus, SURFACE_SPMI_OWNER, 4 * n) & 7);
        if (found < 0 || !side) found = (int)n, who = side;
    }
    if (found < 0) return SURFACE_SPMI_ABSENT;
    *channel = found;
    *owner = who;
    return SURFACE_SPMI_OK;
}

static int done(struct surface_spmi *bus, unsigned window, uint32_t at)
{
    const uint64_t end = bus->io.microseconds(bus->io.context) + 1000;
    for (;;) {
        const uint32_t status = rd(bus, window, at + kStatus);
        if (status & kDone) {
            bus->status = status;
            return status & kWrong ? SURFACE_SPMI_FAILED : SURFACE_SPMI_OK;
        }
        if (bus->io.microseconds(bus->io.context) > end) {
            bus->status = status;
            return SURFACE_SPMI_SILENT;
        }
    }
}

int surface_spmi_read(struct surface_spmi *bus, int channel, uint8_t address, uint8_t *bytes, unsigned count)
{
    if (channel < 0 || (uint32_t)channel >= bus->count || !count || count > 4) return SURFACE_SPMI_ARGUMENT;
    const uint32_t at = kObserverStride * (uint32_t)channel;
    wr(bus, SURFACE_SPMI_OBSERVER, at + kCommand, kReadLong | (uint32_t)address << 4 | (count - 1));
    const int result = done(bus, SURFACE_SPMI_OBSERVER, at);
    if (result) return result;
    const uint32_t data = rd(bus, SURFACE_SPMI_OBSERVER, at + kReadData);
    for (unsigned n = 0; n < count; ++n) bytes[n] = (uint8_t)(data >> (8 * n));
    return SURFACE_SPMI_OK;
}

int surface_spmi_write(struct surface_spmi *bus, int channel, uint8_t address, const uint8_t *bytes, unsigned count)
{
    if (channel < 0 || (uint32_t)channel >= bus->count || !count || count > 4) return SURFACE_SPMI_ARGUMENT;
    if (rd(bus, SURFACE_SPMI_OWNER, 4 * (uint32_t)channel) & 7) return SURFACE_SPMI_FOREIGN;
    const uint32_t at = kChannelStride * (uint32_t)channel;
    uint32_t data = 0;
    for (unsigned n = 0; n < count; ++n) data |= (uint32_t)bytes[n] << (8 * n);
    wr(bus, SURFACE_SPMI_CHANNELS, at + kWriteData, data);
    wr(bus, SURFACE_SPMI_CHANNELS, at + kCommand, kWriteLong | (uint32_t)address << 4 | (count - 1));
    return done(bus, SURFACE_SPMI_CHANNELS, at);
}

static int refuse(struct surface_backlight *light, int why)
{
    light->usable = 0;
    light->error = why;
    return why;
}

int surface_backlight_look(struct surface_backlight *light, struct surface_spmi *bus)
{
    static const uint32_t plainClock[] = {0, 1024, 32768, 19200000}, fineClock[] = {0, 1024, 32768, 19200000, 76800000};
    static const uint8_t dividers[] = {1, 3, 5, 6};
    const struct surface_backlight none = {0};
    uint8_t value[2] = {0, 0}, byte = 0;
    int result, pinOwner = 0;

    *light = none;
    light->bus = bus;
    light->pin = -1;
    if ((result = surface_spmi_find(bus, kOutput, &light->channel, &light->owner))) return refuse(light, result);
    if ((result = surface_spmi_read(bus, light->channel, kSubtype, &light->kind, 1)) ||
        (result = surface_spmi_read(bus, light->channel, kSizeClock, &light->clock_select, 1)) ||
        (result = surface_spmi_read(bus, light->channel, kDivider, &light->divider, 1)) ||
        (result = surface_spmi_read(bus, light->channel, kValue, value, 2)) ||
        (result = surface_spmi_read(bus, light->channel, kControl, &light->control, 1))) return refuse(light, result);
    /* The pin, for the record only: a failure to read it changes nothing. */
    if (!surface_spmi_find(bus, kPin, &light->pin, &pinOwner)) {
        if (!surface_spmi_read(bus, light->pin, kPinMode, &byte, 1)) light->pin_mode = byte;
        if (!surface_spmi_read(bus, light->pin, kPinSource, &byte, 1)) light->pin_source = byte;
    }
    if (light->kind == kFine) {
        const unsigned select = light->clock_select & 7;
        light->clock_hz = select < 5 ? fineClock[select] : 0;
        light->bits = (uint8_t)(8 + (light->clock_select >> 4 & 7));
    } else if (light->kind == kPlain) {
        light->clock_hz = plainClock[light->clock_select & 3];
        light->bits = light->clock_select & 4 ? 9 : 6;
    } else {
        return refuse(light, SURFACE_BACKLIGHT_KIND);
    }
    light->most = (uint16_t)((1u << light->bits) - 1);
    light->least = (uint16_t)((light->most + 50u) / 100u);
    if (!light->least) light->least = 1;
    light->found = (uint16_t)(value[0] | value[1] << 8);
    if (light->found > light->most) light->found = light->most;
    light->value = light->found;
    if (light->clock_hz) {
        const uint64_t ticks = (uint64_t)light->most * dividers[light->divider >> 5 & 3] << (light->divider & 7);
        light->period_ns = (uint32_t)((ticks * 1000000000u + light->clock_hz - 1) / light->clock_hz);
    }
    /* Running: a clock, the output on, and not fed from a ramp. The owner's machine (boot 33, 2026-12-22) has the switches at 0x80, the
     * output bit alone, with the screen lit at a width of 656 of 4095: this kind of block has no source bit to set, so none is asked for. */
    if (!light->clock_hz || !(light->control & kOutputOn) || (light->control & kFromRamp)) return refuse(light, SURFACE_BACKLIGHT_IDLE);
    if (light->owner) return refuse(light, SURFACE_SPMI_FOREIGN);
    light->usable = 1;
    return SURFACE_BACKLIGHT_OK;
}

static int pulse(struct surface_backlight *light, uint32_t value)
{
    uint8_t bytes[2], back[2] = {0, 0};
    const uint8_t sync = 1;
    int result;

    if (!light->usable) {
        ++light->refused;
        return light->error ? light->error : SURFACE_BACKLIGHT_IDLE;
    }
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    if (!(result = surface_spmi_write(light->bus, light->channel, kValue, bytes, 2)) &&
        !(result = surface_spmi_write(light->bus, light->channel, kSync, &sync, 1)) &&
        !(result = surface_spmi_read(light->bus, light->channel, kValue, back, 2)) &&
        (back[0] != bytes[0] || back[1] != bytes[1])) result = SURFACE_BACKLIGHT_MISMATCH;
    if (result) {
        ++light->failures;
        light->error = result;
        return result;
    }
    ++light->sets;
    return SURFACE_BACKLIGHT_OK;
}

int surface_backlight_set(struct surface_backlight *light, uint32_t value)
{
    int result;
    if (value < light->least) value = light->least;
    if (value > light->most) value = light->most;
    result = pulse(light, value);
    if (!result) light->value = (uint16_t)value;
    return result;
}

int surface_backlight_out(struct surface_backlight *light) { return pulse(light, 0); }

static uint32_t root(uint64_t v)
{
    uint64_t r = 0, bit = 1ull << 62;
    while (bit > v) bit >>= 2;
    for (; bit; bit >>= 2) {
        if (v >= r + bit) v -= r + bit, r = (r >> 1) + bit;
        else r >>= 1;
    }
    return (uint32_t)r;
}

uint32_t surface_backlight_for_percent(const struct surface_backlight *light, uint32_t percent)
{
    if (percent > 100) percent = 100;
    const uint32_t span = (uint32_t)light->most - light->least;
    return light->least + (span * percent * percent + 5000u) / 10000u;
}

uint32_t surface_backlight_percent(const struct surface_backlight *light)
{
    const uint32_t span = (uint32_t)light->most - light->least;
    if (!span || light->value <= light->least) return 0;
    const uint32_t percent = root(((uint64_t)(light->value - light->least) * 10000u * 4u + span * 2u) / span);  /* twice the root, to round */
    return percent >= 199 ? 100 : (percent + 1) / 2;
}

uint32_t surface_backlight_for_nits(const struct surface_backlight *light, int32_t nits, uint32_t top)
{
    if (nits <= 0 || !top) return light->least;
    const uint64_t whole = (uint64_t)top << 16;
    const uint64_t value = ((uint64_t)(uint32_t)nits * light->most + whole / 2) / whole;
    return value < light->least ? light->least : value > light->most ? light->most : (uint32_t)value;
}

uint32_t surface_backlight_millinits(const struct surface_backlight *light, uint32_t value, uint32_t top)
{
    if (!light->most) return 0;
    if (value > light->most) value = light->most;
    return (uint32_t)(((uint64_t)value * top * 1000u + light->most / 2u) / light->most);
}

int surface_backlight_stays(const struct surface_backlight *light, uint32_t wanted, uint32_t now_set, uint64_t changed, uint64_t now)
{
    return changed >= 60000 && now >= changed && now - changed < 1500 && wanted >= light->most && now_set < light->most;
}
