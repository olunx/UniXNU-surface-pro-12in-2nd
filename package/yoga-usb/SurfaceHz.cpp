// SPDX-License-Identifier: GPL-2.0-only
// The built-in screen at 90 Hz in place of 60, by hand (2026-12-28; not run on the device yet):
//
//     sudo sysctl kern.surface_hz=90     try it for 20 seconds, then back to what the firmware set up
//     sudo sysctl kern.surface_hz=91     stay there until kern.surface_hz=60 or the next start
//     sudo sysctl kern.surface_hz=60     back
//
// The picture is the firmware's and stays it: same memory, same path, same timing interface. The panel's own list (read in boot 46) has two
// timings, and they differ in one number only: 2196x1464 in 2356x1510 with the same blanking, 213.46 MHz of pixels or 320.19 MHz, which is
// one and a half times as much. So the pixel clock's divider M goes up by half (2938 to 4407 of 18581: whole numbers), the pixel clock's
// ratio to the link's, which the panel is told with every frame, goes up with it, and the link packs its units differently (Linux's
// own algorithm, SurfaceHzTables.h). The link's rate stays: 90 Hz needs 7.68 of its 8.64 Gbit/s, and nothing is trained anew.
//
// The order is Linux's for a new mode on a running link (msm_dp_bridge_atomic_disable, dpu_encoder_phys_vid_disable,
// msm_dp_ctrl_on_stream): the link sends its idle pattern, the timing interface stops at a frame's end, the clock and the link's words are
// changed, the link is told to send video again, the timing interface starts. The words put back are the ones found, not computed ones.
// If the interface makes no frames afterwards, or the panel says it has lost the link, the found words go back at once.
//
// What this does not do yet: macOS still draws 60 pictures a second (the display driver's timer), so motion looks no smoother. This
// answers whether panel, link and clocks do it at all.
#include "SurfaceLook.h"
#include "SurfaceLookTables.h"
#include "SurfaceHzTables.h"
#include "surface_dp_aux.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>

extern "C" {
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t value, uint64_t *fault_esr);
int surface_hz_set(int wanted);
int surface_hz_now(void);
}

using namespace surfaceLook;
using namespace surfaceHz;
namespace {
uint32_t gFaults;                                           // accesses that did not answer
class Block {
    IOMemoryMap *map = nullptr;
    volatile uint8_t *at = nullptr;
public:
    Block(uint64_t physical, uint32_t bytes)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (map) at = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    }
    ~Block() { if (map) map->release(); }
    explicit operator bool() const { return at != nullptr; }
    uint32_t read(uint32_t offset) const
    {
        uint32_t v = 0;
        uint64_t esr = 0;
        if (yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(at + offset), &v, &esr)) return v;
        ++gFaults;
        return 0xffffffffu;
    }
    void write(uint32_t offset, uint32_t v) const
    {
        uint64_t esr = 0;
        if (!yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(at + offset), v, &esr)) ++gFaults;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};
uint64_t milliseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
uint32_t sideRead(void *c, uint32_t at) { return static_cast<const Block *>(c)->read(at); }
void sideWrite(void *c, uint32_t at, uint32_t v) { static_cast<const Block *>(c)->write(at, v); }
void sideWait(void *, uint32_t us) { if (us >= 1000) IOSleep((us + 999) / 1000); else IODelay(us); }

struct Words { uint32_t m, n, video, boundary, unit, boundary2; };   // all that differs between the two rates
Words gFound;                                               // the firmware's, taken before the first change
bool gHaveFound;
volatile int gNow = 60, gWanted, gBusy;

constexpr uint32_t kAcross = 2356, kDown = 1510;            // the panel's timing, blanking included, in both rates
constexpr uint32_t kCoreNeeded = 313000;                    // kHz: a full-width picture of kDown lines 90 times a second, and Linux's 5 % on top

