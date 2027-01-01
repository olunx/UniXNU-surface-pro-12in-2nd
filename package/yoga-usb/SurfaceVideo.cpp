// SPDX-License-Identifier: GPL-2.0-only
// The chip's video unit (hardware decoding), brought up by hand:
//     sudo sysctl kern.surface_video=1   power and clocks on, its registers read, off
//     sudo sysctl kern.surface_video=2   and its two contexts in the I/O memory unit
//     sudo sysctl kern.surface_video=3   and its firmware started: it says its version
//     sudo sysctl kern.surface_video=4   and one small H.264 picture decoded and compared
//     sudo sysctl kern.surface_video=5   and six short streams of real sizes: H.264, H.265, VP9, AV1 at 1920x1080, H.264 and ten-bit H.265 at
//                                        3840x2160, each picture compared (384 MiB of memory while it runs; not run on the device yet)
// Each does all of the ones before it and takes everything back at the end; about a minute, because every step is on the disk's log before the
// next one that could stop the machine. Nothing here runs by itself, and macOS does not use the unit yet: this only shows that it works.
// sysctl kern.surface_video answers what the last run came to: the level it reached, or minus the step that failed.
//
// The unit's own part is package/video (its licences there). This file gives it registers, memory, the secure world and the firmware file.
// The firmware is Microsoft's, from the owner's own export of this machine's Windows drivers (qcvss8480.mbn; tools/fetch-wireless-fw.py
// --local): the secure world starts no other. It fills the region the memory map keeps for it, which is why the sound buffer has moved
// (SurfaceAudio.cpp, kLowPlaces).
#include "SurfaceFirmware.h"
#include "SurfaceRails.h"
#include "VideoBringup.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/crypto/sha2.h>
#include <libkern/libkern.h>
#include <stdarg.h>
#include <string.h>
extern "C" {
#include "QcomMdt.h"
#include "QcomScm.h"
bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t val, uint64_t *fault_esr);
boolean_t pmap_valid_page(ppnum_t pn);
uint64_t surface_audio_buffer(void);
int surface_video_set(int wanted);
int surface_video_now(void);
}

namespace {
using namespace sm8750video;
constexpr uint64_t kFirmwareAt = surfaceVideo::kFirmwareAt;
constexpr uint32_t kFirmwareRoom = surfaceVideo::kFirmwareRoom;
constexpr uint32_t kMemoryService = 0x0c, kBridge = 0x1e, kBridgeOff = 0x1d, kBridgeOn = 0x1c, kInformation = 0x06;
constexpr const char kFile[] = "vss.mbn";

void publish() { __asm__ volatile("dsb sy" ::: "memory"); }
struct Here {};
}  // namespace
inline void *operator new(__SIZE_TYPE__, void *at, Here) noexcept { return at; }          // an object in memory taken at run time
namespace {

// ---- the secure world: as SurfaceAudio.cpp speaks to it -----------------------------------------------------------------------------------
#ifndef SURFACE_VIDEO_TEST
void call(uint64_t x[8])
{
    register uint64_t x0 __asm__("x0") = x[0], x1 __asm__("x1") = x[1], x2 __asm__("x2") = x[2], x3 __asm__("x3") = x[3], x4 __asm__("x4") = x[4],
                      x5 __asm__("x5") = x[5], x6 __asm__("x6") = x[6], x7 __asm__("x7") = x[7];
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                     :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    x[0] = x0;
    x[1] = x1;
    x[2] = x2;
    x[6] = x6;
}
#endif
struct Answer { int64_t error; uint64_t value, second; bool well() const { return !error && !value; } };
Answer secure(uint32_t service, uint32_t command, uint32_t kinds, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0)
{
    Answer r = {-1, 0, 0};
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t function = qcom_scm_fn(service, command), session = 0;
        for (unsigned resumed = 0; resumed < 100000; ++resumed) {
            uint64_t x[8] = {function, kinds, a, b, c, d, session, 0};
            call(x);
            r = {static_cast<int64_t>(x[0]), x[1], x[2]};
            if (r.error != QCOM_SCM_INTERRUPTED) break;
            function = QCOM_SCM_INTERRUPTED;
            session = x[6];
        }
        if (r.error != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    return r;
}

// ---- a piece of the chip's registers -------------------------------------------------------------------------------------------------------
class Piece {
    IOMemoryMap *map = nullptr;
public:
    volatile uint8_t *at = nullptr;
    bool open(uint64_t physical, uint64_t bytes, unsigned how)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        if (memory) {
            map = memory->map(static_cast<IOOptionBits>(kIOMapAnywhere) | static_cast<IOOptionBits>(how));
            memory->release();
        }
        at = map ? reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress()) : nullptr;
        return at != nullptr;
    }
    void close()
    {
        if (map) map->release();
        map = nullptr;
        at = nullptr;
    }
};

