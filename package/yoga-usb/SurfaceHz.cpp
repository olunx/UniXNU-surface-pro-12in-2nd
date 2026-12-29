// SPDX-License-Identifier: GPL-2.0-only
// The built-in screen at 90 Hz in place of 60, by hand (2026-12-28; not run on the device yet):
//
//     sudo sysctl kern.surface_hz=90     try it for 20 seconds, in three parts (below), then back to what the firmware set up
//     sudo sysctl kern.surface_hz=91     stay there until kern.surface_hz=60 or the next start; macOS is told of 90 refreshes a second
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
// 2026-12-29, after its first run on the machine (build 9086de5, boot 50): 88.9 and 90.0 Hz counted, the link good all along, back in order; and the
// owner saw the picture flicker for the whole 20 seconds. So the frames are made and what is in them is not right all the time. The usual
// cause is that the display block does not get its pixels out of memory in time (an underrun: a line is due, and the interface sends
// a colour of its own); nothing here looked for it. Now the interface's note of it is counted, and the panel is asked for its own checksums of
// the pictures it gets (DisplayPort's test registers): the same picture has the same one. And the 20 seconds are three parts, one more thing
// in each, so that one try says what it takes:
//     1  as in boot 50;
//     2  with all the memory bandwidth there is asked for (the firmware asked for what 60 Hz needs, or for something else: it cannot be read);
//     3  and the display block's core clock at 505 in place of 337 MHz (Linux takes 337 for this), at the supply level Linux names for up to 532.
// The bandwidth stays asked for until the next start (there is no telling what to put back); 91 has it and the faster clock from the start.
//
// What this does not do yet: macOS still draws 60 pictures a second (the display driver's timer), so motion looks no smoother. This
// answers whether panel, link and clocks do it at all.
#include "SurfaceLook.h"
#include "SurfaceLookTables.h"
#include "SurfaceHzTables.h"
#include "SurfaceRails.h"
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
unsigned surface_hz_tick(void);
int surface_screen_rest_ready(void);
int surface_screen_rest(int rest);
void surface_screen_rest_report(void);
}