struct Screen {
    Block clocks{kDispcc, 0x10000}, dpu{kDpu, 0x93000}, link{kDp3, 0x2000};
    explicit operator bool() const { return clocks && dpu && link; }
    Words words() const
    {
        return {clocks.read(kDispPixelSource + kSourceM) & 0xffff, clocks.read(kDispPixelSource + kSourceN) & 0xffff, link.read(kDpMvid), link.read(kDpBoundary), link.read(kDpUnit), link.read(kDpBoundary2)};
    }
    // Tenths of a hertz, from the timing interface's own count of frames.
    uint32_t rate(unsigned ms) const
    {
        const uint32_t before = dpu.read(kIntf + kIntfFrames);
        const uint64_t began = milliseconds();
        IOSleep(ms);
        const uint32_t frames = dpu.read(kIntf + kIntfFrames) - before;
        const uint64_t took = milliseconds() - began;
        return took && !gFaults ? static_cast<uint32_t>(frames * 10000ull / took) : 0;
    }
    bool wait(const Block &b, uint32_t at, uint32_t mask, uint32_t value, unsigned ms) const
    {
        for (unsigned n = 0; n < ms && !gFaults; ++n) {
            if ((b.read(at) & mask) == value) return true;
            IOSleep(1);
        }
        return (b.read(at) & mask) == value && !gFaults;
    }
    // The controller's two notes: read as they are, taken back by writing them one bit up; the bits two up (who is told) stay.
    void takeBack() const
    {
        const uint32_t notes = kDpVideoReady | kDpIdleSent;
        link.write(kDpStatus2, (link.read(kDpStatus2) & notes << 2) | notes << 1);
    }
    void put(const Words &w, const char *what) const
    {
        takeBack();
        link.write(kDpState, kDpPushIdle);
        const bool idle = wait(link, kDpStatus2, kDpIdleSent, kDpIdleSent, 60);
        dpu.write(kIntf + kIntfEnable, 0);
        const bool stopped = wait(dpu, kIntf + kIntfStatus, 1, 0, 60);
        clocks.write(kDispPixelSource + kSourceM, w.m);
        clocks.write(kDispPixelSource + kSourceN, w.n);
        clocks.write(kDispPixelSource, clocks.read(kDispPixelSource) | kSourceUpdate);
        const bool taken = wait(clocks, kDispPixelSource, kSourceUpdate, 0, 10);
        link.write(kDpMvid, w.video);
        link.write(kDpBoundary, w.boundary);
        link.write(kDpUnit, w.unit);
        link.write(kDpBoundary2, w.boundary2);
        takeBack();
        link.write(kDpState, kDpSendVideo);
        const bool video = wait(link, kDpStatus2, kDpVideoReady, kDpVideoReady, 60);
        dpu.write(kIntf + kIntfEnable, 1);
        IOLog("Surface 90 Hz: %s: idle pattern %s, timing %s, clock %s, link %s for video (ready %x), %u accesses not answered\n", what, idle ? "sent" : "NOT reported", stopped ? "stopped" : "NOT stopped",
              taken ? "taken" : "NOT taken", video ? "ready" : "NOT reported ready", link.read(kDpReady), gFaults);
    }
    // What the panel says of the link: lanes 0 and 1, 2 and 3, all aligned, and whether it is in step with the picture.
    bool panelContent() const
    {
        const surface_dp_aux_io io = {const_cast<Block *>(&link), sideRead, sideWrite, sideWait};
        surface_dp_aux_count count = {};
        uint8_t said[8] = {};
        const uint32_t how = surface_dp_aux(&io, &count, 1, 1, 0x200, said, 8, 4);
        const bool well = !how && said[2] == 0x77 && said[3] == 0x77 && (said[4] & 1);
        IOLog("Surface 90 Hz: the panel says of the link: %02x %02x %02x, in step %x (%x): %s\n", said[2], said[3], said[4], said[5], how, how ? "no answer" : well ? "good" : "LOST");
        return how || well;                                 // no answer is no reason to go back; the frames are
    }
};

