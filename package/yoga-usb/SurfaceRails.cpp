// SPDX-License-Identifier: BSD-2-Clause-Patent
// Supply rails and the message box of the always-on processor. The rails are asked for as Linux does (qcom-rpmh-regulator.c: voltage at +0,
// on at +4, mode at +8 of the rail's address) through one of the two sets of the application processor's controller that act at once; the
// always-on processor takes the highest of everybody's requests, so asking for what is on already changes nothing. The protocols are
// QcomRpmh.c and QcomQmp.c of the pinned UniXNU-sheng checkout (tools/build-local.sh).
#include "SurfaceRails.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>

extern "C" {
#include "QcomQmp.h"
#include "QcomRpmh.h"
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
}

namespace {
// Linux glymur.dtsi: apps_rsc (DRV 2), cmd_db, aoss_qmp, ipcc.
constexpr uint64_t kController = 0x18920000, kCommands = 0x81c60000, kMailbox = 0x0c300000, kDoorbell = 0x03e04000;
constexpr uint32_t kSets = 0xd00, kCommandsBytes = 0x20000, kSet = 1;
constexpr uint32_t kRing = 0x0c, kAlwaysOn = 0;             // IPCC: send register; client of the always-on processor, signal 0 (GLINK_QMP)

struct Page {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *at = nullptr;
    bool open(uint64_t physical, uint32_t bytes)
    {
        if (at) return true;
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (!map) return false;
        at = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        uint32_t v = 0;
        uint64_t esr = 0;
        if (yoga_safe_mmio_rd32(at, &v, &esr)) return true;
        close();
        return false;
    }
    void close() { if (map) map->release(); map = nullptr; at = nullptr; }
    uint32_t read(uint32_t offset) const { return at[offset / 4]; }
    void write(uint32_t offset, uint32_t v) const { at[offset / 4] = v; __asm__ volatile("dsb sy" ::: "memory"); }
};
Page gController, gMailbox, gDoorbell;
struct { uint32_t address, times; } gLevels[8];             // the shared supplies asked for since the start, and how often
QcomQmp gQmp;

bool resourceOf(const char *name, QcomRpmhResource *resource)
{
    Page commands;
    auto *copy = static_cast<uint8_t *>(IOMallocData(kCommandsBytes));
    bool found = false;
    if (copy && commands.open(kCommands, kCommandsBytes)) {
        for (uint32_t i = 0; i < kCommandsBytes; i += 4) *reinterpret_cast<uint32_t *>(copy + i) = commands.read(i);
        found = !qcom_cmd_db_find(copy, kCommandsBytes, name, resource);
    }
    commands.close();
    if (copy) IOFreeData(copy, kCommandsBytes);
    return found;
}
void ringMailbox(void *) { gDoorbell.write(kRing, kAlwaysOn << 16); }
}  // namespace

// One request of up to three words through the set that acts at once. 0, or the step that failed.
static int ask(const uint32_t *addresses, const uint32_t *values, unsigned count)
{
    const QcomRscLayout l = qcom_rsc_layout(gController.read(0));
    if (!(gController.read(kSets + l.tcs_stride * kSet + l.status) & 1)) return -3;                    // somebody is using it
    QcomRpmhWrite w[20];
    const unsigned n = qcom_rpmh_active_request(&l, kSet, addresses, values, count, w, 20);
    if (!n) return -4;
    gController.write(kSets, gController.read(kSets) | 1u << kSet);
    gController.write(kSets + l.irq_clear, 1u << kSet);
    for (unsigned i = 0; i < n; ++i) gController.write(kSets + w[i].offset, w[i].value);
    bool done = false;
    for (unsigned t = 0; t < 2000 && !done; ++t) {
        IODelay(10);
        done = gController.read(kSets + l.irq_status) >> kSet & 1;
    }
    const unsigned m = qcom_rpmh_finish(&l, kSet, w, 20);
    for (unsigned i = 0; i < m; ++i) gController.write(kSets + w[i].offset, w[i].value);
    gController.write(kSets + l.irq_clear, 1u << kSet);
    return done ? 0 : -5;
}