// ---- what package/video asks for (VideoBringup.h, VideoOps.h, VideoPower.h) -----------------------------------------------------------------
struct Unit {
    static constexpr unsigned kPieces = sizeof kBlocks / sizeof kBlocks[0];
    Piece piece[kPieces];
    IOBufferMemoryDescriptor *queues = nullptr, *tables = nullptr, *arena = nullptr, *header = nullptr;
    Memory given;
    QcomMdtImage image = {};
    uint8_t *file = nullptr;
    size_t fileBytes = 0;
    uint64_t headerBridge = 0;
    bool bridges = false;
    unsigned silent = 0;
    SHA256_CTX total;

    bool open()
    {
        for (unsigned n = 0; n < kPieces; ++n)
            if (!piece[n].open(kBlocks[n].base, kBlocks[n].bytes, kIOMapInhibitCache)) return false;
        return true;
    }
    void close()
    {
        for (Piece &p : piece) p.close();
        unshare(&headerBridge);
        if (file) IOFreeData(file, (fileBytes + 4095) & ~size_t(4095));
        file = nullptr;
    }
    volatile uint32_t *where(uint64_t physical)
    {
        for (unsigned n = 0; n < kPieces; ++n)
            if (physical >= kBlocks[n].base && physical < kBlocks[n].base + kBlocks[n].bytes)
                return reinterpret_cast<volatile uint32_t *>(piece[n].at + (physical - kBlocks[n].base));
        return nullptr;
    }
    uint32_t rd(uint64_t physical)
    {
        volatile uint32_t *at = where(physical);
        uint32_t v = 0;
        uint64_t why = 0;
        if (at && yoga_safe_mmio_rd32(at, &v, &why)) return v;
        if (++silent <= 20) note("%llx does not answer (%llx)", physical, why);
        return ~0u;
    }
    void wr(uint64_t physical, uint32_t v)
    {
        volatile uint32_t *at = where(physical);
        uint64_t why = 0;
        if (at && yoga_safe_mmio_wr32(at, v, &why)) return publish();
        if (++silent <= 20) note("%llx takes no write (%llx)", physical, why);
    }
    void delayUs(uint32_t us) { IODelay(us); }
    void sleepMs(uint32_t ms) { IOSleep(ms); }
    uint64_t nowUs()
    {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        return ns / 1000;
    }
    bool ladder() { return true; }                          // every register's writes are logged, once each
    void barrier() { publish(); }
    void clean(const void *, uint64_t) { publish(); }       // none of this memory is in a cache, see memory()
    void note(const char *format, ...) __attribute__((format(printf, 2, 3)))
    {
        char line[512];
        va_list list;
        va_start(list, format);
        vsnprintf(line, sizeof line, format, list);
        va_end(list);
        IOLog("Surface video: %s\n", line);
    }
    // What was logged so far is on the disk before the next step. The picture's own steps (60 and up) follow each other in time.
    void stage(int step, const char *what)
    {
        note("next: %s (step %d)", what, step);
        if (step < 60) IOSleep(2200);
    }
    void hashActive(const volatile uint8_t *base, char text[65])
    {
        SHA256_CTX sum;
        uint8_t digest[32];
        SHA256_Init(&sum);
        session::activeRows(base, [&](const uint8_t *row, unsigned bytes) { SHA256_Update(&sum, row, bytes); });
        SHA256_Final(digest, &sum);
        session::hexDigest(digest, text);
    }