using namespace surfaceLook;
using namespace surfaceHz;
namespace {
uint32_t gFaults;                                           // accesses that did not answer
bool gMayNotSleep;                                          // the last core on its way into a sleep of the system or out of it (surface_screen_rest)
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
    explicit Block(volatile uint8_t *mapped) : at(mapped) {}      // somebody else's, for the length of a call
    ~Block() { if (map) map->release(); }
    volatile uint8_t *keep() { map = nullptr; return at; }       // stays mapped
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
constexpr uint32_t kTestStart = 0x270, kTestSums = 0x240, kTestCan = 0x20;     // DisplayPort's TEST_SINK, TEST_CRC_R_CR and (at 0x246) TEST_CRC_SUPPORTED
constexpr uint32_t kCoreNeeded = 313000;                    // kHz: a full-width picture of kDown lines 90 times a second, and Linux's 5 % on top

struct Kept { volatile uint8_t *clocks, *dpu, *link; } gKept;
struct Screen {
    Block clocks, dpu, link;
    Screen() : clocks{kDispcc, 0x10000}, dpu{kDpu, 0x93000}, link{kDp3, 0x2000} {}
    explicit Screen(const Kept &k) : clocks{k.clocks}, dpu{k.dpu}, link{k.link} {}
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
            if (gMayNotSleep) IODelay(1000);
            else IOSleep(1);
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
    // The interface's notes for so long: frames begun, and how often a look (every 4 ms, so two or three to a frame) found that pixels had been missing.
    struct Count { uint32_t looks, frames, missing; };
    Count watch(unsigned ms) const
    {
        Count c = {};
        const uint64_t until = milliseconds() + ms;
        dpu.write(kNotesClear, kNoteUnderrun | kNoteFrame);
        while (milliseconds() < until && !gFaults) {
            IOSleep(4);
            const uint32_t now = dpu.read(kNotes) & (kNoteUnderrun | kNoteFrame);
            ++c.looks;
            if (now & kNoteFrame) ++c.frames;
            if (now & kNoteUnderrun) ++c.missing;
            if (now) dpu.write(kNotesClear, now);
        }
        return c;
    }
    // The panel's checksums of twelve pictures: how many differ from the one before. -1: it has none, or does not answer.
    int differing() const
    {
        const surface_dp_aux_io io = {const_cast<Block *>(&link), sideRead, sideWrite, sideWait};
        surface_dp_aux_count count = {};
        uint8_t on = 1, off = 0, said[7] = {}, before[6] = {};
        if (surface_dp_aux(&io, &count, 1, 1, kTestSums, said, 7, 4) || !(said[6] & kTestCan) || surface_dp_aux(&io, &count, 1, 0, kTestStart, &on, 1, 4)) return -1;
        int differ = 0;
        bool well = true;
        IOSleep(60);
        for (unsigned n = 0; n < 12 && well; ++n) {
            well = !surface_dp_aux(&io, &count, 1, 1, kTestSums, said, 7, 4) && (said[6] & 0xf);
            bool same = true;
            for (unsigned i = 0; i < 6; ++i) { same &= said[i] == before[i]; before[i] = said[i]; }
            if (n && !same) ++differ;
            IOSleep(20);
        }
        (void)surface_dp_aux(&io, &count, 1, 0, kTestStart, &off, 1, 4);
        return well ? differ : -1;
    }
    void part(const char *what, unsigned ms) const
    {
        const Count c = watch(ms);
        const int differ = differing();
        IOLog("Surface 90 Hz: %s: pixels missing at %u of %u looks (%u frames seen); the panel's checksums: %d of 11 differ from the one before\n", what, c.missing, c.looks, c.frames, differ);
    }
    // How the pictures are fetched, as the firmware set it: the first pipe in use, and the interface.
    void fetching() const
    {
        for (const uint32_t p : kPipes) {
            if (!dpu.read(p + kPipeSize) || !dpu.read(p + kPipeAddress)) continue;
            IOLog("Surface 90 Hz: pipe %x: size %x, urgent %x, safe %x, order %x %x (%x); the interface's early fetch %x, its colour for missing pixels %x\n", p, dpu.read(p + kPipeSize), dpu.read(p + kPipeDanger),
                  dpu.read(p + kPipeSafe), dpu.read(p + kPipeOrder), dpu.read(p + kPipeOrder + 4), dpu.read(p + kPipeOrderHow), dpu.read(kIntf + kIntfFetch), dpu.read(kIntf + kIntfUnderrunColour));
            return;
        }
    }
    // The core clock's divider of its oscillator, in halves less one: 3 is by two, 5 (the firmware's) by three.
    void core(uint32_t halves) const
    {
        const uint32_t config = clocks.read(kDispMdpSource + 4);
        clocks.write(kDispMdpSource + 4, (config & ~0x1fu) | halves);
        clocks.write(kDispMdpSource, clocks.read(kDispMdpSource) | kSourceUpdate);
        const bool taken = wait(clocks, kDispMdpSource, kSourceUpdate, 0, 10);
        IOLog("Surface 90 Hz: core clock %x to %x: %s\n", config, clocks.read(kDispMdpSource + 4), taken ? "taken" : "NOT taken");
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

void memory()
{
    static const char *const ways[] = {"MM0", "SH0", "MC0"};
    IOLog("Surface 90 Hz: all of the memory's bandwidth asked for: %d\n", surface_bus_on(ways, 3));
}
bool gFast;
void faster(const Screen &s)                                // only from the divider the firmware has, and only with the supply for it
{
    if (gFast || (s.clocks.read(kDispMdpSource + 4) & 0x1f) != 5) return;
    const int level = surface_level_on("mmcx.lvl", 256);
    if (level) IOLog("Surface 90 Hz: the display's supply was not raised (%d): its core clock stays\n", level);
    else {
        s.core(3);
        gFast = true;
    }
}
void slower(const Screen &s)
{
    if (gFast) s.core(5);
    gFast = false;                                          // the supply stays at its level: what the firmware had asked for is not known
}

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
            s.fetching();
            s.part("at 60 Hz", 1000);
            if (wanted == 91) {
                memory();
                faster(s);
            }
            s.put(fast, "to 90 Hz");
            const uint32_t after = s.rate(1000);
            const bool well = s.panelContent() && after >= 880 && after <= 920;
            IOLog("Surface 90 Hz: %u.%u Hz before, %u.%u Hz now: %s\n", before / 10, before % 10, after / 10, after % 10, well ? "IT RUNS" : "it does not; back");
            gNow = well ? 90 : 60;
            if (well && wanted == 91) s.part("at 90 Hz, to stay", 3000);
            if (well && wanted == 90) {
                s.part("part 1, as the firmware left things", 4000);
                memory();
                s.part("part 2, with the memory's bandwidth", 5500);
                faster(s);
                s.part("part 3, with a faster core clock too", 5500);
                const uint32_t last = s.rate(1000);
                IOLog("Surface 90 Hz: over: %u.%u Hz to the end\n", last / 10, last % 10);
                (void)s.panelContent();
            }
            if (!well || wanted == 90) {
                s.put(gFound, "back to 60 Hz");
                slower(s);
                gNow = 60;
            }
        } else if (!up) {
            s.put(gFound, "back to 60 Hz");
            slower(s);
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

// ---- The picture off for the length of a sleep of the system (kern.surface_sleep_save, SurfaceSave.cpp) ------------------------------------------
// With the panel's light out the display block went on fetching the picture from memory sixty times a second and the link went on sending
// it, all through every sleep. The first half of the way to 90 Hz and back stops both (put() above; boot 50 ran it four times on the
// machine): the link sends its idle pattern, the timing interface ends at a frame's end, and without it nothing is fetched. The link keeps
// its training, so coming back is the second half: send video, start the interface. Clocks, the panel's own power and the link's
// lanes stay on: those need the link trained anew, which this port cannot do yet.
// Called on the last core with interrupts masked, so nothing here sleeps, maps or logs. 0 done; -1 not made ready, -2 90 Hz is being tried,
// -3 the picture does not run (or one of its clocks), -4 it would not stop and was started again, -5 it did not come back.
namespace {
struct ScreenNap { int why; unsigned stopUs, startUs, tries, frames; bool down; } gNap;
uint64_t microseconds() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
bool halt(const Screen &s)
{
    s.takeBack();
    s.link.write(kDpState, kDpPushIdle);
    const bool idle = s.wait(s.link, kDpStatus2, kDpIdleSent, kDpIdleSent, 60);
    s.dpu.write(kIntf + kIntfEnable, 0);
    return s.wait(s.dpu, kIntf + kIntfStatus, 1, 0, 60) && idle;
}
bool go(const Screen &s)
{
    s.takeBack();
    s.link.write(kDpState, kDpSendVideo);
    const bool video = s.wait(s.link, kDpStatus2, kDpVideoReady, kDpVideoReady, 60);
    const uint32_t before = s.dpu.read(kIntf + kIntfFrames);
    s.dpu.write(kIntf + kIntfEnable, 1);
    for (unsigned n = 0; n < 100 && !gFaults; ++n) {        // two frames begun: it runs
        gNap.frames = s.dpu.read(kIntf + kIntfFrames) - before;
        if (gNap.frames >= 2) return video;
        IODelay(1000);
    }
    return false;
}
}
extern "C" int surface_screen_rest_ready(void)
{
    if (gKept.clocks) return 0;
    Screen s{};
    if (!s) return -1;
    gKept = {s.clocks.keep(), s.dpu.keep(), s.link.keep()};
    return 0;
}
extern "C" int surface_screen_rest(int rest)
{
    ScreenNap &n = gNap;
    if (!gKept.clocks) return n.why = -1;
    if (rest && __atomic_load_n(&gBusy, __ATOMIC_ACQUIRE)) return n.why = -2;
    if (!rest && !n.down) return 0;
    const Screen s{gKept};
    const uint64_t began = microseconds();
    gFaults = 0;
    gMayNotSleep = true;
    if (rest) {
        constexpr uint32_t branches[] = {kDispAhb, kDispMdp, kDispAux, kDispLink, kDispLinkBus, kDispPixel};
        bool well = true;
        for (const uint32_t c : branches) well = well && runs(s.clocks.read(c));
        n.why = !well || !(s.dpu.read(kIntf + kIntfEnable) & 1) ? -3 : 0;
        n.tries = 0;
        if (!n.why) {
            n.down = halt(s);
            if (!n.down) {
                n.why = -4;
                for (n.tries = 1; n.tries < 4 && !go(s); ++n.tries) (void)halt(s);
            }
        }
        n.stopUs = static_cast<unsigned>(microseconds() - began);
    } else {
        bool back = go(s);
        for (n.tries = 1; !back && n.tries < 4; ++n.tries) {
            gFaults = 0;
            (void)halt(s);
            back = go(s);
        }
        n.why = back ? 0 : -5;
        n.down = false;
        n.startUs = static_cast<unsigned>(microseconds() - began);
    }
    gMayNotSleep = false;
    return n.why;
}
extern "C" void surface_screen_rest_report(void)
{
    const ScreenNap &n = gNap;
    IOLog("Surface save: screen: %s (%d), stopped in %u us, started in %u us, try %u, %u frames seen, %u accesses not answered\n",
          n.why == -5 ? "DID NOT COME BACK" : n.why ? "left on" : "stopped and running again", n.why, n.stopUs, n.startUs, n.tries, n.frames, gFaults);
    if (!gKept.clocks || n.why) return;
    const Screen s{gKept};
    gFaults = 0;
    (void)s.panelContent();
}
// How often macOS is to be told of a refresh, when that is not the usual 60: only while 90 Hz stays (91), not during the measuring run,
// whose counts of missing pixels would otherwise be taken under half as much work again. For scripts/build-yoga-display.py.
extern "C" unsigned surface_hz_tick(void) { return gNow == 90 && gWanted == 91 ? 90u : 0u; }