extern "C" int surface_rail_on(const char *name, unsigned millivolt)
{
    QcomRpmhResource r = {};
    if (millivolt > 3400 || !gController.open(kController, 0x10000)) return -1;
    if (!resourceOf(name, &r)) return -2;
    const uint32_t addresses[3] = {r.address + 4, r.address, r.address + 8}, values[3] = {1, millivolt, name[0] == 'B' ? 6u : 7u};   // on, voltage, full strength (a buck-boost: by itself)
    // The database marks a rail this board can only switch, not set (type 2; Linux, RPMH_REGULATOR_AUX_TYPE_XOB): the other two words would never be answered.
    const bool switchOnly = r.level_count && (r.levels[0] & 0xf) == 2;
    return ask(addresses, values, millivolt && !switchOnly ? 3 : 1);
}

extern "C" int surface_rail_off(const char *name)
{
    QcomRpmhResource r = {};
    if (!gController.open(kController, 0x10000)) return -1;
    if (!resourceOf(name, &r)) return -2;
    const uint32_t address = r.address + 4, value = 0;
    return ask(&address, &value, 1);
}

extern "C" int surface_level_on(const char *name, unsigned level)
{
    QcomRpmhResource r = {};
    uint32_t index = 0;
    if (!level || !gController.open(kController, 0x10000)) return -1;
    if (!resourceOf(name, &r)) return -2;
    if (qcom_rpmh_level_index(&r, level, &index) || !index) return -6;
    for (auto &l : gLevels) {
        if (l.address && l.address != r.address) continue;
        l.address = r.address;
        ++l.times;
        break;
    }
    return ask(&r.address, &index, 1);
}

extern "C" int surface_level_off(const char *name)
{
    QcomRpmhResource r = {};
    if (!gController.open(kController, 0x10000)) return -1;
    if (!resourceOf(name, &r)) return -2;
    for (auto &l : gLevels) {
        if (l.address != r.address) continue;
        if (l.times != 1) return 1;
        const uint32_t none = 0;
        const int done = ask(&r.address, &none, 1);
        if (!done) l.times = 0;
        return done;
    }
    return 1;                                               // never asked for here: nothing of ours to take back
}

// What bcm-voter.c makes of the highest peak and no average (BCM_TCS_CMD: commit, valid, y = 0x3fff), as SurfaceAudio.cpp asks for LP0.
extern "C" int surface_bus_on(const char *const *names, unsigned count)
{
    uint32_t addresses[4], values[4];
    if (!count || count > 4 || !gController.open(kController, 0x10000)) return -1;
    for (unsigned i = 0; i < count; ++i) {
        QcomRpmhResource r = {};
        if (!resourceOf(names[i], &r)) return -2;
        addresses[i] = r.address;
        values[i] = 1u << 30 | 1u << 29 | 0x3fffu;            // each in force by itself: they belong to different groups
    }
    return ask(addresses, values, count);
}

extern "C" int surface_aoss_send(const char *text)
{
    if (!gMailbox.open(kMailbox, 0x1000) || !gDoorbell.open(kDoorbell, 0x1000)) return -1;
    if (gQmp.state <= QcomQmpIdle) qcom_qmp_init(&gQmp, gMailbox.at, 0x400, ringMailbox, nullptr);
    for (unsigned t = 0; t < 300 && gQmp.state >= 0 && gQmp.state != QcomQmpOpen; ++t) {
        if (qcom_qmp_step(&gQmp) != QcomQmpOpen) IOSleep(5);
    }
    if (gQmp.state != QcomQmpOpen) return gQmp.state < 0 ? -2 : -3;
    if (qcom_qmp_send(&gQmp, text) != QcomQmpSending) return -4;
    for (unsigned t = 0; t < 200; ++t) {
        if (qcom_qmp_step(&gQmp) == QcomQmpOpen) return 0;
        IOSleep(5);
    }
    qcom_qmp_abandon(&gQmp);
    return -5;
}