    void sumStart() { SHA256_Init(&total); }
    void sumAdd(const void *from, uint32_t bytes) { SHA256_Update(&total, from, bytes); }
    void sumEnd(uint8_t digest[32]) { SHA256_Final(digest, &total); }

    // The unit's supply besides the display's, which is on: shared with the cameras, so this port's one request for it may stay.
    bool supply(bool on)
    {
        const int r = on ? surface_level_on("mxc.lvl", 256) : surface_level_off("mxc.lvl");
        note("supply mxc.lvl %s: %d%s", on ? "asked for" : "given back", r, !on && r == 1 ? ", kept: the cameras ask for it too" : "");
        return on ? !r : r >= 0;
    }
    bool way()
    {
        const char *const voters[] = {"MM1"};
        const int r = surface_bus_on(voters, 1);
        note("way to memory MM1 asked for: %d (stays until the next start)", r);
        return !r;
    }

    // Not cached on this side: then it does not matter whether the unit looks into the processor's caches, as Linux says it does.
    static IOBufferMemoryDescriptor *some(uint64_t bytes, bool onePiece)
    {
        IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMapWriteCombineCache) |
            static_cast<IOOptionBits>(kIOMemoryMapperNone) | (onePiece ? static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) : 0), bytes, 4096);
        if (m && m->prepare() != kIOReturnSuccess) {
            m->release();
            return nullptr;
        }
        if (m) bzero(m->getBytesNoCopy(), bytes);
        return m;
    }
    static uint64_t address(IOBufferMemoryDescriptor *m, uint64_t offset, uint64_t bytes)
    {
        IOByteCount run = 0;
        const uint64_t at = m->getPhysicalSegment(offset, &run, kIOMemoryMapperNone);
        return run >= bytes ? at : 0;
    }
    static uint64_t page(void *context, const volatile void *p)
    {
        Unit *u = static_cast<Unit *>(context);
        const uint8_t *at = const_cast<const uint8_t *>(static_cast<const volatile uint8_t *>(p));
        IOBufferMemoryDescriptor *const pieces[] = {u->queues, u->arena};
        for (IOBufferMemoryDescriptor *m : pieces) {
            const uint8_t *from = static_cast<const uint8_t *>(m->getBytesNoCopy());
            if (at >= from && at < from + m->getLength()) return address(m, static_cast<uint64_t>(at - from), 4096);
        }
        return 0;
    }
    bool memory(Memory &m)
    {
        const uint64_t tableBytes = 4096ull * Memory::kTablePages;
        queues = some(kUcBytes, false);
        tables = some(tableBytes, true);
        arena = some(m.arenaBytes, false);
        if (!queues || !tables || !arena) return false;
        m.queues = static_cast<volatile uint32_t *>(queues->getBytesNoCopy());
        m.tables = static_cast<uint64_t *>(tables->getBytesNoCopy());
        m.tablesAt = address(tables, 0, tableBytes);
        m.arena = static_cast<volatile uint8_t *>(arena->getBytesNoCopy());
        m.page = page;
        m.context = this;
        return m.tablesAt != 0;
    }
    void memoryBack()
    {
        IOBufferMemoryDescriptor **const pieces[] = {&queues, &tables, &arena};
        for (IOBufferMemoryDescriptor **m : pieces) {
            if (!*m) continue;
            (*m)->complete();
            (*m)->release();
            *m = nullptr;
        }
    }

    // ---- the firmware, as SurfaceAudio.cpp loads its own
    static int read(void *context, uint64_t offset, void *to, size_t bytes)
    {
        const Unit *u = static_cast<const Unit *>(context);
        if (offset > u->fileBytes || bytes > u->fileBytes - offset) return -1;
        memcpy(to, u->file + offset, bytes);
        return 0;
    }
    bool share(uint64_t at, uint64_t bytes, uint64_t *handle)
    {
        *handle = 0;
        if (!bridges) return true;
        const Answer r = secure(kMemoryService, kBridge, 4, at | 6, at | 6, bytes | 1u << 9, 3);
        if (!r.well()) note("sharing %llx bytes refused: %lld/%llx", bytes, r.error, r.value);
        *handle = r.well() ? r.second : 0;
        return r.well();
    }
    void unshare(uint64_t *handle)
    {
        if (bridges && *handle) (void)secure(kMemoryService, kBridgeOff, 1, *handle);
        *handle = 0;
    }
    int fetch()
    {
        // Its memory is not the kernel's, and the sound's buffer is not in it.
        unsigned kernels = 0;
        for (uint32_t at = 0; at < kFirmwareRoom; at += 4096) kernels += pmap_valid_page(static_cast<ppnum_t>((kFirmwareAt + at) >> 12)) ? 1u : 0u;
        const uint64_t sound = surface_audio_buffer();
        note("the firmware's memory %llx: %u pages of it are the kernel's; the sound buffer is at %llx", kFirmwareAt, kernels, sound);
        if (kernels) return -1;
        if (sound >= kFirmwareAt && sound < kFirmwareAt + kFirmwareRoom) return -2;
        int r = surface_firmware_get(kFile, &file, &fileBytes);
        if (r) {
            note("%s is not among the firmware on the system disk (%d): it comes from the owner's own Windows drivers at the build", kFile, r);
            return -10 + r;
        }
        if ((r = qcom_mdt_parse(&image, fileBytes, read, this))) return -100 + r;
        note("%s: %llu bytes, %u parts, %llu bytes of memory, made for %llx%s", kFile, static_cast<unsigned long long>(fileBytes), image.count,
             static_cast<unsigned long long>(qcom_mdt_span(&image)), static_cast<unsigned long long>(image.min_address), image.relocatable ? ", goes anywhere" : "");
        return qcom_mdt_span(&image) > kFirmwareRoom || (!image.relocatable && image.min_address != kFirmwareAt) ? -3 : 0;
    }
    int hand()
    {
        const Answer able = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED, 1, kPasId);
        const Answer rule = secure(kInformation, 1, 1, qcom_scm_fn(kMemoryService, kBridgeOn) & ~(1u << 30));
        bridges = !rule.error && rule.value == 1;
        const Answer on = bridges ? secure(kMemoryService, kBridgeOn, 0) : Answer{0, 0, 0};       // the audio driver has asked already; asked again it may say no
        note("secure world: the video processor %lld/%llx, memory sharing %lld/%llx, on %lld/%llx", able.error, able.value, rule.error, rule.value, on.error, on.value);
        if (able.error || able.value != 1) return -4;
        const uint64_t bytes = (qcom_mdt_metadata_size(&image) + 4095) & ~uint64_t(4095);
        if (!header && !(header = some(bytes, true))) return -5;
        if (header->getLength() < bytes || qcom_mdt_metadata(&image, read, this, static_cast<uint8_t *>(header->getBytesNoCopy()), bytes)) return -6;
        publish();
        const uint64_t at = address(header, 0, bytes);
        if (!at || !share(at, bytes, &headerBridge)) return -7;
        Answer r = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), kPasId, at);
        note("header accepted: %lld/%llx (%llu bytes)", r.error, r.value, bytes);
        if (!r.well()) return -8;
        if (!image.relocatable) return 0;
        r = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP, 3, kPasId, kFirmwareAt, qcom_mdt_span(&image));
        note("memory accepted: %lld/%llx", r.error, r.value);
        return r.well() ? 0 : -9;
    }
    int place()
    {
        Piece to;
        if (!to.open(kFirmwareAt, kFirmwareRoom, kIOMapWriteCombineCache)) return -1;
        int r = 0;
        for (unsigned i = 0; i < image.count && !r; ++i) {
            const QcomMdtSegment &s = image.segment[i];
            uint64_t at = 0;
            if (!s.load) continue;
            if (s.file_size > s.memory_size || s.file_offset > fileBytes || s.file_size > fileBytes - s.file_offset || qcom_mdt_place(&image, i, kFirmwareAt, kFirmwareRoom, &at) ||
                at > kFirmwareRoom || s.memory_size > kFirmwareRoom - at) { r = -2; break; }
            uint8_t *target = const_cast<uint8_t *>(to.at) + at;
            memcpy(target, file + s.file_offset, s.file_size);
            bzero(target + s.file_size, s.memory_size - s.file_size);
            IOSleep(1);
        }
        publish();
        to.close();                                         // from the next call on this memory is the video processor's
        return r;
    }
    int go()
    {
        uint64_t handle = 0;
        if (!share(kFirmwareAt, qcom_mdt_span(&image), &handle)) return -1;
        const Answer r = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_AND_RESET, 1, kPasId);
        unshare(&handle);
        unshare(&headerBridge);
        note("checked and started: %lld/%llx", r.error, r.value);
        return r.well() ? 0 : -2;
    }
    int stop()
    {
        const Answer r = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1, kPasId);
        unshare(&headerBridge);
        note("stopped: %lld/%llx", r.error, r.value);
        return r.well() ? 0 : -1;
    }
    int firmware(FirmwareStep step)
    {
        switch (step) {
        case FirmwareStep::Fetch: return fetch();
        case FirmwareStep::Hand: return hand();
        case FirmwareStep::Place: return place();
        case FirmwareStep::Go: return go();
        case FirmwareStep::Stop: return stop();
        }
        return -1;
    }
    int range(unsigned n)
    {
        const surfaceVideo::Range &x = surfaceVideo::kRanges[n];
        const Answer r = secure(kMemoryService, kCmdProtectVideo, 4, x.id, 0, x.at, x.bytes);
        note("addresses %x, %x bytes, as kind %u: %lld/%llx", x.at, x.bytes, x.id, r.error, r.value);
        return r.well() ? 0 : -1;
    }
};

