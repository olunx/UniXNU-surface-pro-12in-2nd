// SPDX-License-Identifier: BSD-2-Clause-Patent
// Built by tests/surface-video-kernel.sh: SurfaceVideo.cpp itself (kern.surface_video) on the model of tests/surface-video.cpp, with a kernel and a
// secure world made up here: memory in scattered pages by physical address, registers that are reached through mappings alone, and a firmware
// file of three parts whose bytes have to be in the unit's memory when the secure world is asked to check them.
#define main portable
#include "surface-video.cpp"
#undef main
#include <stdlib.h>
#include <strings.h>
extern "C" {
#include "QcomMdt.h"
#include "QcomScm.h"
}
typedef uint32_t IOOptionBits, ppnum_t;
typedef uint64_t IOByteCount;
typedef int wait_result_t, boolean_t, kern_return_t;
typedef struct thread *thread_t;
enum { kIOMapAnywhere = 1, kIOMapInhibitCache = 0x100, kIOMapWriteCombineCache = 0x400, kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10, kIOMemoryMapperNone = 0x800,
       kIOReturnSuccess = 0, KERN_SUCCESS = 0 };
static void *const kernel_task = nullptr;

static Machine *chip;
static std::string said;
static std::map<uint64_t, std::vector<uint8_t>> memory;     // physical pages
static unsigned maps, buffers, files, objects, bridgesUp, threads;
static std::vector<uint8_t> image;                          // the firmware file
static uint64_t soundAt;
static uint32_t kernelsPage;
static int refuse;                                          // the secure world's command that is refused
static bool twice;                                          // sharing is on already, and it says so
static std::vector<std::string> asked;                      // of the secure world, in order
static bool handed, setUp;

static uint8_t *page(uint64_t at)
{
    auto &p = memory[at & ~4095ull];
    if (p.empty()) p.resize(4096);
    return p.data() + (at & 4095);
}
// Mappings: registers are numbers the model looks at, never memory; a real access to them would crash here.
constexpr uint64_t kRegisters = 0x700000000000ull;
struct IOMemoryMap {
    uint64_t at; std::vector<uint8_t> *copy; uint64_t physical;
    uint64_t getVirtualAddress() const { return at; }
    void release();
};
struct IODeviceMemory {
    uint64_t at, bytes;
    static IODeviceMemory *withRange(uint64_t at, uint64_t bytes) { return new IODeviceMemory{at, bytes}; }
    IOMemoryMap *map(IOOptionBits how)
    {
        ++maps;
        if (how & kIOMapInhibitCache) return new IOMemoryMap{kRegisters + at, nullptr, at};
        auto *copy = new std::vector<uint8_t>(bytes, 0xee);
        return new IOMemoryMap{reinterpret_cast<uint64_t>(copy->data()), copy, at};
    }
    void release() { delete this; }
};
void IOMemoryMap::release()
{
    --maps;
    if (copy) for (size_t i = 0; i < copy->size(); i += 4096) memcpy(page(physical + i), copy->data() + i, 4096);
    delete copy;
    delete this;
}
struct IOBufferMemoryDescriptor {
    uint8_t *bytes; uint64_t size, base, step; bool prepared = false;
    static std::map<uint64_t, uint8_t *> where;             // physical page -> this side's
    static IOBufferMemoryDescriptor *inTaskWithOptions(void *, IOOptionBits how, uint64_t size, uint64_t)
    {
        static uint64_t next = 0x880000000ull;
        size = (size + 4095) & ~4095ull;
        auto *m = new IOBufferMemoryDescriptor{static_cast<uint8_t *>(aligned_alloc(4096, size)), size, next, how & kIOMemoryPhysicallyContiguous ? 4096u : 12288u};
        CHECK(how & kIOMapWriteCombineCache);
        memset(m->bytes, 0xee, size);
        for (uint64_t i = 0; i < size; i += 4096) where[m->base + i / 4096 * m->step] = m->bytes + i;
        next += size / 4096 * m->step + 4096;
        ++buffers;
        return m;
    }
    int prepare() { prepared = true; return 0; }
    void complete() { prepared = false; }
    void release()
    {
        CHECK(!prepared);
        for (uint64_t i = 0; i < size; i += 4096) where.erase(base + i / 4096 * step);
        free(bytes);
        --buffers;
        delete this;
    }
    void *getBytesNoCopy() { return bytes; }
    uint64_t getLength() const { return size; }
    uint64_t getPhysicalSegment(uint64_t offset, IOByteCount *run, IOOptionBits)
    {
        *run = step == 4096 ? size - offset : 4096 - (offset & 4095);
        return base + offset / 4096 * step + (offset & 4095);
    }
};
std::map<uint64_t, uint8_t *> IOBufferMemoryDescriptor::where;
static uint8_t *physical(uint64_t at)
{
    auto i = IOBufferMemoryDescriptor::where.find(at & ~4095ull);
    return i == IOBufferMemoryDescriptor::where.end() ? nullptr : i->second + (at & 4095);
}

