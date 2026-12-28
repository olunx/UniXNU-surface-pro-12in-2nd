// SPDX-License-Identifier: GPL-2.0-only
// The cameras of the Surface Pro 12-inch 2nd Edition, first part (branch optim, 2026-12-24): by hand, once each, results in the log.
// The steps themselves are surface_camera.c, whose licence this follows; here are the mappings, the memory and the log.
//
//   sudo sysctl kern.surface_camera=1   power and clocks of the camera block, what its parts say they are, and off again
//   sudo sysctl kern.surface_camera=2   the chip's own test picture through decoder and writer into memory: no sensor takes part
//   sudo sysctl kern.surface_camera=3   the front sensor: recognised, and pictures from it (4: the rear one)
//
// 3 and 4 follow the board's wiring as this machine's own Windows drivers give it (kWired below; read on 2026-12-24, no value guessed). The
// sensors' supplies come from a power chip of the cameras' own; before any voltage is asked for it has to answer and say that it is a PM8010.
//
// THE INDICATOR LIGHT: the drivers' table for a light that software switches is empty for this board, and on the board that has one it is
// not. So it should hang on the cameras' supply. That is to be seen: 3 and 4 keep the camera on for about five seconds and say in the log when.
// Until the owner has seen the light come on with the camera, no program gets a camera.
//
// Nothing runs at the start. No interrupt is used. A picture is looked at for a few numbers, which are logged; it is not kept, not written
// anywhere and not given to any program. What is still to come: handing the pictures to macOS as a camera.
#include "SurfaceRails.h"
#include "surface_camera.h"
#include "surface_colour.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#pragma clang diagnostic ignored "-Wformat-security"
// The words of the log lines stay out of the kernel's constant text, which is short of room (SurfaceAudio.cpp tells why).
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] __attribute__((section("__DATA,__data"))) = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)

extern "C" {
bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t val, uint64_t *fault_esr);
int surface_camera_try(int what);
int surface_camera_bus(unsigned device, const uint8_t *out, unsigned sent, uint8_t *in, unsigned got);     // SurfaceInput.cpp
}

// The words of the log lines go to the data segment: the kernel's constant text has a fixed room (round 85, SurfaceAudio.cpp).
#pragma clang diagnostic ignored "-Wformat-security"
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] __attribute__((section("__DATA,__data"))) = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)

