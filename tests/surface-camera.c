/* SPDX-License-Identifier: GPL-2.0-only */
/* cc -Ipackage/yoga-usb tests/surface-camera.c package/yoga-usb/surface_camera.c */
/* surface_camera.c against a model of the camera block: clocks that need their generator and their domain, the decoder's reset, a writer that
 * takes an address only with an update, a test picture that ends up in memory, the I/O memory unit's entries, the sensor bus with a sensor
 * behind it, supplied by a power chip that has to say what it is before a voltage is asked for; the ways each step fails; shared supplies stay
 * on; and that a camera whose wiring is not known gets neither power nor clock nor a pin. */
#include "surface_camera.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGES 0x16000
static struct model {
    uint32_t clocks[0x20000 / 4], gcc[0x30000 / 4], decoder[0x2000 / 4], writer[0xf000 / 4], generator[0x400 / 4], link[5][0x2000 / 4], cci[2][0x1000 / 4], pins[250][2], wrapper, iommu[0x1000 / 4];
    int no_lock, no_domain, no_reset, bus_dead, wrong_id, nobody, rail_fails;
    unsigned address, queue_n, words_left, rails_on, shared_on, rail_calls, writes, wild, supply_calls, supply_writes;
    int chip_high, chip_other, chip_deaf;                                /* the power chip: runs with its pin high; is another one; takes no voltage */
    uint8_t chip[0x4700];
    unsigned home;                                                       /* the bus the sensor is on: controller << 1 | master */
    uint32_t queue[2][32], out[4];
    uint32_t next[4], next_n, reads_since_reset;
    uint8_t *memory;
    uint8_t sensor[0x10000];
    uint16_t pointer;
    uint32_t streaming, pictures;
} m;

