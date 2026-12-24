// SPDX-License-Identifier: GPL-2.0-only
// The cameras of the Surface Pro 12-inch 2nd Edition, first part (branch optim, 2026-12-24): by hand, once each, results in the log.
// The steps themselves are surface_camera.c, whose licence this follows; here are the mappings, the memory and the log.
//
//   sudo sysctl kern.surface_camera=1   power and clocks of the camera block, what its parts say they are, and off again
//   sudo sysctl kern.surface_camera=2   the chip's own test picture through decoder and writer into memory: no sensor takes part
//   sudo sysctl kern.surface_camera=3   the front sensor: recognised, and pictures from it (4: the rear one)
//
// 3 and 4 need the board's wiring (which rails at which voltages, the reset pin, the indicator light). It is in no table of the firmware and
// not known yet; a guess can destroy a sensor. Until it is read from the machine's own drivers they say so and touch nothing.
//
// Nothing runs at the start. No interrupt is used. A picture is looked at for a few numbers, which are logged; it is not kept, not written
// anywhere and not given to any program. What is still to come: handing the pictures to macOS as a camera.
#include "SurfaceRails.h"
#include "surface_camera.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>

extern "C" {
bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t val, uint64_t *fault_esr);
int surface_camera_try(int what);
}

// The words of the log lines go to the data segment: the kernel's constant text has a fixed room (round 85, SurfaceAudio.cpp).
#pragma clang diagnostic ignored "-Wformat-security"
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] __attribute__((section("__DATA,__data"))) = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)

namespace {
constexpr uint8_t kFill = 0xa5;
constexpr unsigned kPictures = 30;

struct Window { uint32_t from, bytes; volatile uint8_t *at; IOMemoryMap *map; } gWindow[] = {
    {CAM_AT_CLOCKS, 0x20000, nullptr, nullptr},
    {CAM_AT_GCC + 0x26000, 0x1000, nullptr, nullptr},
    {CAM_AT_CCI(0), 0x2000, nullptr, nullptr},
    {CAM_AT_WRITER, 0xf000, nullptr, nullptr},
    {CAM_AT_WRAPPER, 0x3000, nullptr, nullptr},
    {CAM_AT_LINK(0), 0x2000, nullptr, nullptr},
    {CAM_AT_LINK(4), 0x2000, nullptr, nullptr},
    {CAM_AT_GENERATOR, 0x1000, nullptr, nullptr},
    {CAM_AT_PINS, 250 * 0x1000, nullptr, nullptr},
    {CAM_AT_IOMMU, 0x1000, nullptr, nullptr},
};
volatile uint8_t *gMemory;
uint32_t gBusy, gFaults, gFaultAt;

// The board's wiring. known = 0: not read yet (see above).
constexpr cam_wiring kWiring[CAM_COUNT] = {};

volatile uint8_t *map(uint64_t physical, uint32_t bytes, IOOptionBits how, IOMemoryMap **keep = nullptr)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
    IOMemoryMap *m = memory ? memory->map(kIOMapAnywhere | how) : nullptr;
    if (memory) memory->release();
    if (keep) *keep = m;
    return m ? reinterpret_cast<volatile uint8_t *>(m->getVirtualAddress()) : nullptr;      // kept for good
}
volatile uint32_t *place(uint32_t physical)
{
    for (const Window &w : gWindow)
        if (w.at && physical >= w.from && physical - w.from < w.bytes) return reinterpret_cast<volatile uint32_t *>(w.at + (physical - w.from));
    return nullptr;
}
void fault(uint32_t physical) { if (!gFaults++) gFaultAt = physical; }
uint32_t rd(void *, uint32_t physical)
{
    volatile uint32_t *at = place(physical);
    uint32_t v = 0;
    uint64_t esr = 0;
    if (at && yoga_safe_mmio_rd32(at, &v, &esr)) return v;
    fault(physical);
    return 0xffffffffu;
}
void wr(void *, uint32_t physical, uint32_t v)
{
    volatile uint32_t *at = place(physical);
    uint64_t esr = 0;
    if (!at || !yoga_safe_mmio_wr32(at, v, &esr)) fault(physical);
    __asm__ volatile("dsb sy" ::: "memory");
}
void waitUs(void *, uint32_t us) { if (us >= 1000) IOSleep((us + 999) / 1000); else IODelay(us); }
int rail(void *, const char *name, unsigned millivolt, int on) { return on ? surface_rail_on(name, millivolt) : surface_rail_off(name); }

