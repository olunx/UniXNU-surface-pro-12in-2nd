// SPDX-License-Identifier: GPL-2.0-only
// The built-in screen at 90 Hz in place of 60, by hand:
//
//     sudo sysctl kern.surface_hz=90     try it for 20 seconds, in two parts (below), then back to what the firmware set up
//     sudo sysctl kern.surface_hz=91     stay there, the first part's way, until kern.surface_hz=60 or the next start; macOS is told of 90 refreshes a second
//     sudo sysctl kern.surface_hz=92     the same, the second part's way
//     sudo sysctl kern.surface_hz=93     one more try of eight seconds, with the panel put to sleep before the change; then back
//     sudo sysctl kern.surface_hz=94     eleven timings of three seconds each, one thing away from the firmware's own or from 90 Hz each, to tell apart what the panel does not take (below); then back
//     sudo sysctl kern.surface_hz=60     back
//
// The picture is the firmware's and stays it: same memory, same path, same timing interface. The panel's own list (read in boot 46) has two
// timings, and they differ in one number only: 2196x1464 in 2356x1510 with the same blanking, 213.46 MHz of pixels or 320.19 MHz, which is
// one and a half times as much. So the pixel clock's divider M goes up by half (2938 to 4407 of 18581: whole numbers), the pixel clock's
// ratio to the link's, which the panel is told with every frame, goes up with it, and the link packs its units differently (Linux's
// own algorithm, SurfaceHzTables.h). The link's rate stays: 2.7 Gbit/s on four lanes is the most the panel's list of rates has, and 90 Hz
// needs 7.68 of those 8.64 Gbit/s.
//
// On the machine twice (boot 50 of 2026-12-28; the D500's first boot of build 8d4626a, 2026-12-29): 89 to 90.0 Hz counted, the link good, no line of
// pixels late in any of 3350 looks, and the owner saw the picture flicker all the while, with the memory's bandwidth and a faster core clock no less
// than without. So this side makes the frames and has their pixels in time; that part of the try is gone. One thing did not go as at 60 Hz: the
// panel, asked for its checksums of the pictures it gets, gave none at 90 Hz in any of four tries (at 60 Hz it gave eleven equal ones). The panel's own
// controller seems not to have taken up the new timing.
//
// What was left out until now is the panel's side of the change. Linux never changes the timing under a running link: for every mode it
// takes the output down and, before the first frame of the new timing, wakes the panel (SET_POWER, D0), resets the sender's main link and trains
// the link anew (dp_display.c: msm_dp_display_prepare; dp_ctrl.c: msm_dp_ctrl_on_link, msm_dp_ctrl_link_train, msm_dp_ctrl_on_stream). The sister of
// this panel (Sharp LQ120P1JX51, Surface Pro 12-inch of 2025) is reported to run at both rates that way. So now:
//     1  the link sends its idle pattern, the timing interface stops at a frame's end; clock and words change; the panel is told to be awake, the
//        sender's main link reset, the link trained in the standard's two steps; video again;
//     2  the same, and the panel is told besides that the timing may vary (MSA_TIMING_PAR_IGNORE_EN: it says it can, and names 24 to 90 Hz).
// What the link is trained with is what the firmware trained it with, read from the panel before anything stops: rate, lanes, each lane's
// levels, spread, the eDP scrambler. The lanes' electrical setting is not touched, so a panel that asks for more has the training
// counted as failed. The patterns go out for their time even then, and when the side channel says nothing: this panel can lock without
// it (NO_AUX_HANDSHAKE_LINK_TRAINING in its capabilities), so a failed word does not leave it without a picture. The way back is the same,
// four times at most.
// Linux does not put a built-in panel to sleep for this (D3 is for a dock whose monitor is gone). Whether this panel's own controller needs it
// to take a new timing up is not known, and what a panel does on waking is its own affair, so that is a try by itself (93) and no part of the first.
//
// Third time on the machine (build 4ee52ed, 2026-12-29): the link trained anew every time and the panel said lock and sync, with and without the
// varying timing and after a sleep; still no checksums at 90 Hz, and to the owner bands or a displaced picture over three quarters of the screen,
// drawn again and again. So the panel gets a stream it reports as good and does not make a picture of. Its capabilities (boot 46) leave no other
// link to try: 2.7 Gbit/s is the fastest of its four rates. What 90 Hz changes against 60 is three things at once, and 94 takes them apart,
// each timing judged by the panel's own checksums and by the eye:
//     the link's filling (59 % at 60 Hz, 89 % at 90), which alone decides how the units are packed: the 90 Hz clock with half as many lines
//     again after the picture is 60 pictures a second packed exactly as at 90;
//     units of two alternating fillings, which Linux's algorithm gives for every clock but the firmware's own and which this sender has never
//     been seen to send: a clock an eighth faster with an eighth more lines has them at 67 % filling and 60 pictures a second; and the units
//     of the algorithm's first pass, all filled alike, are tried at 90 Hz and in the long frame;
//     the frame's length in time: 75 Hz lies between.
// Timings that are not in the panel's list go out with the panel told that the timing may vary. A frame's lines are in the timing interface's
// period and in what the link tells the panel (REG_DP_TOTAL_HOR_VER); should the interface not take a new period up by itself, its path is
// told to (CTL_FLUSH, as Linux does at every mode set), and from then on with every change of it.
//
// Fourth time (build 1621796, 2026-12-29, the seven timings, filmed by the owner): the firmware's own timing, put through the same stop,
// training and start, kept its picture and its checksums; every other one lost both, the 60 Hz ones at 67 % filling too, with either kind
// of units, so neither the filling nor the frame's length nor the alternating units is the cause by itself. The film shows the picture
// squeezed upwards and repeated with garbage in every line; at 90 Hz the lowest fifth or quarter stays black, a little more of it with
// the first pass's units than with Linux's; at 75 Hz the screen is black. The interface took the longer period up without being told
// (60 frames a second counted in frames of 2265 lines). Those seven changed the clock, what the link is told of it and the units together.
// The ten now (SurfaceHzTables.h kProbes) change one of them at a time, starting from what works: the panel told that the timing may
// vary; the link told a clock a quarter too fast; other units that fit; units that cannot fit; a longer frame; the clock moved by a third
// of a thousandth; then 2 % with either kind of units, and 90 Hz as before. A word whose lie leaves the picture whole is not in force,
// and the first single change that breaks it names what the sender or the panel does not follow.
//
// Fifth time (build 9366261, 2026-12-29, the ten, filmed): nine of the ten kept the picture, the two lies among them (a clock told a
// quarter too fast; units of 30 in 59 where a line needs 35), the longer frame and the clock 2 % faster with either kind of units. Only 90
// Hz itself did not. So at the firmware's clock neither what the link is told nor the units decide anything the panel shows. In the film
// of 90 Hz the Dock stands at two thirds of the screen's height: the whole picture is there, two of every three lines of it, and the
// panel's lines below are not reached before the next frame begins. The panel goes on drawing its lines at the rate of 60 Hz while they
// come half as fast again. 2 % faster it takes, and a frame has 3.05 % of blanking (46 of 1510 lines) to make that up. What is not known is
// where the panel has its lines' rate from: from the clock the link tells it, with the word written here never reaching the wire (the
// lie would then have been no lie); or from the link as it found it when it last woke.
// The eleven now ask that: the 60 Hz clock told as 90's; the ratio measured by the sender itself instead of written (also at 90 Hz); the
// clock 2.8 % and 3.5 % faster, either side of what the blanking makes up; 90 Hz told the clock of 60 (the same garbage as before, if
// telling does nothing); 90 Hz after the panel slept for 0.3 s; and, last, with the sender off meanwhile, so that the panel wakes to a
// link that was gone, tried at the firmware's clock first. The way back is the plain one; should the panel then give no checksums, once
// more with the sleep and the dark link.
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