static int powered(uint32_t branch) { return m.clocks[branch / 4] & 1; }
static void frame(void)                                                 /* the generator (or the sensor) sends one picture */
{
    const uint32_t *w = m.writer + (0xe00 + 0x1800) / 4, *d = m.decoder;
    if (!(w[0] & 1) || !(d[0x500 / 4] >> 31) || d[0x504 / 4] != 1 || !powered(0x11144) || !powered(0x137a4)) return;
    if ((d[0x500 / 4] >> 16 & 0x3f) != 0x2b || (d[0x500 / 4] >> 12 & 15) != 15) return;
    if (d[0x200 / 4] >> 27 & 1) { if (!(m.generator[0x1f4 / 4] >> 4 & 1) || (d[0x200 / 4] >> 28 & 3) != 1) return; }
    else { const uint32_t n = (d[0x200 / 4] >> 20 & 7); if (!n || !m.streaming || !(m.link[n - 1][0x1014 / 4] >> 7)) return; }
    m.decoder[0xec / 4] |= 1u << 12;
    if (!m.next_n) return;
    const uint32_t at = m.next[0], stride = (w[3] & 0xffff) << 4, height = w[3] >> 16;
    m.next[0] = m.next[1]; m.next[1] = m.next[2]; --m.next_n;
    assert(at >= CAM_MEMORY && at + stride * height <= CAM_MEMORY + CAM_MEMORY_BYTES && w[2] == stride * height && w[5] == stride);
    for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < stride; ++x) m.memory[at - CAM_MEMORY + y * stride + x] = (uint8_t)(30 * (x * 8 / stride) + 10);
    ++m.pictures;
    m.decoder[0x8c / 4] |= 1u << 14;
    m.decoder[0xec / 4] |= 1u << 23;
}
static uint32_t *cell(uint32_t at)
{
    if (at >= CAM_AT_CLOCKS && at < CAM_AT_CLOCKS + 0x20000) return m.clocks + (at - CAM_AT_CLOCKS) / 4;
    if (at >= CAM_AT_GCC && at < CAM_AT_GCC + 0x30000) return m.gcc + (at - CAM_AT_GCC) / 4;
    if (at >= CAM_AT_PINS && at < CAM_AT_PINS + 250 * 0x1000 && (at & 0xfff) < 8) return &m.pins[(at - CAM_AT_PINS) >> 12][(at & 0xfff) / 4];
    if (at >= CAM_AT_IOMMU && at < CAM_AT_IOMMU + 0x1000) return m.iommu + (at - CAM_AT_IOMMU) / 4;
    const int on = powered(0x1376c) && (m.clocks[0x13934 / 4] >> 16 & 1);
    if (on && at == CAM_AT_WRAPPER) return &m.wrapper;
    if (on && at >= CAM_AT_DECODER && at < CAM_AT_DECODER + 0x2000) return m.decoder + (at - CAM_AT_DECODER) / 4;
    if (on && at >= CAM_AT_WRITER && at < CAM_AT_WRITER + 0xf000) return m.writer + (at - CAM_AT_WRITER) / 4;
    if (on && at >= CAM_AT_GENERATOR && at < CAM_AT_GENERATOR + 0x400) return m.generator + (at - CAM_AT_GENERATOR) / 4;
    for (unsigned n = 0; n < 5; n += 4) if (on && at >= CAM_AT_LINK(n) && at < CAM_AT_LINK(n) + 0x2000) return m.link[n] + (at - CAM_AT_LINK(n)) / 4;
    for (unsigned n = 0; n < 2; ++n) if (on && at >= CAM_AT_CCI(n) && at < CAM_AT_CCI(n) + 0x1000) return m.cci[n] + (at - CAM_AT_CCI(n)) / 4;
    ++m.wild;
    return NULL;
}
static uint32_t rd(void *c, uint32_t at)
{
    (void)c;
    uint32_t *w = cell(at);
    if (!w) return 0xffffffffu;
    for (unsigned n = 0; n < 2; ++n) if (at == CAM_AT_CCI(n) + 0x118 || at == CAM_AT_CCI(n) + 0x218) { const uint32_t v = m.out[0]; memmove(m.out, m.out + 1, 12); return v; }
    return *w;
}
/* The power chip runs, and its outputs 1 and 5 are on at what they may have. */
static int alive(void) { return m.shared_on && (int)(m.pins[76][1] >> 1 & 1) == m.chip_high && (m.pins[76][0] >> 9 & 1); }
static int fed(void) { return alive() && m.chip[0x4046] >> 7 && m.chip[0x4040] == (1200 & 255) && m.chip[0x4041] == 1200 >> 8 && (m.chip[0x4045] & 7) == 7 && m.chip[0x4446] >> 7 && m.chip[0x4440] == (2800 & 255) && m.chip[0x4441] == 2800 >> 8; }
static int supply(void *c, unsigned device, const uint8_t *out, unsigned sent, uint8_t *in, unsigned got)
{
    (void)c;
    ++m.supply_calls;
    if (!alive()) return -1;
    const unsigned at = (unsigned)out[0] << 8 | out[1];
    assert((device == 8) == (at < 0x4000) && at + 2 < sizeof m.chip && sent >= 2 && sent <= 4);
    if (sent > 2) { ++m.supply_writes; assert(device == 9 && !m.chip_other); }
    for (unsigned i = 2; i < sent; ++i) if (!m.chip_deaf || (at & 0xff) != 0x40) m.chip[at + i - 2] = out[i];
    for (unsigned i = 0; i < got; ++i) in[i] = m.chip[at + i];
    return 0;
}
static void queue_run(unsigned n, unsigned master, unsigned q)
{
    uint32_t *s = &m.cci[n][0xc0c / 4], *level = &m.cci[n][(0x11c + 0x100 * master) / 4];
    const uint32_t done = 1u << (12 * master + 4 + 4 * q), nack = 1u << (27 + 2 * master);
    const unsigned address = m.queue[q][0] >> 4 & 0x7f;
    assert((m.queue[q][0] & 15) == 1);
    if (m.bus_dead) return;
    if (m.nobody || address != 0x36 || (n << 1 | master) != m.home || !(m.pins[34][1] >> 1 & 1) || m.rails_on != 1 || !fed() || !(m.clocks[0x15088 / 4] & 1)) { *s |= nack; m.queue_n = 0; return; }
    if (q == 0) {
        uint8_t b[16];
        memcpy(b, m.queue[0] + 1, 16);
        const unsigned length = b[0] >> 4;
        assert((b[0] & 15) == 9 && length >= 2);
        m.pointer = (uint16_t)(b[1] << 8 | b[2]);
        for (unsigned i = 0; i < length - 2; ++i) m.sensor[(uint16_t)(m.pointer + i)] = b[3 + i];
        m.streaming = m.sensor[0x100];
        *s |= done;
    } else {
        const unsigned length = m.queue[1][1] >> 4;
        uint8_t b[16] = {0x6d};
        assert((m.queue[1][1] & 15) == 10);
        for (unsigned i = 0; i < length; ++i) b[1 + i] = m.sensor[(uint16_t)(m.pointer + i)];
        memcpy(m.out, b, 16);
        *level = length / 4 + 1;
        *s |= 1u << (12 * master);
    }
}
static void wr(void *c, uint32_t at, uint32_t v)
{
    (void)c;
    ++m.writes;
    uint32_t *w = cell(at);
    if (!w) return;
    *w = v;
    if (w >= m.clocks && w < m.clocks + 0x20000 / 4) {
        const uint32_t o = at - CAM_AT_CLOCKS;
        if (o == 4 || o == 0x3004) { uint32_t *mode = m.clocks + (o - 4) / 4; *mode = (*mode & 0x7fffffffu) | ((v & 1) && !m.no_lock && (*mode >> 2 & 1) ? 1u << 31 : 0); }
        else if (o == 0 || o == 0x3000) *w = v;
        else if (o == 0x13930 || o == 0x11004) m.clocks[o / 4 + 1] = !(v & 1) && !m.no_domain ? 1u << 16 : 1u << 15;
        else if (o == 0x10018 || o == 0x10148 || o == 0x137b4 || o == 0x1378c || o == 0x11168 || o == 0x11018 || o == 0x1350c || o == 0x1363c || (o >= 0x15000 && o <= 0x15070 && (o - 0x15000) % 0x1c == 0) || o == 0x150e0 || o == 0x15124) {
            if (v & 1) {                                                /* a new setting is taken only from a running generator */
                const uint32_t from = m.clocks[o / 4 + 1] >> 8 & 7, pll = from == 6 ? 0x3000 : 0;
                if (!from || (m.clocks[pll / 4] & 1)) *w &= ~1u;
            }
        }
        return;
    }
    if (w == m.decoder + 0x10 / 4) { memset(m.decoder + 0x80 / 4, 0, 0x100); m.next_n = 0; if (!m.no_reset) m.decoder[0x7c / 4] |= 1; return; }
    if (w >= m.decoder && w < m.decoder + 0x2000 / 4) {
        switch (at - CAM_AT_DECODER) {
        case 0x84: m.decoder[0x7c / 4] &= ~v; break;
        case 0x94: m.decoder[0x8c / 4] &= ~v; break;
        case 0xf4: m.decoder[0xec / 4] &= ~v; break;
        case 0x18: if (v == (1u << 4 | 1u << 20) && m.next_n < 4) m.next[m.next_n++] = m.writer[(0xe04 + 0x1800) / 4]; break;
        }
        return;
    }
    if (w == m.generator + 0x1f4 / 4 && v == 1) m.generator[0x1f4 / 4] = 0;
    for (unsigned n = 0; n < 2; ++n) {
        if (w < m.cci[n] || w >= m.cci[n] + 0x1000 / 4) continue;
        const uint32_t o = at - CAM_AT_CCI(n);
        uint32_t *s = &m.cci[n][0xc0c / 4];
        if (o == 0x004 && !m.bus_dead) { if (v == 0x0f73f3f7) *s |= 1u << 24; }
        else if (o == 0xc08) *s &= ~v;
        else if (o == 0x034) *s |= v << 25;
        else if (o == 0x008) {
            for (unsigned k = 0; k < 4; ++k) if (v >> k & 1) {
                assert(m.cci[n][(0x300 + 0x100 * k) / 4] == m.cci[n][(0x304 + 0x100 * k) / 4]);
                queue_run(n, k / 2, k % 2);
                m.cci[n][(0x304 + 0x100 * k) / 4] = 0;
            }
        } else for (unsigned k = 0; k < 4; ++k) if (o == 0x310 + 0x100 * k) { uint32_t *count = &m.cci[n][(0x304 + 0x100 * k) / 4]; m.queue[k % 2][(*count)++] = v; }
    }
}
static void wait_us(void *c, uint32_t us) { (void)c; (void)us; }
static int rail(void *c, const char *name, unsigned mv, int on)
{
    (void)c;
    ++m.rail_calls;
    assert(name && mv);
    if (name[0] == 'S') { assert(on); ++m.shared_on; return 0; }         /* what is shared is never withdrawn */
    if (on && m.rail_fails) return -1;
    if (on) ++m.rails_on; else if (m.rails_on) --m.rails_on;
    return 0;
}
static struct cam_io fresh(void)
{
    uint8_t *memory = m.memory;
    memset(&m, 0, sizeof m);
    m.memory = memory;
    memset(memory, 0xa5, CAM_MEMORY_BYTES);
    m.clocks[0x13930 / 4] = m.clocks[0x11004 / 4] = 1;
    m.iommu[0] = 0x2c0406;
    m.iommu[0x20 / 4] = 1u << 27 | 186;
    m.iommu[(0x800 + 4 * 3) / 4] = 1u << 31 | 0x1000;
    m.generator[0] = 0x20030000;
    m.sensor[0x300a] = 0x56; m.sensor[0x300b] = 0x02; m.sensor[0x300c] = 0x43;
    m.chip[0x104] = 0x51; m.chip[0x105] = 0x41; m.home = 2;
    return (struct cam_io){rd, wr, wait_us, rail, supply, NULL, 0};
}
static struct cam_run prepared(void)
{
    struct cam_run r;
    memset(&r, 0, sizeof r);
    r.picture = cam_picture_of(1928, 1092);
    for (unsigned i = 0; i < CAM_SLOTS; ++i) r.slot[i] = CAM_MEMORY + i * ((r.picture.bytes + 4095) & ~4095u);
    assert(r.slot[2] + r.picture.bytes <= CAM_MEMORY + CAM_MEMORY_BYTES);
    return r;
}