void onDisk() { IOSleep(2200); }                            // the log is on the disk before the next step
uint64_t milliseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
// Every page of the pictures' memory can be read and written, as the sound buffer's is checked (SurfaceAudio.cpp, usable()).
bool usable()
{
    for (uint32_t at = 0; at < CAM_MEMORY_BYTES; at += 4096) {
        volatile uint32_t *word = reinterpret_cast<volatile uint32_t *>(gMemory + at);
        uint32_t now = 0;
        uint64_t esr = 0;
        const uint32_t mark = 0x5a5a0000u | at >> 12;
        if (!yoga_safe_mmio_wr32(word, mark, &esr) || !yoga_safe_mmio_rd32(word, &now, &esr) || now != mark) return false;
    }
    return true;
}

void versions(cam_io *io)
{
    const uint32_t decoder = rd(nullptr, CAM_AT_DECODER), writer = rd(nullptr, CAM_AT_WRITER), generator = rd(nullptr, CAM_AT_GENERATOR);
    IOLog("Surface camera: decoder %x, writer %x, test picture generator %x; accesses refused %u (first at %x)\n", decoder, writer, generator, gFaults, gFaultAt);
    (void)io;
}

int pictures(cam_io *io, int from, unsigned which)
{
    const cam_wiring *wiring = &kWiring[which];
    const cam_picture picture = from == CAM_FROM_LINK ? cam_picture_of(cam_sensors[which].width, cam_sensors[which].height) : cam_picture_of(1928, 1092);
    const uint32_t step = (picture.bytes + 4095) & ~4095u;
    if (step * CAM_SLOTS > CAM_MEMORY_BYTES) return CAM_ARGUMENT;
    if (!gMemory) gMemory = map(CAM_MEMORY, CAM_MEMORY_BYTES, kIOMapWriteCombineCache);
    const bool fit = gMemory && usable();
    uint32_t place = 0xff;
    const int opened = fit ? cam_open_iommu(io, &place) : CAM_IOMMU;
    IOLog("Surface camera: memory for pictures %s; I/O memory unit: %d, entry %u\n", fit ? "reads and writes" : "not usable", opened, place);
    if (opened) return opened;
    for (uint32_t i = 0; i < CAM_MEMORY_BYTES; i += 8) *reinterpret_cast<volatile uint64_t *>(gMemory + i) = 0xa5a5a5a5a5a5a5a5ull;
    __asm__ volatile("dsb sy" ::: "memory");

    uint32_t version = 0;
    int r = CAM_OK;
    const unsigned lanes = from == CAM_FROM_LINK ? wiring->lanes : 4;
    if (from == CAM_FROM_LINK) {
        r = cam_sensor_on(io, which, wiring);
        IOLog("Surface camera: %s sensor: %d (%s)\n", which == CAM_FRONT ? "front" : "rear", r, r ? "not recognised" : cam_sensors[which].name);
        if (r) return r;
    }
    onDisk();
    cam_run run = {};
    run.picture = picture;
    for (uint32_t i = 0; i < CAM_SLOTS; ++i) run.slot[i] = CAM_MEMORY + i * step;
    r = cam_receive(io, &run, from, wiring->link, lanes);
    IOLog("Surface camera: decoder and writer ready: %d (at %x), refused %u\n", r, io->failed_at, gFaults);
    if (!r && from == CAM_FROM_LINK) {
        r = cam_link_start(io, wiring->link, lanes, cam_sensors[which].link_hz, &version);
        if (!r) r = cam_sensor_start(io, which, wiring);
    } else if (!r) r = cam_generator_start(io, &picture, lanes, &version);
    const uint64_t began = milliseconds();
    uint64_t first = 0, last = 0;
    int slot = -1;
    while (!r && run.frames < kPictures && milliseconds() - began < 4000) {
        const int done = cam_poll(io, &run);
        if (done < 0) { IODelay(500); continue; }
        slot = done;
        last = milliseconds();
        if (!first) first = last;
    }
    // Everything that writes to the memory is stopped before it is looked at.
    if (from == CAM_FROM_LINK) { cam_sensor_off(io, which, wiring); cam_link_stop(io, wiring->link); } else cam_generator_stop(io);
    cam_receive_stop(io);
    IOLog("Surface camera: started: %d (at %x, version %x): %u picture starts seen, %u pictures finished in %llu ms, link errors %u, writer's complaints %u, refused %u (first at %x)\n",
          r, io->failed_at, version, run.starts, run.frames, last - first, run.link_errors, run.violations, gFaults, gFaultAt);
    if (slot >= 0) {
        const cam_sight s = cam_sight_of(gMemory + static_cast<uint32_t>(slot) * step, &picture, kFill);
        IOLog("Surface camera: the last picture: %ux%u, %u of %u samples not written, across the middle %u levels from %u to %u, %u edges\n", picture.width, picture.height, s.untouched,
              (picture.bytes + 63) / 64, s.levels, s.lowest, s.highest, s.steps);
    }
    for (uint32_t i = 0; i < CAM_MEMORY_BYTES; i += 8) *reinterpret_cast<volatile uint64_t *>(gMemory + i) = 0;        // nothing of a picture stays
    return r ? r : run.frames ? CAM_OK : CAM_RESET;
}