namespace {
constexpr uint8_t kFill = 0xa5;
constexpr unsigned kPictures = 30, kSensorPictures = 150;  // a sensor: about five seconds, long enough to look at the light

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

// The board's wiring, from the drivers of this very machine (ACPI: CAMF is MSHW0820, CAMS MSHW0821, CAMP MSHW0825, MPCS):
//   supplies, pins, clocks, their order and waits: CAMF_RES, CAMS_RES and, for the link receivers, C1KD. L1F_E1 is asked for at 904 mV instead of
//     their 900: the graphics driver asks 904 of the same rail for the built-in screen, and this processor has one request for both.
//   "LDOn_I0" there is output n of the power chip on I2C6 (PML0, which CAMP depends on): the two Zenbooks have the same chip under the same names.
//   address: the sensors' own modules (0x6c and 0x20 with the direction bit); lanes: their laneAssign.
//   link and bus: CAMP_PCFG, a word a camera: 00130010 front, 00020000 rear, 01100110 infrared. The fourth digit is the bus, counted 0 to 3 over both
//     controllers: on all four boards in the package the buses so named have their pins set up, on three of them no other. The third is the link
//     receiver: front and infrared share one, as their modules say (isComboMode), the rear one has its own; this chip has two, 0 and 4.
// The infrared camera is left out.
// THE LIGHT. Build 7d0087c on the device (2026-12-26): the front sensor ran for five seconds, 150 pictures without a link error, and the owner
// saw no light; every picture was at the sensor's black level (levels 15 to 18 of 255, no edges). So the light is not on the supplies this
// board's power tables switch, and the sensor's picture part seems to lack its own supply. The one pin ACPI gives the camera platform device
// (CAMP, QCOM0F32, which also owns the "privacy LED" file CAMP_PRLD_MSHW0825) is pin 113, named nowhere else in the tables; the other machines
// of this chip family in Linux have their camera light on such a pin (111, which is the rear sensor's reset here), and the earlier Surface on
// pin 225. It is taken as the light's pin, high for on, until the owner has seen it: kern.surface_camera=5 switches it alone for five seconds.
constexpr unsigned kLamp = 113;
cam_wiring gWiring[CAM_COUNT] = {
    {.known = 1,
     .rail = {{"L1F_E1", 0, 904, 1, 0}, {"L4F_E1", 0, 1200, 1, 0}, {"B1B_E0", 0, 3400, 1, 1}, {"camera 3", 3, 1800, 0, 1}},
     .enable_pin = 76, .reset_pin = 239, .light_pin = kLamp, .enable_high = 0, .bus = 1, .master = 1, .address = 0x36, .clock = 4, .link = 4, .lanes = 2, .found = 0, .on = 0, .supplied = 0, .chip = {}},
    {.known = 1,
     .rail = {{"L1F_E1", 0, 904, 1, 0}, {"L4F_E1", 0, 1200, 1, 0}, {"B1B_E0", 0, 3400, 1, 1}, {"camera 6", 6, 1800, 0, 1}, {"camera 1", 1, 1200, 0, 1}, {"camera 5", 5, 2800, 0, 1},
              {"L16B_E0", 0, 2900, 0, 1}},
     .enable_pin = 76, .reset_pin = 111, .light_pin = kLamp, .enable_high = 0, .bus = 1, .master = 0, .address = 0x10, .clock = 3, .link = 0, .lanes = 4, .found = 0, .on = 0, .supplied = 0, .chip = {}},
};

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
int rail(void *, const char *name, unsigned millivolt, int on)
{
    const int r = on ? surface_rail_on(name, millivolt) : surface_rail_off(name);
    IOLog("Surface camera: supply %s %s: %d\n", name, on ? "on" : "off", r);
    return r;
}
int supply(void *, unsigned device, const uint8_t *out, unsigned sent, uint8_t *in, unsigned got) { return surface_camera_bus(device, out, sent, in, got); }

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
    cam_wiring *wiring = &gWiring[which];
    const cam_picture picture = from == CAM_FROM_LINK ? cam_picture_of(cam_sensors[which].width, cam_sensors[which].height) : cam_picture_of(1928, 1092);
    const uint32_t step = (picture.bytes + 4095) & ~4095u;
    // Build 7d0087c: the rear sensor's picture (2104x1560, 4.1 MB) did not fit three times into the 8 MiB and the try stopped here (-8) before
    // anything was powered. The writer is given as many different places as fit, in turn.
    const uint32_t places = CAM_MEMORY_BYTES / step < CAM_SLOTS ? CAM_MEMORY_BYTES / step : CAM_SLOTS;
    if (!places) return CAM_ARGUMENT;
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
        uint32_t config = 0, level = 0;
        cam_lamp_look(io, wiring->light_pin, &config, &level);
        IOLog("Surface camera: the light's pin %u as found: configuration %x, level %x; %u places for pictures\n", wiring->light_pin, config, level, places);
        r = cam_sensor_on(io, which, wiring);
        IOLog("Surface camera: %s sensor: %d at %x (%s); its power chip says %02x %02x with pin %u %s; sensor bus %u/%u\n", which == CAM_FRONT ? "front" : "rear", r, io->failed_at,
              r ? "not recognised" : cam_sensors[which].name, wiring->chip[0], wiring->chip[1], wiring->enable_pin, wiring->enable_high ? "high" : "low", wiring->bus, wiring->master);
        if (r) return r;
    }
    onDisk();
    cam_run run = {};
    run.picture = picture;
    for (uint32_t i = 0; i < CAM_SLOTS; ++i) run.slot[i] = CAM_MEMORY + i % places * step;
    r = cam_receive(io, &run, from, wiring->link, lanes);
    IOLog("Surface camera: decoder and writer ready: %d (at %x), refused %u\n", r, io->failed_at, gFaults);
    if (!r && from == CAM_FROM_LINK) {
        r = cam_link_start(io, wiring->link, lanes, cam_sensors[which].link_hz, &version);
        if (!r) r = cam_sensor_start(io, which, wiring);
    } else if (!r) r = cam_generator_start(io, &picture, lanes, &version);
    const uint64_t began = milliseconds();
    uint64_t first = 0, last = 0;
    int slot = -1;
    const bool sensor = from == CAM_FROM_LINK;
    if (sensor && !r) IOLog("Surface camera: THE CAMERA IS ON for about five seconds: look whether its light is on\n");
    while (!r && run.frames < (sensor ? kSensorPictures : kPictures) && milliseconds() - began < (sensor ? 7000 : 4000)) {
        const int done = cam_poll(io, &run);
        if (done < 0) { IODelay(500); continue; }
        slot = done;
        last = milliseconds();
        if (!first) first = last;
    }
    // Everything that writes to the memory is stopped before it is looked at.
    if (from == CAM_FROM_LINK) { cam_sensor_off(io, which, wiring); cam_link_stop(io, wiring->link); } else cam_generator_stop(io);
    cam_receive_stop(io);
    if (sensor) IOLog("Surface camera: the camera is off\n");
    IOLog("Surface camera: started: %d (at %x, version %x): %u picture starts seen, %u pictures finished in %llu ms, link errors %u, writer's complaints %u, refused %u (first at %x)\n",
          r, io->failed_at, version, run.starts, run.frames, last - first, run.link_errors, run.violations, gFaults, gFaultAt);
    if (slot >= 0) {
        const cam_sight s = cam_sight_of(gMemory + static_cast<uint32_t>(slot) % places * step, &picture, kFill);
        IOLog("Surface camera: the last picture: %ux%u, %u of %u samples not written, across the middle %u levels from %u to %u, %u edges\n", picture.width, picture.height, s.untouched,
              (picture.bytes + 63) / 64, s.levels, s.lowest, s.highest, s.steps);
    }
    if (slot >= 0 && sensor) {
        // 2026-12-27, the first step to a camera macOS can use (surface_colour.c): what the raw picture is as colour, in numbers alone.
        // Both sensors send green red / blue green (Linux: MEDIA_BUS_FMT_SGRBG10_1X10 in ov02c10.c and ov13b10.c); if that holds
        // here the two green places agree. The level for no light is this machine's own: its dark pictures of build 7d0087c had
        // 15 to 18 of 255, which is 64 of 1023. The middle 64x64 is made colour and only its three means are said; the patch is
        // wiped like the picture.
        const surface_colour_raw raw = { gMemory + static_cast<uint32_t>(slot) % places * step, picture.width, picture.height, picture.stride, SURFACE_COLOUR_GRBG };
        // Allocated for the moment: the kernel's own data has no room for buffers (AGENTS.md).
        constexpr uint32_t kPatch = 64 * 64 * 4;
        surface_colour *made_colour = static_cast<surface_colour *>(IOMallocData(sizeof(surface_colour)));
        uint8_t *patch = static_cast<uint8_t *>(IOMallocData(kPatch));
        uint32_t mean[4] = {}, sum[3] = {};
        surface_colour none = {};
        surface_colour &colour = made_colour ? *made_colour : none;
        surface_colour_sites(&raw, 8, mean);
        int made = 1;
        if (made_colour && patch) {
            surface_colour_begin(&colour, 64);
            for (unsigned turn = 0; turn < 16; ++turn) surface_colour_balance(&colour, raw.pattern, mean);
            made = surface_colour_bgra(&colour, &raw, (picture.width / 2 - 32) & ~1u, (picture.height / 2 - 32) & ~1u, 64, 64, patch, 64 * 4);
        }
        for (uint32_t i = 0; !made && i < kPatch; i += 4) { sum[0] += patch[i + 2]; sum[1] += patch[i + 1]; sum[2] += patch[i]; }
        IOLog("Surface camera: colour: the pattern's four places %u %u / %u %u of 1023 (green red / blue green), no light taken as 64; weights red %u green %u blue %u of 256; "
              "the middle 64x64 as colour (%s): red %u green %u blue %u of 255\n", mean[0], mean[1], mean[2], mean[3], colour.gain[0], colour.gain[1], colour.gain[2],
              made ? "not made" : "made", sum[0] / 4096, sum[1] / 4096, sum[2] / 4096);
        if (patch) { bzero(patch, kPatch); IOFreeData(patch, kPatch); }
        if (made_colour) IOFreeData(made_colour, sizeof(surface_colour));
    }
    for (uint32_t i = 0; i < CAM_MEMORY_BYTES; i += 8) *reinterpret_cast<volatile uint64_t *>(gMemory + i) = 0;        // nothing of a picture stays
    return r ? r : run.frames ? CAM_OK : CAM_RESET;
}