const char *refusal(const Screen &s)
{
    const uint32_t core = s.clocks.read(kDispMdp), config = s.clocks.read(kDispMdpSource + 4), l = s.clocks.read(kPllL), alpha = s.clocks.read(kPllAlpha), pixel = s.clocks.read(kDispPixelSource + 4);
    const uint32_t divide = ((config & 0x1f) + 1) / 2, source = config >> 8 & 7;
    const uint32_t khz = source == 1 && divide ? static_cast<uint32_t>((19200ull * (l & 0xffff) + (19200ull * (alpha & 0xffff) >> 16)) / divide) : 0;
    IOLog("Surface 90 Hz: core clock %x, source %x, oscillator %x/%x: %u kHz, %u needed\n", core, config, l, alpha, khz, kCoreNeeded);
    if (gFaults) return "the display's clock block does not answer";
    constexpr uint32_t branches[] = {kDispAhb, kDispMdp, kDispAux, kDispLink, kDispLinkBus, kDispPixel};
    for (const uint32_t c : branches) if (!runs(s.clocks.read(c))) return "one of the display's clocks stands still";
    if (khz < kCoreNeeded) return "the display block's core clock is too slow for 90 Hz (it would have to be raised first)";
    const auto at = [&](uint32_t offset) { return s.dpu.read(kIntf + offset); };
    const Timing t = timing(at(kIntfHsync), at(kIntfVperiod), at(kIntfVstart), at(kIntfVend), at(kIntfHdisplay), at(kIntfConfig2));
    if (!(at(kIntfEnable) & 1) || t.across != kAcross || t.down != kDown) return "the timing interface is not as the panel's list has it";
    const Words w = s.words();
    IOLog("Surface 90 Hz: as found: pixel clock source %x, m %x n %x, of the link's %x/%x, units %x %x %x (Linux's for 60 Hz: %x %x %x)\n", pixel, w.m, w.n, w.video, s.link.read(kDpNvid), w.boundary, w.unit,
          w.boundary2, kUnits60.boundary, kUnits60.unit, kUnits60.boundary2);
    if (gFaults) return "a block does not answer";
    const uint32_t of = (~w.n & 0xffff) + w.m, khzNow = pixelClock(10, w.video, s.link.read(kDpNvid));
    if ((pixel >> 12 & 3) != 2 || !w.m || w.m & 1 || w.video & 1 || w.m * 3 / 2 >= of || of > 0xffff) return "the pixel clock's divider is not one that takes half as much again";
    if (khzNow < 213000 || khzNow > 214000) return "the link is not at 60 Hz";
    return nullptr;
}

void body(void *, wait_result_t)
{
    const int wanted = gWanted;
    gFaults = 0;
    {
        const Screen s{};
        const bool up = wanted >= 90;
        const char *no = !s ? "a block cannot be mapped" : up && gNow == 60 ? refusal(s) : !up && !gHaveFound ? "nothing was changed" : nullptr;
        if (no) IOLog("Surface 90 Hz: not done: %s\n", no);
        else if (up && gNow == 60) {
            gFound = s.words();
            gHaveFound = true;
            const uint32_t m = gFound.m * 3 / 2, of = (~gFound.n & 0xffff) + gFound.m;
            const Words fast = {m, ~(of - m) & 0xffff, gFound.video * 3 / 2, kUnits90.boundary, kUnits90.unit, kUnits90.boundary2};
            const uint32_t before = s.rate(1000);
            s.put(fast, "to 90 Hz");
            const uint32_t after = s.rate(1000);
            const bool well = s.panelContent() && after >= 880 && after <= 920;
            IOLog("Surface 90 Hz: %u.%u Hz before, %u.%u Hz now: %s\n", before / 10, before % 10, after / 10, after % 10, well ? "IT RUNS" : "it does not; back");
            gNow = well ? 90 : 60;
            if (well && wanted == 90) {
                IOSleep(18000);
                const uint32_t last = s.rate(1000);
                IOLog("Surface 90 Hz: over: %u.%u Hz to the end\n", last / 10, last % 10);
                (void)s.panelContent();
            }
            if (!well || wanted == 90) {
                s.put(gFound, "back to 60 Hz");
                gNow = 60;
            }
        } else if (!up) {
            s.put(gFound, "back to 60 Hz");
            gNow = 60;
        }
        if (!no && gNow == 60) {
            uint32_t rate = s.rate(1000);
            if (rate < 550) {                               // the found words once more
                s.put(gFound, "back to 60 Hz, again");
                rate = s.rate(1000);
            }
            IOLog("Surface 90 Hz: %u.%u Hz again\n", rate / 10, rate % 10);
            (void)s.panelContent();
        }
    }
    __atomic_store_n(&gBusy, 0, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
}  // namespace

// 60, 90 (20 seconds) or 91 (stays). 0 done or on its way, 1 not one of these, 2 the one before is still under way.
extern "C" int surface_hz_set(int wanted)
{
    if (wanted != 60 && wanted != 90 && wanted != 91) return 1;
    int idle = 0;
    if (!__atomic_compare_exchange_n(&gBusy, &idle, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 2;
    gWanted = wanted;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&gBusy, 0, __ATOMIC_RELEASE);
        return 2;
    }
    thread_deallocate(thread);
    return 0;
}
extern "C" int surface_hz_now(void) { return gNow; }