void body(void *argument, wait_result_t)
{
    const int what = static_cast<int>(reinterpret_cast<uintptr_t>(argument));
    cam_io io = {rd, wr, waitUs, rail, nullptr, 0};
    gFaults = gFaultAt = 0;
    int r = CAM_OK;
    if (what >= 3 && !kWiring[what - 3].known) {
        r = CAM_NO_WIRING;
        IOLog("Surface camera: the %s sensor's supplies and pins are not known yet: nothing touched\n", what == 3 ? "front" : "rear");
    } else {
        bool mapped = true;
        for (Window &w : gWindow) {
            if (!w.at) w.at = map(w.from, w.bytes, kIOMapInhibitCache, &w.map);
            mapped = mapped && w.at;
        }
        // The clock generators' supply; the display keeps the other one the block needs (mmcx) up, and its request is not touched.
        const int level = mapped ? surface_level_on("mxc.lvl", 256) : -1;
        IOLog("Surface camera: try %d: registers mapped %u, supply asked for %d\n", what, unsigned(mapped), level);
        onDisk();
        if (!mapped || level) r = CAM_POWER;
        else {
            uint32_t had = 0;
            r = cam_up(&io, &had);
            IOLog("Surface camera: power and clocks: %d (at %x), on before: %x, refused %u (first at %x)\n", r, io.failed_at, had, gFaults, gFaultAt);
            if (!r) {
                onDisk();
                versions(&io);
                onDisk();
                if (what == 2) r = pictures(&io, CAM_FROM_GENERATOR, CAM_FRONT);
                if (what >= 3) r = pictures(&io, CAM_FROM_LINK, static_cast<unsigned>(what - 3));
            }
            cam_down(&io, had);
        }
    }
    IOLog("Surface camera: try %d: %s (%d)\n", what, r ? "stopped" : "done", r);
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
}  // namespace

// kern.surface_camera=N (surface_optim_ctl.c). 0: started; 1: one is running already, or no thread.
extern "C" int surface_camera_try(int what)
{
    uint32_t idle = 0;
    if (what < 1 || what > 4 || !__atomic_compare_exchange_n(&gBusy, &idle, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, reinterpret_cast<void *>(static_cast<uintptr_t>(what)), &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
        return 0;
    }
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    return 1;
}