void body(void *argument, wait_result_t)
{
    const int what = static_cast<int>(reinterpret_cast<uintptr_t>(argument));
    cam_io io = {rd, wr, waitUs, rail, supply, nullptr, 0};
    gFaults = gFaultAt = 0;
    int r = CAM_OK;
    if (what == 5) {
        // The light alone: nothing of the cameras is powered or clocked.
        Window *pins = nullptr;
        for (Window &w : gWindow) if (w.from == CAM_AT_PINS) pins = &w;
        if (pins && !pins->at) pins->at = map(pins->from, pins->bytes, kIOMapInhibitCache, &pins->map);
        if (!pins || !pins->at) r = CAM_POWER;
        else {
            uint32_t config = 0, level = 0;
            cam_lamp_look(&io, kLamp, &config, &level);
            IOLog("Surface camera: the light's pin %u as found: configuration %x, level %x\n", kLamp, config, level);
            onDisk();
            IOLog("Surface camera: THE LIGHT'S PIN IS HIGH for about five seconds: look whether the light beside a camera is on\n");
            cam_lamp(&io, kLamp, 1);
            IOSleep(5000);
            cam_lamp(&io, kLamp, 0);
            cam_lamp_look(&io, kLamp, &config, &level);
            IOLog("Surface camera: the light's pin is low again: configuration %x, level %x; refused %u (first at %x)\n", config, level, gFaults, gFaultAt);
            if (gFaults) r = CAM_POWER;
        }
    } else if (what >= 3 && !gWiring[what - 3].known) {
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
// ---- A stream of pictures for macOS's camera (SurfaceCameraService.cpp), 2026-12-27; not run on the machine.
// The same steps as a try with a sensor (body and pictures above), without the pauses for the log, and going on until the one
// client stops it: power and clocks, the I/O memory unit, the sensor (its light first), the decoder and writer, the link. The
// writer goes round the places of the pictures' memory; a finished picture's place stays untouched until the next but one is
// finished. Nothing of a picture is logged or kept: when the stream ends, everything that writes is stopped, the sensor and its
// light go off, and the memory is wiped. A stream that brings no picture for five seconds ends by itself, so that no sensor
// stays powered behind a link that fell silent.
struct Stream {
    IOLock *lock;
    unsigned which;
    uint32_t wanted, running, live;
    int result;                                             // of the start: kPending until the thread knows
    uint64_t sequence, at;
    uint32_t offset;
    cam_picture picture;
    // 2026-12-28 (boot 43: QuickTime Player showed and recorded the front camera, in jerks): what the one client took of the pictures
    // and how many passed it by, and its own count of its work, which it gives before it stops (numbers alone).
    uint64_t taken, missed, said[8], seen[8];
    uint32_t told, shown;
    // How long the sensor gathers light (thousandths of a picture's time) and its gain (sixteenths), as the client wants them (call 6);
    // `wants` counts its wishes. The stream's thread tells the sensor, between two pictures.
    uint32_t permille, gain16, wants;
} gStream;
constexpr int kPending = 0x7fffffff;

// As a try fills the memory: word by word through the mapping, no block operation on memory a device writes.
void streamWipe()
{
    for (uint32_t i = 0; gMemory && i < CAM_MEMORY_BYTES; i += 8) *reinterpret_cast<volatile uint64_t *>(gMemory + i) = 0;
    __asm__ volatile("dsb sy" ::: "memory");
}

void streamSay(int result, uint32_t live)
{
    IOLockLock(gStream.lock);
    gStream.result = result;
    gStream.live = live;
    IOLockWakeup(gStream.lock, &gStream.sequence, false);
    IOLockUnlock(gStream.lock);
}

void streamBody(void *, wait_result_t)
{
    const unsigned which = gStream.which;
    cam_wiring *wiring = &gWiring[which];
    cam_io io = {rd, wr, waitUs, rail, supply, nullptr, 0};
    gFaults = gFaultAt = 0;
    const cam_picture picture = gStream.picture;
    const uint32_t step = (picture.bytes + 4095) & ~4095u;
    const uint32_t places = CAM_MEMORY_BYTES / step < CAM_SLOTS ? CAM_MEMORY_BYTES / step : CAM_SLOTS;
    bool mapped = true;
    for (Window &w : gWindow) {
        if (!w.at) w.at = map(w.from, w.bytes, kIOMapInhibitCache, &w.map);
        mapped = mapped && w.at;
    }
    if (!gMemory) gMemory = map(CAM_MEMORY, CAM_MEMORY_BYTES, kIOMapWriteCombineCache);
    int r = mapped && gMemory && places && usable() && !surface_level_on("mxc.lvl", 256) ? CAM_OK : CAM_POWER;
    uint32_t had = 0, frames = 0, errors = 0, complaints = 0, lights = 0, lightsRefused = 0;
    const uint64_t began = milliseconds();
    if (!r) {
        r = cam_up(&io, &had);
        uint32_t place = 0xff, version = 0;
        if (!r) r = cam_open_iommu(&io, &place);
        if (!r) {
            streamWipe();
            r = cam_sensor_on(&io, which, wiring);
        }
        if (!r) {
            cam_run run = {};
            run.picture = picture;
            for (uint32_t i = 0; i < CAM_SLOTS; ++i) run.slot[i] = CAM_MEMORY + i % places * step;
            r = cam_receive(&io, &run, CAM_FROM_LINK, wiring->link, wiring->lanes);
            if (!r) r = cam_link_start(&io, wiring->link, wiring->lanes, cam_sensors[which].link_hz, &version);
            if (!r) r = cam_sensor_start(&io, which, wiring);
            streamSay(r, !r);
            uint64_t last = milliseconds();
            uint32_t seenWants = 0;
            while (!r && __atomic_load_n(&gStream.wanted, __ATOMIC_ACQUIRE)) {
                const int done = cam_poll(&io, &run);
                if (done < 0) {
                    if (milliseconds() - last > 5000) {
                        IOLog("Surface camera: stream: no picture for five seconds: it ends\n");
                        break;
                    }
                    IOSleep(2);
                    continue;
                }
                last = milliseconds();
                uint64_t now = 0;
                absolutetime_to_nanoseconds(mach_absolute_time(), &now);
                IOLockLock(gStream.lock);
                gStream.offset = static_cast<uint32_t>(done) % places * step;
                gStream.at = now;
                ++gStream.sequence;
                const uint32_t wants = gStream.wants, permille = gStream.permille, gain16 = gStream.gain16;
                IOLockWakeup(gStream.lock, &gStream.sequence, false);
                IOLockUnlock(gStream.lock);
                if (wants != seenWants) {                   // right after a picture: the next one is being gathered, the change is whole in the one after
                    seenWants = wants;
                    ++lights;
                    if (cam_sensor_light(&io, which, wiring, cam_light_lines(which, wiring, permille), gain16)) ++lightsRefused;
                }
            }
            // Everything that writes to the memory is stopped, as after a try.
            cam_sensor_off(&io, which, wiring);
            cam_link_stop(&io, wiring->link);
            cam_receive_stop(&io);
            frames = run.frames;
            errors = run.link_errors;
            complaints = run.violations;
        }
        cam_down(&io, had);
    }
    streamWipe();
    IOLog("Surface camera: stream of the %s sensor ended: start %d (at %x), %u pictures in %llu ms, link errors %u, writer's complaints %u, refused %u (first at %x)\n",
          which == CAM_FRONT ? "front" : "rear", r, io.failed_at, frames, milliseconds() - began, errors, complaints, gFaults, gFaultAt);
    IOLockLock(gStream.lock);
    const uint64_t taken = gStream.taken, missed = gStream.missed;
    const uint32_t told = gStream.told;
    const uint32_t shown = gStream.shown;
    uint64_t said[8], seen[8];
    for (unsigned i = 0; i < 8; ++i) { said[i] = gStream.said[i]; seen[i] = gStream.seen[i]; }
    const uint32_t permille = gStream.permille, gain16 = gStream.gain16;
    IOLockUnlock(gStream.lock);
    IOLog("Surface camera: the light: told to the sensor %u times (%u refused), last %u thousandths of a picture's time, gain %u/16\n", lights, lightsRefused, permille, gain16);
    // Where the time of a picture goes on its way to a program: the extension took `taken` and `missed` passed it by while it was
    // busy; by its own count it handed on said[0] and could not hand on said[1]; a picture's copy out of the pictures' memory,
    // its making into colour and its handing on took so long on average (and at the longest); and the longest time between two
    // pictures handed on, which is what a person sees as a jerk.
    IOLog("Surface camera: the extension took %llu pictures and %llu passed it by\n", taken, missed);
    if (told) {
        const uint64_t n = said[0] ? said[0] : 1;
        IOLog("Surface camera: by its own count: %llu handed on, %llu not; a picture's copy %llu us, colour %llu us (longest %llu), handing on %llu us (longest %llu); longest between two %llu us\n",
              said[0], said[1], said[2] / n, said[3] / n, said[4], said[5] / n, said[6], said[7]);
    }
    // 2026-12-28: what the extension made of the last picture's colour, in numbers alone: the means of the pattern's four places,
    // of 1023 (two of them are green and agree when the pattern is read right, and in a lit room they are the largest), the
    // weights it settled on, and which pattern it read by (0 green red / blue green ... 3 green blue / red green).
    if (shown) {
        IOLog("Surface camera: by its own count: colour: the pattern's four places %llu %llu / %llu %llu of 1023, read as pattern %llu; weights red %llu green %llu blue %llu of 256\n",
              seen[0], seen[1], seen[2], seen[3], seen[7], seen[4], seen[5], seen[6]);
    }
    IOLockLock(gStream.lock);
    if (gStream.result == kPending) gStream.result = r ? r : CAM_POWER;
    gStream.live = gStream.running = gStream.wanted = 0;
    IOLockWakeup(gStream.lock, &gStream.sequence, false);
    IOLockUnlock(gStream.lock);
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

void streamSleep(uint32_t ms)
{
    AbsoluteTime deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    IOLockSleepDeadline(gStream.lock, &gStream.sequence, deadline, THREAD_UNINT);
}
}  // namespace

// Which cameras the board's wiring is known for: bit 0 the front one, bit 1 the rear one.
extern "C" unsigned surface_camera_known(void)
{
    return (gWiring[CAM_FRONT].known ? 1u : 0u) | (gWiring[CAM_REAR].known ? 2u : 0u);
}

// For SurfaceCameraService.cpp. Once, before any of the others.
extern "C" void surface_camera_stream_ready(void)
{
    if (!gStream.lock) gStream.lock = IOLockAlloc();
}

// Stops the stream and returns when the sensor is off (ten seconds at most).
extern "C" void surface_camera_stream_stop(void)
{
    if (!gStream.lock) return;
    IOLockLock(gStream.lock);
    __atomic_store_n(&gStream.wanted, 0u, __ATOMIC_RELEASE);
    for (unsigned i = 0; gStream.running && i < 100; ++i) streamSleep(100);
    IOLockUnlock(gStream.lock);
}

// which: CAM_FRONT or CAM_REAR. 0 and out = width, height, bytes a row, bytes a picture when pictures are on their way; else what
// stopped it (a try's number; 1: something else has the cameras). One stream at a time.
extern "C" int surface_camera_stream_start(unsigned which, uint32_t out[4])
{
    if (!gStream.lock || which > 1) return CAM_ARGUMENT;
    if (!gWiring[which].known) return CAM_NO_WIRING;
    uint32_t idle = 0;
    if (!__atomic_compare_exchange_n(&gBusy, &idle, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 1;
    IOLockLock(gStream.lock);
    gStream.which = which;
    gStream.picture = cam_picture_of(cam_sensors[which].width, cam_sensors[which].height);
    gStream.result = kPending;
    gStream.sequence = gStream.at = 0;
    gStream.offset = gStream.live = 0;
    gStream.taken = gStream.missed = 0;
    gStream.told = 0;
    gStream.shown = 0;
    gStream.permille = gStream.gain16 = gStream.wants = 0;
    gStream.wanted = gStream.running = 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(streamBody, nullptr, &thread) != KERN_SUCCESS) {
        gStream.wanted = gStream.running = 0;
        IOLockUnlock(gStream.lock);
        __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
        return 1;
    }
    thread_deallocate(thread);
    for (unsigned i = 0; gStream.result == kPending && i < 200; ++i) streamSleep(100);
    const int r = gStream.result == kPending ? CAM_POWER : gStream.result;
    out[0] = gStream.picture.width;
    out[1] = gStream.picture.height;
    out[2] = gStream.picture.stride;
    out[3] = gStream.picture.bytes;
    IOLockUnlock(gStream.lock);
    if (r) surface_camera_stream_stop();
    return r;
}

// Waits for a picture after number `last`, `ms` at most. 0 and out = its number, where it begins in the pictures' memory, and
// when it was finished (ns of the machine's clock); 1: none yet; -1: no stream.
extern "C" int surface_camera_stream_wait(uint64_t last, uint32_t ms, uint64_t out[3])
{
    if (!gStream.lock) return -1;
    IOLockLock(gStream.lock);
    if (gStream.live && gStream.sequence == last && ms) streamSleep(ms > 1000 ? 1000 : ms);
    const int r = !gStream.live ? -1 : gStream.sequence == last ? 1 : 0;
    if (!r) {
        ++gStream.taken;
        if (last && gStream.sequence > last + 1) gStream.missed += gStream.sequence - last - 1;
    }
    out[0] = gStream.sequence;
    out[1] = gStream.offset;
    out[2] = gStream.at;
    IOLockUnlock(gStream.lock);
    return r;
}

// The client's own count of its work on the stream that is running, before it stops it: eight numbers (SurfaceCameraService.cpp,
// call 4). Kept until the stream's end, where it is logged; a second telling replaces the first.
extern "C" void surface_camera_stream_told(const uint64_t said[8])
{
    if (!gStream.lock) return;
    IOLockLock(gStream.lock);
    for (unsigned i = 0; i < 8; ++i) gStream.said[i] = said[i];
    gStream.told = 1;
    IOLockUnlock(gStream.lock);
}

// How long the sensor is to gather light and how much it is to amplify (call 6), from the client, which sees the pictures. 0: noted; 1: no
// such values.
extern "C" int surface_camera_stream_light(uint32_t permille, uint32_t gain16)
{
    if (!gStream.lock || permille < 1 || permille > 1000 || gain16 < 16 || gain16 > 248) return 1;
    IOLockLock(gStream.lock);
    gStream.permille = permille;
    gStream.gain16 = gain16;
    ++gStream.wants;
    IOLockUnlock(gStream.lock);
    return 0;
}

// And what it made of the last picture's colour (call 5): the four places' means, the three weights, the pattern.
extern "C" void surface_camera_stream_seen(const uint64_t seen[8])
{
    if (!gStream.lock) return;
    IOLockLock(gStream.lock);
    for (unsigned i = 0; i < 8; ++i) gStream.seen[i] = seen[i];
    gStream.shown = 1;
    IOLockUnlock(gStream.lock);
}

// kern.surface_camera=N (surface_optim_ctl.c). 0: started; 1: one is running already, or no thread.
extern "C" int surface_camera_try(int what)
{
    uint32_t idle = 0;
    if (what < 1 || what > 5 || !__atomic_compare_exchange_n(&gBusy, &idle, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, reinterpret_cast<void *>(static_cast<uintptr_t>(what)), &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
        return 0;
    }
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    return 1;
}