struct Ended {};
extern "C" {
void IOLog(const char *f, ...) { char b[700]; va_list v; va_start(v, f); vsnprintf(b, sizeof b, f, v); va_end(v); said += b; if (getenv("VIDEO_ECHO")) fputs(b, stdout); }
void IOSleep(unsigned ms) { chip->clock += 1000ull * ms; }
void IODelay(unsigned us) { chip->clock += us; }
uint64_t mach_absolute_time(void) { return chip->clock * 1000; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
void *IOMallocZero(size_t n) { ++objects; return calloc(1, n); }
void IOFree(void *p, size_t) { --objects; free(p); }
void IOFreeData(void *p, size_t) { --files; free(p); }
int kernel_thread_start(void (*body)(void *, wait_result_t), void *, thread_t *) { ++threads; try { body(nullptr, 0); } catch (Ended &) {} return 0; }
void thread_deallocate(thread_t) {}
void thread_terminate(thread_t) { throw Ended(); }
thread_t current_thread(void) { return nullptr; }
boolean_t pmap_valid_page(ppnum_t p) { return p == kernelsPage; }
uint64_t surface_audio_buffer(void) { return soundAt; }
bool yoga_safe_mmio_rd32(const volatile uint32_t *a, uint32_t *v, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(a);
    CHECK(at > kRegisters && maps == 4);
    *v = chip->rd(at - kRegisters);
    return *v != ~0u;
}
bool yoga_safe_mmio_wr32(volatile uint32_t *a, uint32_t v, uint64_t *) { chip->wr(reinterpret_cast<uint64_t>(a) - kRegisters, v); return true; }
int surface_level_on(const char *name, unsigned level) { CHECK(!strcmp(name, "mxc.lvl") && level == 256); chip->supplyOn = true; return 0; }
int surface_level_off(const char *) { chip->supplyOn = false; return 1; }
int surface_bus_on(const char *const *names, unsigned count) { CHECK(count == 1 && !strcmp(names[0], "MM1")); return 0; }
}
int surface_firmware_get(const char *name, uint8_t **data, size_t *size)
{
    CHECK(!strcmp(name, "vss.mbn"));
    if (image.empty()) return -4;
    *data = static_cast<uint8_t *>(malloc((image.size() + 4095) & ~size_t(4095)));
    memcpy(*data, image.data(), *size = image.size());
    ++files;
    return 0;
}
constexpr uint32_t kSpan = 0xbff000, kParts[2][3] = {{0, 9000, 0x4000}, {0x5000, 5001, 0xbfa000}};   // where, bytes in the file, bytes in memory
static void makeImage(bool relocatable = true)
{
    image.assign(0x9000, 0);
    uint32_t w[13 + 4 * 8] = {0x464c457f, 0x00010101, 0, 0, 0x00a40002, 1, 0xf500000, 52, 0, 0, 0x00200034, 4, 0};
    const uint32_t more = relocatable ? QCOM_MDT_RELOCATABLE : 0;
    const uint32_t parts[4][8] = {{0, 0, 0, 0, 52 + 128, 0, 7u << 24, 0}, {0, 0x1000, 0, 0, 500, 0x1000, QCOM_MDT_TYPE_HASH, 4096},
                                  {1, 0x2000, 0, 0xf500000 + kParts[0][0], kParts[0][1], kParts[0][2], 5 | more, 4096},
                                  {1, 0x5000, 0, 0xf500000 + kParts[1][0], kParts[1][1], kParts[1][2], 6 | more, 4096}};
    memcpy(w + 13, parts, sizeof parts);
    memcpy(image.data(), w, sizeof w);
    for (unsigned i = 0x1000; i < 0x9000; ++i) image[i] = uint8_t(i * 7 + (i >> 8));
}
namespace {
void call(uint64_t x[8])
{
    const uint64_t f = x[0], a = x[2], b = x[3], c = x[4], d = x[5];
    x[0] = x[1] = x[2] = 0;
    auto is = [&](uint32_t service, uint32_t command) { return f == qcom_scm_fn(service, command); };
    auto say = [&](const char *what, int number) { asked.push_back(what); if (refuse == number) x[1] = 5; };
    if (is(6, 1)) { x[1] = 1; return; }
    if (is(12, 0x1c)) { x[1] = twice ? 7 : 0; return; }
    if (is(12, 0x1e)) { ++bridgesUp; x[2] = 0x77; return; }
    if (is(12, 0x1d)) { CHECK(bridgesUp && a == 0x77); --bridgesUp; return; }
    if (is(12, 8)) {
        CHECK(!b && asked.back() != "header");
        for (unsigned n = 0; n < 3; ++n) if (a == surfaceVideo::kRanges[n].id) CHECK(c == surfaceVideo::kRanges[n].at && d == surfaceVideo::kRanges[n].bytes && !chip->range(n));
        return say("range", 6);
    }
    CHECK(f >> 30 && (f >> 8 & 0xff) == 2 && a == 9);
    if (is(2, 7)) { x[1] = 1; return; }
    if (is(2, 1)) {                                          // the header in one piece: the ELF's own and the parts' sums after it
        const uint8_t *h = physical(b);
        CHECK(bridgesUp && h && !memcmp(h, image.data(), 180) && !memcmp(h + 180, image.data() + 0x1000, 500));
        handed = true;
        return say("header", 2);
    }
    if (is(2, 2)) { CHECK(handed && b == 0x92900000 && c == kSpan); setUp = true; return say("memory", 3); }
    if (is(2, 5)) {
        CHECK(handed && setUp && bridgesUp == 2);
        for (const auto &part : kParts) {
            bool same = true;
            for (uint32_t i = 0; i < part[2]; ++i) same = same && *page(0x92900000ull + part[0] + i) == (i < part[1] ? image[(part[0] ? 0x5000 : 0x2000) + i] : 0);
            CHECK(same);
        }
        chip->placed = true;
        (void)chip->firmware(FirmwareStep::Go);
        return say("start", 4);
    }
    if (is(2, 6)) { (void)chip->firmware(FirmwareStep::Stop); return say("stop", 5); }
    CHECK(false);
}
}
#include "surface-video-under-test.h"

static bool heard(const char *text) { return said.find(text) != std::string::npos; }
static int go(int level, Faults f = {})
{
    delete chip;
    chip = new Machine(f);
    chip->chip = physical;
    said.clear();
    asked.clear();
    memory.clear();
    handed = setUp = false;
    CHECK(surface_video_set(level) == 0);
    CHECK(!maps && !files && !bridgesUp && !chip->violations);
    if (!gRun) CHECK(!buffers && !objects && !chip->running);
    return surface_video_now();
}

int main()
{
    soundAt = 0x928f0000;
    makeImage();
    CHECK(surface_video_set(0) == 1 && surface_video_set(6) == 1 && !threads);
    CHECK(go(1) == 1 && asked.empty() && heard("level 1: PASSED") && chip->clock > 10 * 2200000ull);
    CHECK(go(2) == 2 && heard("supply mxc.lvl given back: 1, kept"));
    CHECK(go(3) == 3 && heard("level 3: PASSED: ") && heard("video-firmware.3.6-aeb98f00 (0)"));
    CHECK((asked == std::vector<std::string>{"header", "memory", "start", "range", "range", "range", "stop"}));
    twice = true;                                           // the audio driver has switched the sharing on before
    CHECK(go(4) == 4 && heard("picture: DONE") && chip->pictures == 1);
    if (getenv("SURFACE_VIDEO_PICTURES")) CHECK(go(5) == 5 && heard("streams: 6 of 6 right") && chip->pictures == 25);
    // What is wrong with the file or the memory is seen before anything is switched on.
    const auto good = image;
    for (int n = 0; n < 5; ++n) {
        image = good;
        kernelsPage = 0;
        soundAt = 0;                                        // no sound yet: no buffer
        if (n == 0) image.clear();
        if (n == 1) image[0] = 0;
        if (n == 2) kernelsPage = 0x92a00;
        if (n == 3) soundAt = 0x934f0000;
        if (n == 4) makeImage(false);                       // made for one place, and that is not this machine's
        CHECK(go(4) == kErrFwFile && asked.empty() && !heard("supply"));
    }
    image = good;
    const int answers[] = {kErrScm, kErrScm, kErrScm};
    for (int n = 2; n < 5; ++n) { refuse = n; CHECK(go(4) == answers[n - 2] && chip->supplyOn == false); }
    refuse = 6; CHECK(go(4) == kErrScm);
    refuse = 0;
    Faults f;
    f.silent = true; CHECK(go(3, f) == kErrHfiTimeout);
    f = {}; f.badPicture = true; CHECK(go(4, f) == kErrHfi && heard("NOT PASSED"));
    CHECK(go(4) == 4);
    refuse = 5;                                             // it does not stop: its memory stays, and there is no further try
    CHECK(go(3) == kErrSmmu && heard("not again before the next start") && gRun && buffers == 4 && surface_video_set(1) == 2);
    if (failures) return 1;
    std::printf("PASS: kern.surface_video: its levels, a file or memory that is not right, refusals of the secure world, and a firmware that does not stop\n");
}