struct Words { uint32_t m, n, video, boundary, unit, boundary2, period, total, setup, misc; };   // all that differs between the timings: the clock, what the link is told of it, its units, a frame's lines
bool gFlush;                                                // the timing interface takes a new period only when its path is told
Words gFound;                                               // the firmware's, taken before the first change
bool gHaveFound;
volatile int gNow = 60, gWanted, gBusy;

constexpr uint32_t kAcross = 2356, kDown = 1510;            // the panel's timing, blanking included, in both rates
constexpr uint32_t kTestStart = 0x270, kTestSums = 0x240, kTestCan = 0x20;     // DisplayPort's TEST_SINK, TEST_CRC_R_CR and (at 0x246) TEST_CRC_SUPPORTED
constexpr uint32_t kRateSet = 0x100, kPatternSet = 0x102, kSpreadSet = 0x107, kEdpSet = 0x10a, kLaneStatus = 0x202, kPowerSet = 0x600;    // LINK_BW_SET, TRAINING_PATTERN_SET (the lanes' levels follow it), DOWNSPREAD_CTRL, EDP_CONFIGURATION_SET, LANE0_1_STATUS, SET_POWER
constexpr uint32_t kLaneErrors = 0x210;                     // SYMBOL_ERROR_COUNT_LANE0, two bytes a lane
constexpr uint32_t kSelfRefresh = 0x70, kSelfRefreshSet = 0x170, kSelfRefreshState = 0x2006, kReplay = 0xb0, kPacked = 0x60;   // PSR_SUPPORT and its capabilities, PSR_EN_CFG, PSR_ERROR_STATUS to PSR_STATUS, PANEL_REPLAY_CAP, DSC_SUPPORT
constexpr uint8_t kMayVary = 0x80;                          // MSA_TIMING_PAR_IGNORE_EN, in DOWNSPREAD_CTRL
constexpr uint32_t kCoreNeeded = 313000;                    // kHz: a full-width picture of kDown lines 90 times a second, and Linux's 5 % on top