int main(void)
{
    uint32_t had, place, version;
    m.memory = malloc(CAM_MEMORY_BYTES);
    assert(m.memory);
    struct cam_picture p = cam_picture_of(1928, 1092);
    assert(p.stride == 2416 && p.bytes == 2416u * 1092u);

    /* the test picture, all the way */
    struct cam_io io = fresh();
    assert(cam_up(&io, &had) == CAM_OK && !had && !m.wild);
    assert(cam_open_iommu(&io, &place) == CAM_OK && place == 185 && m.iommu[(0x800 + 4 * 185) / 4] == 0x80200800 && m.iommu[(0xc00 + 4 * 185) / 4] == 1u << 16);
    assert(cam_open_iommu(&io, &place) == CAM_OK && place == 185);      /* a second time: the same entry */
    struct cam_run r = prepared();
    assert(cam_receive(&io, &r, CAM_FROM_GENERATOR, 0, 4) == CAM_OK && m.next_n == 2);
    assert(cam_poll(&io, &r) == -1);
    assert(cam_generator_start(&io, &p, 4, &version) == CAM_OK && version == 0x20030000 && m.generator[0x70 / 4] == 3284 && m.generator[0x84 / 4] == (8u | 0xbeu << 4 | 2u << 28));
    unsigned order[7];
    for (unsigned n = 0; n < 7; ++n) {
        frame();
        const int slot = cam_poll(&io, &r);
        assert(slot >= 0);
        order[n] = (unsigned)slot;
        assert(r.waiting == order[n] && r.queued[0] != order[n] && r.queued[1] != order[n]);
        if (n) assert(m.memory[r.slot[slot] - CAM_MEMORY] == 10);
    }
    assert(order[0] == 0 && order[1] == 1 && order[2] == 2 && order[3] == 0 && r.frames == 7 && r.starts == 7 && !r.violations);
    struct cam_sight s = cam_sight_of(m.memory + (r.slot[order[6]] - CAM_MEMORY), &p, 0xa5);
    assert(!s.untouched && s.levels == 8 && s.steps == 7 && s.lowest == 10 && s.highest == 220);
    memset(m.memory, 0xa5, p.bytes);
    s = cam_sight_of(m.memory, &p, 0xa5);
    assert(s.untouched == (p.bytes + 63) / 64 && s.levels == 1);
    cam_generator_stop(&io);
    cam_receive_stop(&io);
    cam_down(&io, had);
    assert(!m.wild && (m.clocks[0x13930 / 4] & 1) && (m.clocks[0x11004 / 4] & 1) && !(m.clocks[0] & 1) && !(m.clocks[0x3000 / 4] & 1) && !(m.clocks[0x11144 / 4] & 1));
    assert(cam_up(&io, &had) == CAM_OK && !had);                        /* and up again */

    /* what the firmware had on stays */
    io = fresh();
    m.clocks[0x13930 / 4] = 0; m.clocks[0x13934 / 4] = 1u << 16; m.clocks[0] = 5u | 1u << 31; m.clocks[1] = 1;
    assert(cam_up(&io, &had) == CAM_OK && had);
    cam_down(&io, had);
    assert(!(m.clocks[0x13930 / 4] & 1) && (m.clocks[0] & 1));

    /* the ways it fails */
    io = fresh(); m.no_lock = 1; assert(cam_up(&io, &had) == CAM_PLL && io.failed_at == CAM_AT_CLOCKS);
    io = fresh(); m.no_domain = 1; assert(cam_up(&io, &had) == CAM_DOMAIN);
    io = fresh(); m.no_reset = 1; assert(cam_up(&io, &had) == CAM_OK); r = prepared(); assert(cam_receive(&io, &r, CAM_FROM_GENERATOR, 0, 4) == CAM_RESET && !(m.writer[(0xe00 + 0x1800) / 4] & 1));
    io = fresh(); m.iommu[(0x800 + 4 * 9) / 4] = 1u << 31 | 0x7ffu << 16; m.writes = 0; assert(cam_open_iommu(&io, &place) == CAM_IOMMU || place == 185);
    io = fresh(); m.iommu[(0x800 + 4 * 9) / 4] = 1u << 31 | 0x820; m.writes = 0; assert(cam_open_iommu(&io, &place) == CAM_IOMMU && place == 9 && !m.writes);
    io = fresh(); for (unsigned n = 0; n < 186; ++n) m.iommu[(0x800 + 4 * n) / 4] = 1u << 31 | (0x1000 + n); assert(cam_open_iommu(&io, &place) == CAM_IOMMU && !m.writes);
    io = fresh(); m.iommu[0] = 0x2c0407; assert(cam_open_iommu(&io, &place) == CAM_OK && !m.writes);

    /* a camera whose wiring is not known: not one write */
    struct cam_wiring w;
    memset(&w, 0, sizeof w);
    io = fresh();
    for (unsigned which = 0; which < CAM_COUNT; ++which) {
        assert(cam_sensor_on(&io, which, &w) == CAM_NO_WIRING && cam_sensor_start(&io, which, &w) == CAM_NO_WIRING && cam_sensor_light(&io, which, &w, 1, 1) == CAM_NO_WIRING);
        cam_sensor_off(&io, which, &w);
    }
    assert(!m.writes && !m.rail_calls && !m.supply_calls);

    /* a made-up wiring, for the model only */
    w = (struct cam_wiring){.known = 1, .rail = {{"S1", 0, 3400, 1, 1}, {"R1", 0, 1800, 0, 0}, {"C1", 1, 1200, 0, 1}, {"C5", 5, 2800, 0, 0}}, .enable_pin = 76, .reset_pin = 34, .light_pin = 35,
                            .bus = 1, .master = 0, .address = 0x36, .clock = 4, .link = 4, .lanes = 2};
    struct cam_wiring bad = w;
    bad.rail[1].millivolt = 5000; assert(cam_sensor_on(&io, CAM_FRONT, &bad) == CAM_ARGUMENT);
    bad = w; bad.rail[1].millivolt = 3400; assert(cam_sensor_on(&io, CAM_FRONT, &bad) == CAM_ARGUMENT);    /* that high only a shared one */
    bad = w; bad.rail[2].millivolt = 1800; assert(cam_sensor_on(&io, CAM_FRONT, &bad) == CAM_ARGUMENT);    /* an output of the chip: its one voltage */
    bad = w; bad.rail[2].ldo = 7; bad.rail[2].millivolt = 2800; assert(cam_sensor_on(&io, CAM_FRONT, &bad) == CAM_ARGUMENT);
    bad = w; bad.link = 1; assert(cam_sensor_on(&io, CAM_FRONT, &bad) == CAM_ARGUMENT);
    bad = w; bad.lanes = 4; assert(cam_sensor_on(&io, CAM_FRONT, &bad) == CAM_ARGUMENT);
    assert(!m.writes && !m.rail_calls && !m.supply_calls);
    assert(cam_up(&io, &had) == CAM_OK);
    assert(cam_sensor_on(&io, CAM_FRONT, &w) == CAM_OK && m.rails_on == 1 && fed() && w.found && w.enable_high == 0 && m.pins[76][1] == 0 && m.pins[35][1] == 2 && m.pins[34][1] == 2 && m.pins[100][0] == (1u << 2 | 2u << 6));
    assert(cam_open_iommu(&io, &place) == CAM_OK);
    r = prepared();
    assert(cam_receive(&io, &r, CAM_FROM_LINK, 4, 2) == CAM_OK && m.decoder[0x200 / 4] == (1u | 1u << 8 | 5u << 20));
    assert(cam_link_start(&io, 4, 2, cam_sensors[CAM_FRONT].link_hz, &version) == CAM_OK && m.link[4][0x1014 / 4] == 0x85 && m.link[4][0x8 / 4] == 31 && !m.link[4][0x5c / 4]);
    assert(cam_sensor_start(&io, CAM_FRONT, &w) == CAM_OK && m.streaming && m.sensor[0x3016] == 0x32 && m.sensor[0x3808] == 0x07 && m.sensor[0x3502] == 0x46 && m.sensor[0x3508] == 0x04);
    frame();
    assert(cam_poll(&io, &r) == 0);
    /* a share of a picture's time as lines: half of it is what a stream starts with on one lane, all of it is cut to the most there is */
    { const uint32_t all = cam_light_lines(CAM_FRONT, &w, 1000); assert(all == cam_sensors[CAM_FRONT].frame_lines * w.lanes && cam_light_lines(CAM_FRONT, &w, 500) == all / 2 && cam_light_lines(CAM_REAR, &w, 900) == cam_sensors[CAM_REAR].frame_lines * 9 / 10); }
    assert(cam_sensor_light(&io, CAM_FRONT, &w, 100000, 1000) == CAM_OK && (m.sensor[0x3501] << 8 | m.sensor[0x3502]) == 2320 && m.sensor[0x3508] == 0x0f && m.sensor[0x3509] == 0x80);
    cam_sensor_off(&io, CAM_FRONT, &w);
    assert(!m.streaming && !m.rails_on && m.shared_on == 1 && !(m.chip[0x4046] >> 7) && !(m.chip[0x4446] >> 7) && !m.pins[34][1] && !m.pins[35][1] && m.pins[76][1] == 2);
    cam_link_stop(&io, 4);
    cam_receive_stop(&io);

    /* the rear one, on the same model with the other number */
    m.sensor[0x300b] = 0x0d; m.sensor[0x300c] = 0x42;
    assert(cam_sensor_on(&io, CAM_FRONT, &w) == CAM_WRONG_SENSOR && !m.rails_on && !m.pins[35][1]);
    bad = w; bad.lanes = 4;
    assert(cam_sensor_on(&io, CAM_REAR, &bad) == CAM_OK && cam_sensor_start(&io, CAM_REAR, &bad) == CAM_OK && m.streaming);
    cam_sensor_off(&io, CAM_REAR, &bad);
    m.nobody = 1; assert(cam_sensor_on(&io, CAM_REAR, &bad) == CAM_NO_ANSWER && !m.rails_on);
    m.nobody = 0; m.rail_fails = 1; assert(cam_sensor_on(&io, CAM_REAR, &bad) == CAM_POWER && !m.pins[34][1]);
    m.rail_fails = 0; m.rails_on = 0; m.bus_dead = 1; assert(cam_sensor_on(&io, CAM_REAR, &bad) == CAM_BUS && !m.rails_on);
    m.bus_dead = 0;
    for (m.home = 0; m.home < 4; ++m.home) {                            /* the sensor on another bus is found by reading; the one without pins is not asked */
        if (m.home == 1) continue;
        bad = w; bad.lanes = 4;
        assert(cam_sensor_on(&io, CAM_REAR, &bad) == CAM_OK && (bad.bus << 1 | bad.master) == m.home && m.pins[m.home == 0 ? 101 : m.home == 2 ? 105 : 235][0] == (1u << 2 | 3));
        cam_sensor_off(&io, CAM_REAR, &bad);
    }
    m.home = 2;
    /* the power chip: running with its pin the other way round; another chip; one that takes no voltage; none at all */
    m.chip_high = 1; assert(cam_sensor_on(&io, CAM_REAR, &bad) == CAM_OK && bad.enable_high == 1); cam_sensor_off(&io, CAM_REAR, &bad); assert(m.pins[76][1] == 0);
    m.chip_high = 0; bad.enable_high = 0; m.supply_writes = 0; m.chip_other = 1; m.chip[0x105] = 0x2c;
    assert(cam_sensor_on(&io, CAM_REAR, &bad) == CAM_SUPPLY && bad.chip[1] == 0x2c && !m.supply_writes && !m.rails_on && !m.pins[34][1]);
    m.chip_other = 0; m.chip[0x105] = 0x41; m.chip_deaf = 1; m.chip[0x4040] = m.chip[0x4041] = 0;
    assert(cam_sensor_on(&io, CAM_REAR, &bad) == CAM_SUPPLY && io.failed_at == 0x4040 && !(m.chip[0x4046] >> 7) && !m.rails_on);
    m.chip_deaf = 0; m.chip_high = 5;
    assert(cam_sensor_on(&io, CAM_REAR, &bad) == CAM_SUPPLY && !m.rails_on && !m.pins[34][1] && !m.pins[35][1]);
    /* the light alone: a plain output, high and low again; its state can be read; pin 0 (none) and a pin that does not exist touch nothing */
    {
        uint32_t config = 0, level = 0;
        m.pins[113][0] = 0x803; m.pins[113][1] = 0;
        cam_lamp_look(&io, 113, &config, &level); assert(config == 0x803 && level == 0);
        cam_lamp(&io, 113, 1); assert(m.pins[113][1] == 2 && (m.pins[113][0] & 0x3ff) == 1u << 9 && (m.pins[113][0] >> 11 & 3) == 3);
        cam_lamp(&io, 113, 0); assert(m.pins[113][1] == 0 && (m.pins[113][0] >> 9 & 1));
        cam_lamp(&io, 0, 1); cam_lamp(&io, 250, 1); assert(!m.pins[0][1]);
    }
    assert(!m.wild);
    puts("PASS: camera clocks, decoder, writer, test picture, link, buses, sensors and their power chip; what is shared stays on; an unknown wiring powers nothing");
    return 0;
}