struct Run { Unit unit; Bringup<Unit> video; Run() : video(unit) {} };
Run *gRun;                                                  // stays when something of a run could not be taken back
int gBusy, gWanted, gNow;

void body(void *, wait_result_t)
{
    const int level = gWanted;
    Run *run = static_cast<Run *>(IOMallocZero(sizeof(Run)));
    int r = kErrNoMemory;
    if (run) {
        gRun = new (run, Here{}) Run;
        IOLog("Surface video: level %d of 5: every step is named before it is taken, about two seconds each\n", level);
        r = run->unit.open() ? run->video.run(static_cast<unsigned>(level)) : int(kErrNoMemory);
        run->unit.close();
        const bool kept = run->unit.queues || run->unit.tables || run->unit.arena;
        IOLog("Surface video: level %d: %s%s (%d)%s\n", level, r ? "NOT PASSED: " : "PASSED: ", r ? errorName(r) : run->video.version, r,
              kept ? "; something could not be taken back: not again before the next start" : "");
        if (!kept) {
            if (run->unit.header) {
                run->unit.header->complete();
                run->unit.header->release();
            }
            IOFree(run, sizeof(Run));
            gRun = nullptr;
        }
    }
    gNow = r ? r : level;
    __atomic_store_n(&gBusy, 0, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
}  // namespace

// 0 on its way, 1 not one of these, 2 the one before is still under way or could not be taken back.
extern "C" int surface_video_set(int wanted)
{
    if (wanted < 1 || wanted > 5) return 1;
    int idle = 0;
    if (!__atomic_compare_exchange_n(&gBusy, &idle, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 2;
    thread_t thread = nullptr;
    gWanted = wanted;
    if (gRun || kernel_thread_start(body, nullptr, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&gBusy, 0, __ATOMIC_RELEASE);
        return 2;
    }
    thread_deallocate(thread);
    return 0;
}
extern "C" int surface_video_now(void) { return gNow; }