struct Kept { volatile uint8_t *clocks, *dpu, *link; } gKept;
struct Screen {
    Block clocks, dpu, link;
    Screen() : clocks{kDispcc, 0x10000}, dpu{kDpu, 0x93000}, link{kDp3, 0x2000} {}
    explicit Screen(const Kept &k) : clocks{k.clocks}, dpu{k.dpu}, link{k.link} {}
    explicit operator bool() const { return clocks && dpu && link; }
    Words words() const
    {
        return {clocks.read(kDispPixelSource + kSourceM) & 0xffff, clocks.read(kDispPixelSource + kSourceN) & 0xffff, link.read(kDpMvid), link.read(kDpBoundary), link.read(kDpUnit), link.read(kDpBoundary2),
                dpu.read(kIntf + kIntfVperiod), link.read(kDpTotal), link.read(kDpSetup), link.read(kDpMisc)};
    }
    // The screen's path told to take up what was written for its timing interface, at the next frame (Linux: dpu_hw_ctl_trigger_flush_v1).
    bool flush() const
    {
        for (const uint32_t c : kCtls) {
            if (!(dpu.read(c + kCtlIntf) & kCtlScreen)) continue;
            dpu.write(c + kCtlIntfFlush, kCtlScreen);
            dpu.write(c + kCtlFlush, kCtlFlushIntf);
            return !gFaults;
        }
        return false;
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
    bool ask(int reading, uint32_t at, uint8_t *bytes, uint32_t length) const
    {
        const surface_dp_aux_io io = {const_cast<Block *>(&link), sideRead, sideWrite, sideWait};
        surface_dp_aux_count count = {};
        return !surface_dp_aux(&io, &count, 1, reading, at, bytes, length, 8);
    }
    bool tell(uint32_t at, uint8_t value) const { return ask(0, at, &value, 1); }
    // How the firmware trained the link, by the panel's own registers: rate and lanes, each lane's levels, spread, the scrambler's reset. Not
    // heard, or forgotten in a sleep: what boot 46 read (2.7 Gbit/s, four lanes with enhanced framing, the lowest levels, no spread, eDP's scrambler).
    struct Link { uint8_t set[2], levels[4], spread, edp; bool heard; };
    Link trainedAs() const
    {
        Link said = {};
        if (ask(1, kRateSet, said.set, 2) && ask(1, kPatternSet + 1, said.levels, 4) && ask(1, kSpreadSet, &said.spread, 1) && ask(1, kEdpSet, &said.edp, 1) && said.set[0] && (said.set[1] & 0x1f)) {
            said.heard = true;
            return said;
        }
        return {{0x0a, 0x84}, {}, 0, 1, false};
    }
    // One of the two patterns on the lanes, and the panel told of it (`length` bytes from TRAINING_PATTERN_SET on); then its word on the lanes,
    // `tries` looks `us` apart. The pattern stays out for all of them, whatever the panel says or does not say.
    bool pattern(uint32_t state, const uint8_t *said, uint32_t length, uint8_t want, bool aligned, unsigned tries, unsigned us, uint8_t (&lanes)[6]) const
    {
        link.write(kDpState, 0);
        link.write(kDpState, state);
        const bool out = wait(link, kDpReady, state << kDpPatternOut, state << kDpPatternOut, 10);
        bool told = false, good = false;
        for (unsigned n = 0; n < 2 && !told; ++n) {
            uint8_t words[5] = {};
            for (uint32_t i = 0; i < length && i < sizeof(words); ++i) words[i] = said[i];
            told = ask(0, kPatternSet, words, length);
        }
        for (unsigned n = 0; n < tries && !good; ++n) {
            IODelay(us);
            good = told && ask(1, kLaneStatus, lanes, 6) && (lanes[0] & want) == want && (lanes[1] & want) == want && (!aligned || lanes[2] & 1);
        }
        return out && good;
    }
    // The link trained anew as it was. The sender's reset may take words of its own with it: they are put back as they were.
    bool train(const Link &was, bool vary) const
    {
        constexpr uint32_t kept[] = {kDpSetup, kDpMvid, kDpNvid, kDpTotal, kDpStart, kDpSync, kDpActive, kDpMisc, kDpBoundary, kDpBoundary2, kDpUnit};
        uint32_t had[sizeof(kept) / sizeof(kept[0])], lost = 0;
        for (unsigned n = 0; n < sizeof(kept) / sizeof(kept[0]); ++n) had[n] = link.read(kept[n]);
        const uint32_t on = link.read(kDpMainLink) & ~(kDpLinkReset | kDpLinkOn);
        link.write(kDpMainLink, on);
        link.write(kDpMainLink, on | kDpLinkReset);
        link.write(kDpMainLink, on);
        link.write(kDpMainLink, on | kDpLinkOn);
        for (unsigned n = 0; n < sizeof(kept) / sizeof(kept[0]); ++n) if (link.read(kept[n]) != had[n]) { link.write(kept[n], had[n]); ++lost; }
        uint8_t set[2] = {was.set[0], was.set[1]}, coding[2] = {static_cast<uint8_t>((was.spread & ~kMayVary) | (vary ? kMayVary : 0)), 1}, edp = was.edp;
        const uint8_t one[5] = {0x21, was.levels[0], was.levels[1], was.levels[2], was.levels[3]}, two = 0x07;      // pattern 1 without scrambling; pattern 4
        uint8_t first[6] = {}, second[6] = {};
        const bool told = ask(0, kRateSet, set, 2) && ask(0, kSpreadSet, coding, 2) && ask(0, kEdpSet, &edp, 1);
        const bool clock = pattern(kDpPattern1, one, 5, 0x11, false, 5, 200, first), symbols = pattern(kDpPattern4, &two, 1, 0x77, true, 6, 500, second);
        const bool well = told && clock && symbols && !gFaults;
        (void)tell(kPatternSet, 0);
        link.write(kDpState, 0);
        IODelay(500);
        IOLog("Surface 90 Hz: the link trained anew%s: %s; as it was (%s): %02x %02x, levels %02x %02x %02x %02x, spread %02x, eDP %02x; first step %02x %02x (asks %02x %02x), second %02x %02x %02x (asks %02x %02x); %u of the sender's words put back\n",
              vary ? ", the timing may vary" : "", well ? "good" : "FAILED", was.heard ? "heard" : "NOT heard, boot 46's", was.set[0], was.set[1], was.levels[0], was.levels[1], was.levels[2], was.levels[3], was.spread, was.edp,
              first[0], first[1], first[4], first[5], second[0], second[1], second[2], second[4], second[5], lost);
        return well;
    }
    // Slept: the panel told to sleep for 0.3 s before the change (it was 20 ms until build 9366261); Dark: that, and the link's sender
    // off for that time, so that the panel finds a link that was gone and comes anew.
    enum How { Trained, Varying, Slept, Dark };
    bool put(const Words &w, const char *what, How how) const
    {
        const Link was = trainedAs();                       // while the link still runs
        takeBack();
        link.write(kDpState, kDpPushIdle);
        const bool idle = wait(link, kDpStatus2, kDpIdleSent, kDpIdleSent, 60);
        dpu.write(kIntf + kIntfEnable, 0);
        const bool stopped = wait(dpu, kIntf + kIntfStatus, 1, 0, 60);
        if (how == Slept || how == Dark) {
            (void)tell(kPowerSet, 2);
            if (how == Dark) link.write(kDpMainLink, link.read(kDpMainLink) & ~(kDpLinkReset | kDpLinkOn));
            IOSleep(300);
        }
        clocks.write(kDispPixelSource + kSourceM, w.m);
        clocks.write(kDispPixelSource + kSourceN, w.n);
        clocks.write(kDispPixelSource, clocks.read(kDispPixelSource) | kSourceUpdate);
        const bool taken = wait(clocks, kDispPixelSource, kSourceUpdate, 0, 10);
        link.write(kDpMvid, w.video);
        link.write(kDpBoundary, w.boundary);
        link.write(kDpUnit, w.unit);
        link.write(kDpBoundary2, w.boundary2);
        if (dpu.read(kIntf + kIntfVperiod) != w.period) {   // a frame of other length: only the 94 timings, and the way back from them
            dpu.write(kIntf + kIntfVperiod, w.period);
            if (gFlush) (void)flush();
        }
        if (link.read(kDpTotal) != w.total) link.write(kDpTotal, w.total);
        if (link.read(kDpSetup) != w.setup) link.write(kDpSetup, w.setup);             // who works out the clock's ratio: only the 94 timings, and the way back
        if (link.read(kDpMisc) != w.misc) link.write(kDpMisc, w.misc);
        bool awake = false;                                 // Linux's first step of every start; a panel asleep may miss the first calls
        for (unsigned n = 0; n < 5 && !awake; ++n) if (!(awake = tell(kPowerSet, 1))) IOSleep(4);
        IOSleep(how == Slept || how == Dark ? 20 : 2);
        const bool well = train(was, how == Varying);
        takeBack();
        link.write(kDpState, kDpSendVideo);
        const bool video = wait(link, kDpStatus2, kDpVideoReady, kDpVideoReady, 60);
        dpu.write(kIntf + kIntfEnable, 1);
        IOLog("Surface 90 Hz: %s: idle pattern %s, timing %s, clock %s, the panel %s, link %s for video (ready %x), %u accesses not answered\n", what, idle ? "sent" : "NOT reported", stopped ? "stopped" : "NOT stopped",
              taken ? "taken" : "NOT taken", awake ? "awake" : "gave NO word of being awake", video ? "ready" : "NOT reported ready", link.read(kDpReady), gFaults);
        return well;
    }
    // Back to the found words, four times at most. Every time the patterns go out and video follows, whatever the panel says.
    void home(const Words &w) const
    {
        for (unsigned n = 0; n < 4; ++n) {
            gFaults = 0;
            if (put(w, n ? "back to 60 Hz, once more" : "back to 60 Hz", Trained) && rate(300) >= 550) return;
        }
        IOLog("Surface 90 Hz: back at 60 Hz WITHOUT the panel's word that the link is good\n");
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
    // The panel's checksums of twelve pictures: how many differ from the one before. -1: it has none, -2 it gives none within half a second.
    int differing() const
    {
        uint8_t said[7] = {}, before[6] = {};
        if (!ask(1, kTestSums, said, 7) || !(said[6] & kTestCan) || !tell(kTestStart, 1)) return -1;
        bool well = false;
        for (unsigned n = 0; n < 25 && !well; ++n) { IOSleep(20); well = ask(1, kTestSums, said, 7) && (said[6] & 0xf); }
        int differ = 0;
        for (unsigned n = 0; n < 12 && well; ++n) {
            well = ask(1, kTestSums, said, 7) && (said[6] & 0xf);
            bool same = true;
            for (unsigned i = 0; i < 6; ++i) { same &= said[i] == before[i]; before[i] = said[i]; }
            if (n && !same) ++differ;
            IOSleep(20);
        }
        (void)tell(kTestStart, 0);
        return well ? differ : -2;
    }
    // The panel's count of symbols it could not read, lane by lane, since it was last asked (SYMBOL_ERROR_COUNT_LANE0 and on; bit 15: the count is valid).
    void errors(const char *what) const
    {
        uint8_t said[8] = {};
        const bool heard = ask(1, kLaneErrors, said, 8);
        IOLog("Surface 90 Hz: %s: symbols the panel could not read: %s %x %x %x %x\n", what, heard ? "lanes" : "NOT heard", said[0] | said[1] << 8, said[2] | said[3] << 8, said[4] | said[5] << 8, said[6] | said[7] << 8);
    }
    // What else the panel can do with a picture, and has been set to: asked once, for what the next step has to reckon with.
    void abilities() const
    {
        uint8_t self[2] = {}, set = 0, state[3] = {}, replay[2] = {}, packed[2] = {};
        const bool heard = ask(1, kSelfRefresh, self, 2) && ask(1, kSelfRefreshSet, &set, 1) && ask(1, kSelfRefreshState, state, 3) && ask(1, kReplay, replay, 2) && ask(1, kPacked, packed, 2);
        IOLog("Surface 90 Hz: the panel (%s): self refresh %02x %02x, set %02x, state %02x %02x %02x; replay %02x %02x; compression %02x %02x\n", heard ? "heard" : "NOT all heard", self[0], self[1], set, state[0], state[1], state[2],
              replay[0], replay[1], packed[0], packed[1]);
    }
    // The sender's own words as the firmware left them, for whoever reads the log: the link block's first twenty.
    void sender() const
    {
        uint32_t v[20];
        for (unsigned n = 0; n < 20; ++n) v[n] = link.read(0x1000 + 4 * n);
        IOLog("Surface 90 Hz: the sender's words from 0: %x %x %x %x %x %x %x %x %x %x\n", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9]);
        IOLog("Surface 90 Hz: the sender's words from 28: %x %x %x %x %x %x %x %x %x %x\n", v[10], v[11], v[12], v[13], v[14], v[15], v[16], v[17], v[18], v[19]);
    }
    void part(const char *what, unsigned ms) const
    {
        const Count c = watch(ms);
        const int differ = differing();
        IOLog("Surface 90 Hz: %s: pixels missing at %u of %u looks (%u frames seen); the panel's checksums: %d of 11 differ from the one before\n", what, c.missing, c.looks, c.frames, differ);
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
            const Words fast = {m, ~(of - m) & 0xffff, gFound.video * 3 / 2, kUnits90.boundary, kUnits90.unit, kUnits90.boundary2, gFound.period, gFound.total, gFound.setup, gFound.misc};
            const uint32_t before = s.rate(1000);
            s.part("at 60 Hz", 1000);
            const auto reach = [&](Screen::How how, const char *what) {
                gFaults = 0;
                const bool trained = s.put(fast, what, how);
                const uint32_t after = s.rate(1000);
                const bool well = s.panelContent() && trained && after >= 880 && after <= 920;
                IOLog("Surface 90 Hz: %u.%u Hz before, %u.%u Hz now: %s\n", before / 10, before % 10, after / 10, after % 10, well ? "IT RUNS" : "it does not; back");
                return well;
            };
            if (wanted == 90) {
                if (reach(Screen::Trained, "part 1, the link trained anew")) s.part("part 1", 7000);
                if (reach(Screen::Varying, "part 2, and the timing may vary")) s.part("part 2", 7000);
                s.home(gFound);
            } else if (wanted == 93) {
                if (reach(Screen::Slept, "the panel put to sleep first")) s.part("after a sleep", 7000);
                s.home(gFound);
            } else if (wanted == 94) {
                if (gFound.m != kFoundM || of != kFoundOf || gFound.video % gFound.m || gFound.period % kDown || gFound.total >> 16 != kDown) IOLog("Surface 90 Hz: timings: not done: the firmware's clock or frame is not the one they were worked out for\n");
                else {
                    const unsigned count = sizeof(kProbes) / sizeof(kProbes[0]);
                    uint32_t period = gFound.period;
                    s.abilities();
                    s.sender();
                    for (unsigned n = 0; n < count && !gFaults; ++n) {
                        const Probe &p = kProbes[n];
                        const uint32_t told = static_cast<uint32_t>(uint64_t(gFound.video / gFound.m) * p.m * p.told / 1000);
                        // Measured: the sender counts the pixel clock against the link's itself and says that the two are not tied (Linux's
                        // DP_CONFIGURATION_CTRL_SYNC_ASYNC_CLK and _STATIC_DYNAMIC_CN off, and the first bit of MISC0 with them).
                        const bool measured = p.how == 1;
                        const Words w = {p.m, ~(of - p.m) & 0xffff, told, p.units.boundary, p.units.unit, p.units.boundary2, gFound.period / kDown * p.lines, (gFound.total & 0xffff) | p.lines << 16,
                                         measured ? gFound.setup & ~kDpClockTold : gFound.setup, measured ? gFound.misc & ~1u : gFound.misc};
                        const uint32_t due = static_cast<uint32_t>(p.khz * 10000ull / (kAcross * p.lines));
                        char name[24];
                        snprintf(name, sizeof(name), "timing %u of %u", n + 1, count);
                        const bool trained = s.put(w, name, p.how == 2 ? Screen::Slept : p.how == 3 ? Screen::Dark : p.vary ? Screen::Varying : Screen::Trained);
                        uint32_t counted = s.rate(1000);
                        if (w.period != period && (counted * 100 < due * 97 || counted * 100 > due * 103)) {      // the frame's new length was not taken up
                            const bool told = s.flush();
                            const uint32_t first = counted;
                            counted = s.rate(1000);
                            IOLog("Surface 90 Hz: %s: %u.%u Hz with the new period %s; its path told (%s): %u.%u Hz\n", name, first / 10, first % 10, gFlush ? "written and its path told before the start" : "only written",
                                  told ? "done" : "NOT found", counted / 10, counted % 10);
                            gFlush = gFlush || told;
                        }
                        period = w.period;
                        const bool content = s.panelContent();
                        IOLog("Surface 90 Hz: %s: %u kHz of pixels (the link told %u thousandths of it), frames of %u lines, units %x %x %x%s: link %s, %u.%u Hz counted, %u.%u due\n", name, p.khz, p.told, p.lines,
                              p.units.boundary, p.units.unit, p.units.boundary2, p.vary ? ", the timing may vary" : p.how == 1 ? ", the ratio measured" : p.how == 2 ? ", the panel asleep before" : p.how == 3 ? ", the panel asleep and the link dark before" : "", trained && content ? "good" : "NOT good", counted / 10, counted % 10, due / 10, due % 10);
                        s.part(name, 1500);
                        s.errors(name);
                    }
                    // The last timings leave a panel that was asleep with the link dark. If it then gives no checksums at the firmware's
                    // timing, it may have kept the other one: back the same way once, and plainly again if that does not help either.
                    s.home(gFound);
                    if (s.differing() < 0) {
                        IOLog("Surface 90 Hz: no checksums at the firmware's timing: once more, the panel asleep and the link dark before\n");
                        gFaults = 0;
                        (void)s.put(gFound, "back, the panel asleep and the link dark before", Screen::Dark);
                        if (s.differing() < 0) s.home(gFound);
                    }
                    s.part("back at the firmware's timing", 1000);
                }
            } else if (reach(wanted == 92 ? Screen::Varying : Screen::Trained, "to 90 Hz")) {
                gNow = 90;
                s.part("at 90 Hz, to stay", 3000);
            } else s.home(gFound);
        } else if (!up) {
            s.home(gFound);
            gNow = 60;
        }
        if (!no && gNow == 60) {
            const uint32_t rate = s.rate(1000);
            IOLog("Surface 90 Hz: %u.%u Hz again\n", rate / 10, rate % 10);
            (void)s.panelContent();
        }
    }
    __atomic_store_n(&gBusy, 0, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
}  // namespace

// 60, 90 (20 seconds), 91 or 92 (stay), 93 (8 seconds), 94 (eleven timings, two thirds of a minute). 0 done or on its way, 1 not one of these, 2 the one before is still under way.
extern "C" int surface_hz_set(int wanted)
{
    if (wanted != 60 && (wanted < 90 || wanted > 94)) return 1;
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
// lanes stay on: those need the link trained anew (train() above, which has not run on the machine yet).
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
    s.dpu.write(kIntf + kIntfEnable, 1);
    // Two frames begun: it runs. The interface's count starts anew when it is switched on (build 1621796: "4294965773 frames seen, started
    // in 11 us", the difference to the count before the stop), so it is its steps that are counted.
    uint32_t last = s.dpu.read(kIntf + kIntfFrames);
    gNap.frames = 0;
    for (unsigned n = 0; n < 100 && !gFaults; ++n) {
        IODelay(1000);
        const uint32_t now = s.dpu.read(kIntf + kIntfFrames);
        if (now != last && ++gNap.frames >= 2) return video;
        last = now;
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
extern "C" unsigned surface_hz_tick(void) { return gNow == 90 ? 90u : 0u; }
