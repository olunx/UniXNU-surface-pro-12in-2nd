// SPDX-License-Identifier: BSD-2-Clause-Patent
// Built by tests/surface-dp-show.sh. SurfaceDp.cpp itself, its stages 2 to 4, against a model of what it touches on port 1: the display
// clock block, the DisplayPort controller with its side channel, the PHY as SurfaceUsb3.cpp presents it, a display behind them, and for
// stage 4 the display processor's blocks, the I/O memory unit as the device has it, and the memory a picture is read from.
//
// The model restarts the machine (the test fails) at what does it on the device: a block of the controller read or written while the
// clock it needs stands still (the link block: the link's two clocks; the picture block: the pixel clock). It holds what may be
// written at all: of the clock block only port 1's own registers. And it has the PHY's rule that cost a day on paper: with the PLL
// powered down the PHY's side-channel circuit is down too, and nothing reaches the display until it is set up again.
#include <cassert>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

typedef int kern_return_t, wait_result_t;
typedef void *thread_t;
enum { KERN_SUCCESS = 0, kIOMapAnywhere = 1, kIOMapInhibitCache = 2, kIOMapReadOnly = 4, kIOMapWriteCombineCache = 8 };
struct Done {};
static uint64_t now_ms, micro;
static std::string lines;
static uint64_t announcedAt;

extern "C" int IOLog(const char *f, ...)
{
    char t[1400]; va_list a; va_start(a, f); const int n = vsnprintf(t, sizeof t, f, a); va_end(a); assert(n < 1300);
    if (n > 255) { fprintf(stderr, "a message of %d characters, and the log keeps 255: %.80s\n", n, f); abort(); }      // build 8f9c9e2 lost the ends of two
    lines += "[" + std::to_string(now_ms) + "] " + t; if (strstr(t, "next:")) announcedAt = now_ms; return 0;
}
static void IOSleep(unsigned ms) { now_ms += ms; }
static uint64_t mach_absolute_time() { return (now_ms * 1000 + micro) * 1000; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static void IODelay(unsigned us) { micro += us; now_ms += micro / 1000; micro %= 1000; }
static void *IOMallocZero(size_t n) { return calloc(1, n); }
static void thread_deallocate(thread_t) {}
static thread_t current_thread() { return nullptr; }
[[noreturn]] static void thread_terminate(thread_t) { throw Done(); }
static kern_return_t kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *) { return KERN_SUCCESS; }
// A lock that is not taken twice, and that nobody may hold while macOS's side is called.
struct IOLock { int held; };
static IOLock *IOLockAlloc() { return new IOLock{0}; }
static void IOLockLock(IOLock *l) { assert(!l->held); l->held = 1; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = 0; }
static unsigned stageSwitch = 3, trySwitch = 9;             // 9: the five ways in turn with the measuring, which most cases here are about
unsigned surfaceSwitch(const char *n, unsigned otherwise = 0) { return !strcmp(n, "dp") ? stageSwitch : !strcmp(n, "dptry") ? trySwitch : otherwise; }
// Stage 4's picture memory (the SoC's region for the compute processor's firmware) is memory of this test; everything else that is
// mapped is registers, or tables of the I/O memory unit, and is met by its physical address in the two access functions below.
static const uint64_t kSpareAt = 0x8d900000, kSpareSize = 0x4000000;
static std::vector<uint8_t> ram;
static unsigned spareMaps, wrongMaps;
struct IOMemoryMap { uint64_t at; uint64_t getVirtualAddress() { return at; } void release() { delete this; } };
struct IODeviceMemory {
    uint64_t at, bytes;
    static IODeviceMemory *withRange(uint64_t p, uint64_t n) { return new IODeviceMemory{p, n}; }
    IOMemoryMap *map(int how)
    {
        if (at < kSpareAt || at >= kSpareAt + kSpareSize) return new IOMemoryMap{at};
        if (at != kSpareAt || bytes != kSpareSize || !(how & kIOMapWriteCombineCache)) ++wrongMaps;      // memory shared with a device: write-combining (AGENTS.md)
        if (ram.empty()) ram.resize(kSpareSize);
        ++spareMaps;
        return new IOMemoryMap{reinterpret_cast<uint64_t>(ram.data())};
    }
    void release() { delete this; }
};

#include "surface_dp_aux.h"
#include "surface_dp_link.h"
#include "surface_dp_sink.h"
extern "C" {
#include "QcomGlink.h"
#include "QcomScm.h"
#include "QcomSmem.h"
int surface_dp_stage, surface_dp_try;
static uint32_t panelDark;
static uint32_t surface_sleep_display_dark(void) { return panelDark; }
unsigned surface_usb_disk_controller(void) { return 0; }   // the system disk is on port 0
// The message link is not what this test is about: everything sent goes out, nothing comes.
static unsigned acknowledged;
int qcom_glink_send(QcomGlink *, QcomGlinkChannel *, const void *, uint32_t) { ++acknowledged; return QcomGlinkOk; }
int qcom_glink_poll(QcomGlink *) { return 0; }
void qcom_glink_set_rx(QcomGlink *, volatile uint8_t *, uint32_t) {}
void qcom_glink_init(QcomGlink *, QcomGlinkFifo, QcomGlinkFifo, void (*)(void *), void *) {}
QcomGlinkChannel *qcom_glink_channel(QcomGlink *, const char *, uint32_t, uint32_t, uint8_t *, const QcomGlinkClient *, void *, int) { return nullptr; }
int qcom_smem_partition(const QcomSmem *, uint16_t, uint16_t, QcomSmemPartition *) { return -1; }
int qcom_smem_find(const QcomSmem *, const QcomSmemPartition *, uint16_t, uint32_t *, uint32_t *) { return -1; }
int qcom_smem_alloc(const QcomSmem *, const QcomSmemPartition *, uint16_t, uint32_t) { return -1; }
}

// ---- the model ------------------------------------------------------------------------------------------------------------------------
static const uint64_t kClocks = 0x0af00000, kPort0 = 0x0af54000, kPort1 = 0x0af5c000, kBuiltIn = 0x0af6c000;
// Stage 4: the display processor with the blocks of its second path, the I/O memory unit, and the memory the unit's tables lie in.
static const uint64_t kDpu = 0x0ae01000, kPath2 = kDpu + 0x17000, kMixer2 = kDpu + 0x46000, kIn4 = kDpu + 0x38000, kUnitAt = 0x15000000, kTables = 0xf0000000;
// Its second part: the firmware's pipe and mixer, the pipe that is taken, mixer 2's partner and their merge block.
static const uint64_t kPipe0 = kDpu + 0x4000, kPipe1 = kDpu + 0x6000, kPipe2 = kDpu + 0x8000, kMixer0 = kDpu + 0x44000, kMixer3 = kDpu + 0x47000, kMerge1 = kDpu + 0x4f000;
static std::map<uint64_t, uint32_t> regs;                          // the clock block and the controller, what is not computed
static struct {
    bool taken, powered, channel, pll;                             // DisplayPort has all lanes; the PHY's common part; its side-channel circuit; its PLL and lanes
    unsigned rate, lanes, reversed, swing, emphasis, takes, releases, setups;
} phy;
static struct { uint32_t status, enables, control, out_n, in_n, in_at, edid_at; bool first; uint8_t out[20], in[20]; } aux;
static uint8_t dpcd[0x700], edid[256];
static struct {
    bool deadPll, deaf, quiet;                                     // the PLL never locks; the display never finds the clock; the PLL locks and no status says so
    unsigned fastest = 810;                                        // the fastest rate the cable carries
    unsigned swing = 1;                                            // the drive level the display wants before it finds the clock
    bool half;                                                     // the PHY's output for the pixel clock is half of Linux's number
    bool narrow;                                                   // the controller's generator does not follow two pixels a tick: no whole picture that way
    uint8_t faster;                                                // the link rate's code in the display's longer list, 0: it has no such list
    bool mute;                                                     // the controller's status word never shows a frame's end
    bool blind;                                                    // the display does not count the frames it sums
    bool lame[2];                                                  // stage 4: the processor's interface does not run with one pixel a tick [0], with two [1]
    uint64_t fedAt;                                                // when the interface was started
    unsigned dpuWrites;                                            // writes to the display processor
    bool busy;                                                     // the second path's blocks are somebody's
    bool busyPipe;                                                 // the pipe that would be taken is somebody's
    bool hole, translated, passes, single, deadRam, faulting;      // the I/O memory unit: a gap in the second stage under the picture's memory; the first stage
                                                                   // translates; the stream passes untranslated; no second stage; the memory does not hold what is
                                                                   // written; the unit records a fault once a pipe reads
    unsigned pipeWrites, unitReads;                                // writes to the pipes taken; reads of the unit
    bool turned;                                                   // the display gets the memory's red as blue and its blue as red
    bool oldFault;                                                 // the unit holds a fault of its own from before
    bool slow;                                                     // the processor's clock is too slow for a pipe that reads more than 150 million pixels a second
    uint32_t took;                                                 // what the second path's flush words have named since its interface was last off
    unsigned settle = 95;                                          // ms of the second pattern before this display has the symbols lined up
    unsigned wake = 3000;                                          // ms of its first picture after a plug before it begins to sum frames
    uint64_t patternAt, pictureAt;                                 // when the second pattern began; when the first picture since the plug did
    double counted, lookedAt;                                      // the frames the display has summed, and when it was last asked
    uint32_t limit = 300000;                                       // with one pixel a tick, the fastest pixel clock (kHz) that still gives a whole picture
    bool trained;                                                  // the display holds the link
    unsigned restarts, pictures, tookDown;
    double nextEnd;                                                // when the frame now sent ends, in microseconds
    bool ended;                                                    // a frame's end is latched
    uint64_t firstLink, firstPicture;                              // when the link block and the picture block were first touched
} model;

static bool said(const char *t) { return lines.find(t) != std::string::npos; }
[[noreturn]] static void fail(const char *why, uint64_t at)
{
    lines += std::string(why) + " (at " + std::to_string(at) + ")\n";
    abort();
}
// A source selector of the clock block: what it is set to, taken over or not.
static uint32_t selected(uint32_t rcg) { return regs[kClocks + rcg + 0x100000] >> 8 & 7; }      // the setting in force is kept beside the written one
static bool sourceRuns(uint32_t rcg, uint32_t phyInput) { const uint32_t s = selected(rcg); return !s || (s == phyInput && phy.pll); }
static bool ticks(uint32_t branch)
{
    if (!(regs[kClocks + branch] & 1)) return false;
    switch (branch) {
    case 0x80b0: case 0x8080: return true;                         // the display's bus clock; the side channel's, from the crystal
    case 0x8070: case 0x8078: return sourceRuns(0x827c, 2);
    case 0x8068: return sourceRuns(0x824c, 4);
    }
    return false;
}
static bool linkBlock() { return ticks(0x8070) && ticks(0x8078); }
static bool sending() { return linkBlock() && (regs[kPort1 + 0x1000] & 1) && phy.pll; }
static unsigned code(unsigned rate) { return rate == 162 ? 0x06 : rate == 270 ? 0x0a : rate == 540 ? 0x14 : 0x1e; }
// The link as the display sees it now.
static bool linkFits() { return sending() && dpcd[0x100] == code(phy.rate) && (dpcd[0x101] & 0x1f) == phy.lanes && phy.rate <= model.fastest; }
// The pixel clock that really ticks (kHz), and the picture as the controller sends it.
// The display processor's second path set as the stream needs it: the interface on and bound to the mixer's ping-pong, the control
// path told of both and made to take it, the mixer the picture's size, the controller's own generator off, both ends agreeing on
// how many pixels a tick.
static bool colourRight()
{
    const bool wide = regs[kPort1 + 0x2014] & 0x10;
    return regs[kIn4] == 1 && (regs[kIn4 + 0x25c] & 15) == 2 && regs[kPath2 + 0xf4] == 0x10 && regs[kPath2 + 0x130] == 4 && !regs[kPath2 + 0x12c] && regs[kPath2 + 0x1000000] &&
           regs[kMixer2 + 4] == regs[kPort1 + 0x1028] && !regs[kPort1 + 0x2000] && !regs[kPort1 + 0x2010] && bool(regs[kIn4 + 0x60] & 1) == wide && (regs[kIn4 + 0x60] & 0x10) &&
           !model.lame[wide];
}
static bool memoryRight();
static bool fromMemory();
// The second path reading memory, set as the stream needs it: the pipe told the picture's size, line and place and everything else as
// the firmware's pipe has it; the mixer (or the two, side by side, the right one marked, joined by the merge block) with the pipe
// staged as the firmware's mixer stages its own; the control path told of all of it and made to take it.
static bool fromMemory() { return regs[kPath2 + 0xfc] != 0; }
static bool memoryRight()
{
    const bool wide = regs[kPort1 + 0x2014] & 0x10, pair = regs[kPath2 + 0xe4] != 0;
    const uint32_t size = regs[kPort1 + 0x1028], width = size & 0xffff, half = (size & 0xffff0000u) | width / 2, each = pair ? half : size, pipes = pair ? 0x60000u : 0x20000u;
    const uint32_t must = 1u << 31 | 1u << 17 | 1u << 8 | 2u | (pair ? 1u << 9 | 1u << 23 | 4u : 0), staged = pair ? 0x00c04241u : 0x00c0c041u;
    bool right = regs[kIn4] == 1 && (regs[kIn4 + 0x25c] & 15) == 2 && regs[kPath2 + 0xf4] == 0x10 && regs[kPath2 + 0x12c] == pipes && regs[kPath2 + 0xfc] == pipes &&
                 regs[kPath2 + 0x130] == (pair ? 0xcu : 4u) && (model.took & must) == must && regs[kPath2 + 0x110] == 0x10 && !regs[kPort1 + 0x2000] && !regs[kPort1 + 0x2010] &&
                 bool(regs[kIn4 + 0x60] & 1) == wide && (regs[kIn4 + 0x60] & 0x10) && !model.lame[wide];
    for (unsigned side = 0; side < (pair ? 2u : 1u); ++side) {
        const uint64_t pipe = side ? kPipe2 : kPipe1, mixer = side ? kMixer3 : kMixer2;
        const uint32_t place = side ? width / 2 : 0;
        right = right && regs[pipe + 0x00] == each && regs[pipe + 0x0c] == each && regs[pipe + 0x08] == place && regs[pipe + 0x10] == place && (regs[pipe + 0x14] == kSpareAt || regs[pipe + 0x14] == kSpareAt + uint64_t(width) * 4 * (size >> 16)) &&
                regs[pipe + 0x14] == regs[kPipe1 + 0x14] &&
                regs[pipe + 0x24] == width * 4 && regs[pipe + 0x30] == regs[kPipe0 + 0x30] && regs[pipe + 0x34] == regs[kPipe0 + 0x34] && regs[pipe + 0x6c] == regs[kPipe0 + 0x6c] &&
                regs[pipe + 0xa04] == regs[kPipe0 + 0xa04] && regs[pipe + 0x108] == each;
        right = right && regs[mixer + 4] == each && bool(regs[mixer] >> 31) == bool(side) && regs[mixer + 0x44] == staged && regs[mixer + 0x40] == regs[kMixer0 + 0x40] && regs[mixer + 0x14] == regs[kMixer0 + 0x14];
    }
    if (pair) right = right && wide && regs[kMerge1 + 4] == 3 && regs[kPath2 + 0xe4] == 2 && regs[kPath2 + 0x100] == 2;
    else right = right && !regs[kMerge1 + 4];
    return right;
}
// A display's sums of the frame the memory holds: CRC-16, polynomial 8005, over each colour's 8 bits and 8 zero bits, pixel after
// pixel (written here bit by bit, not as the driver has it). Worked out once for each picture: the memory is told apart by a few
// of its pixels.
static void frameSums(uint32_t w, uint32_t h, uint16_t out[3])
{
    static std::map<uint64_t, uint64_t> known;
    const uint32_t *pixel = reinterpret_cast<const uint32_t *>(ram.data());
    const uint64_t key = uint64_t(w) << 48 ^ uint64_t(h) << 36 ^ uint64_t(pixel[uint64_t(h / 8) * w + w / 16] & 0xffffff) << 12 ^ (pixel[uint64_t(h / 3) * w + w / 2] & 0xfff) ^
                         uint64_t(pixel[uint64_t(h / 3) * w + w / 6] & 0xff) << 28;
    if (!known.count(key)) {
        uint16_t sum[3] = {};
        for (uint64_t k = 0; k < uint64_t(w) * h; ++k)
            for (unsigned c = 0; c < 3; ++c) {
                uint32_t data = (pixel[k] >> (16 - 8 * c) & 0xff) << 8;
                for (unsigned bit = 0; bit < 16; ++bit, data <<= 1) sum[c] = uint16_t((sum[c] ^ (data & 0x8000)) & 0x8000 ? (sum[c] << 1) ^ 0x8005 : sum[c] << 1);
            }
        known[key] = uint64_t(sum[0]) << 32 | uint64_t(sum[1]) << 16 | sum[2];
    }
    out[0] = uint16_t(known[key] >> 32); out[1] = uint16_t(known[key] >> 16); out[2] = uint16_t(known[key]);
}
static bool fedRight() { return fromMemory() ? memoryRight() : colourRight(); }
static bool fed() { return regs[kIn4] == 1 && !regs[kPort1 + 0x2000]; }
static bool video() { return model.trained && linkBlock() && regs[kPort1 + 0x1004] == 0x80 && ticks(0x8068) && ((regs[kPort1 + 0x2010] == 1 && regs[kPort1 + 0x2000] == 1) || fedRight()); }
static double tick()
{
    const double source = (phy.rate == 162 ? 810000.0 : 1350000.0) / (model.half ? 2 : 1);
    const uint32_t word = regs[kClocks + 0x824c + 0x100000], m = regs[kClocks + 0x8254], n = (~regs[kClocks + 0x8258] & 0xffff) + m;
    return word & 0x2000 ? source * m / n : source;
}
static double framesASecond() { const uint32_t period = fed() ? regs[kIn4 + 0xc] : regs[kPort1 + 0x201c]; return period ? tick() * 1000 / period : 0; }
// A whole picture: the pixels come as fast as the stream's clock words say, a line has as many as the link was told, and the way
// they are sent is one the hardware does.
static bool whole()
{
    if (!video()) return false;
    const bool wide = regs[kPort1 + 0x2014] & 0x10;
    const double sent = tick() * (wide ? 2 : 1), said = (double)regs[kPort1 + 0x1010] / regs[kPort1 + 0x1018] * phy.rate * 1000;
    const uint32_t line = ((fed() ? regs[kIn4 + 8] : regs[kPort1 + 0x2018]) >> 16) * (wide ? 2 : 1);
    if (sent < said * 0.995 || sent > said * 1.005 || line != (regs[kPort1 + 0x101c] & 0xffff)) return false;
    return wide ? fed() || !model.narrow : tick() <= model.limit;
}
static void status(uint8_t out[6])
{
    const uint32_t state = linkBlock() ? regs[kPort1 + 0x1004] : 0;
    const unsigned pattern = dpcd[0x102] & 0x0f, lanes = dpcd[0x101] & 0x1f;
    const bool level = !model.deaf && phy.swing >= model.swing && (dpcd[0x103] & 3) == phy.swing;
    memset(out, 0, 6);
    bool clock = false, symbols = false;
    if (linkFits() && level) {
        if (pattern == 1 && (state & 1)) clock = true;
        if (pattern == 7 && (state & 8)) { clock = true; symbols = model.patternAt && now_ms - model.patternAt >= model.settle; }   // pattern 4: this display knows it, and takes its time
        if (pattern == 0 && model.trained) clock = symbols = true;
    }
    if (pattern == 7 && symbols) model.trained = true;
    if (!linkFits()) model.trained = false;
    for (unsigned n = 0; n < lanes && n < 4; ++n) out[n >> 1] |= (clock ? 1 : 0) << (4 * (n & 1)) | (symbols ? 6 : 0) << (4 * (n & 1));
    if (symbols) out[2] = 1;
    out[4] = out[5] = (uint8_t)(model.swing | model.swing << 4);                 // what it asks for on every lane, and goes on asking for, as the owner's display does
    // A picture: this display says so whatever arrives, as the owner's does; a whole one has its stream found too.
    if (pattern == 0 && video()) out[3] = whole() ? 5 : 1;
}
static void transfer(uint32_t flags)
{
    const uint32_t place = (aux.out[0] & 15u) << 16 | aux.out[1] << 8 | aux.out[2], n = aux.out[3] + 1u;
    const bool reading = aux.out[0] >> 4 & 1;
    aux.in_n = 0;
    if (!phy.channel || !(aux.control & 1)) { aux.status |= SURFACE_DP_AUX_TIMEOUT; return; }       // nothing reaches the display
    if (!(flags >> 8 & 1)) {
        if (reading && model.faster && place == 0x2200) { assert(n <= 16); memcpy(aux.in, dpcd, n); aux.in[1] = model.faster; aux.in_n = n; aux.status |= SURFACE_DP_AUX_DONE; return; }
        if (reading && place + n > sizeof(dpcd)) { memset(aux.in, 0, n); aux.in_n = n; aux.status |= SURFACE_DP_AUX_DONE; return; }      // its longer lists: nothing in them here
        assert(place + n <= sizeof(dpcd));
        if (reading) {
            if (place == 0x202) { assert(n == 6); status(aux.in); }
            else {
                if ((dpcd[0x270] & 1) && video()) {
                    // Its sums of a frame, as the owner's display gives them: nothing for the first seconds of a link's first picture; for a
                    // whole picture the same sums at every look and a count that stands; else new sums with every frame and a count that runs.
                    const double now = now_ms * 1000.0 + micro;
                    uint32_t shown = fed() ? 0x4000 + regs[kMixer2 + 0x1c] + 3 * regs[kMixer2 + 0x20] : regs[kPort1 + 0x2060];
                    uint32_t sums = 0;
                    if (!model.pictureAt || now_ms - model.pictureAt < model.wake) dpcd[0x246] = 0x20;
                    else if (whole()) { sums = shown; dpcd[0x246] = 0x22; }
                    else {
                        if (model.lookedAt > 0 && !model.blind) model.counted += (now - model.lookedAt) * framesASecond() / 1e6;
                        sums = shown + 7 * uint32_t(now_ms / 16);
                        dpcd[0x246] = uint8_t(0x20 | (uint32_t(model.counted) & 15));
                    }
                    model.lookedAt = now;
                    dpcd[0x240] = uint8_t(sums); dpcd[0x241] = uint8_t(sums >> 8); dpcd[0x242] = uint8_t(sums >> 3); dpcd[0x243] = sums ? 0x5a : 0; dpcd[0x244] = dpcd[0x245] = 0;
                    if (sums && whole() && fed() && fromMemory()) {                // a picture from memory: the sums of what the memory holds now
                        uint16_t frame[3];
                        frameSums(regs[kPort1 + 0x1028] & 0xffff, regs[kPort1 + 0x1028] >> 16, frame);
                        if (model.turned) std::swap(frame[0], frame[2]);
                        if (model.slow && tick() * (regs[kPort1 + 0x2014] & 0x10 ? 1 : 1) > 150000) frame[1] ^= 0x1234;      // pixels are missing: not the picture's sums
                        for (unsigned c = 0; c < 3; ++c) { dpcd[0x240 + 2 * c] = uint8_t(frame[c]); dpcd[0x241 + 2 * c] = uint8_t(frame[c] >> 8); }
                    }
                } else { dpcd[0x246] = 0x20; model.lookedAt = 0; }
                memcpy(aux.in, dpcd + place, n);
            }
            aux.in_n = n;
        } else {
            assert(place == 0x600 || (place >= 0x100 && place + n <= 0x10b) || (place == 0x270 && n == 1));   // what a source writes for a link, and the switch of the display's sums
            memcpy(dpcd + place, aux.out + 4, n);
        }
    } else if (reading) { for (uint32_t k = 0; k < n; ++k) aux.in[k] = edid[(aux.edid_at + k) % 256]; aux.edid_at += n; aux.in_n = n; }
    else { assert(place == 0x50 && n == 1); aux.edid_at = aux.out[4]; }
    aux.status |= SURFACE_DP_AUX_DONE;
}
static void need(bool ok, const char *what, uint64_t at)
{
    if (ok) return;
    ++model.restarts;
    fail(what, at);
}
static void touch(uint64_t at)                                     // port 1's controller: which clock a block needs
{
    const uint32_t r = uint32_t(at - kPort1);
    need(ticks(0x80b0) && ticks(0x8080), "the controller touched with its side channel's clock off: the machine restarts", at);
    if (r >= 0x1000 && r < 0x2000) {
        need(linkBlock(), "the controller's link block touched with the link's clocks off: the machine restarts", at);
        if (!model.firstLink) model.firstLink = now_ms;
    }
    if (r >= 0x2000) {
        need(linkBlock() && ticks(0x8068), "the controller's picture block touched with the pixel clock off: the machine restarts", at);
        if (!model.firstPicture) model.firstPicture = now_ms;
    }
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p, uint32_t *out, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at >= kClocks && at < kClocks + 0x10000) {
        const uint32_t r = uint32_t(at - kClocks);
        *out = regs[at];
        if (r == 0x80b0 || r == 0x8080 || r == 0x8070 || r == 0x8078 || r == 0x8068) *out = (*out & 1) | (ticks(r) ? 0 : 0x80000000u);
        else if (r == 0x8064 || r == 0x804c || r == 0x8054 || r == 0x805c) *out = 0x80000000u;      // port 0's: off
        else if (r == 0x80a8 || r == 0x80a0 || r == 0x80a4 || r == 0x809c) fail("a read of the built-in panel's clocks", at);
        return true;
    }
    if (at >= kBuiltIn && at < kBuiltIn + 0x3000) fail("a read of the built-in panel's controller", at);
    if (at >= kDpu && at < kDpu + 0x93000) {                       // the display processor: read anywhere, its interface 4 only with the pixel clock
        *out = regs[at];
        if (at >= kIn4 && at < kIn4 + 0x400) {
            need(ticks(0x8068), "the display processor's interface touched with its pixel clock off", at);
            if (at == kIn4 + 0xac) *out = regs[kIn4] == 1 && !model.lame[regs[kIn4 + 0x60] & 1] ? uint32_t((now_ms - model.fedAt) * framesASecond() / 1000) : 0;
            if (at == kIn4 + 0x26c) *out = regs[kIn4] & 1;
        }
        if (at == kPath2 + 0x18 && regs[kIn4] == 1 && ticks(0x8068)) *out = 0;      // taken at the next frame
        return true;
    }
    if (!ram.empty() && at >= reinterpret_cast<uint64_t>(ram.data()) && at < reinterpret_cast<uint64_t>(ram.data()) + kSpareSize) {      // the picture's memory
        memcpy(out, reinterpret_cast<const void *>(at), 4);
        return true;
    }
    if (at >= kUnitAt && at < kUnitAt + 0x100000) {
        // The I/O memory unit as build 8f9c9e2 found it on the device: 186 entries, pages of 4 KiB, 128 of them before 111 contexts;
        // entry 3 sends the display's stream to context 3, a first stage that is off, followed by a second stage in context 107.
        const uint32_t r = uint32_t(at - kUnitAt), first = 0x83000, second = 0xeb000;
        ++model.unitReads;
        *out = r == 0 ? 0x00200000 : r == 0x20 ? 0x7c017eba : r == 0x24 ? 0x6000006f : r == 0x48 ? (model.oldFault ? 0x80u : 0u) :
               r == 0x800 + 12 ? (0x80000000u | 2u << 16 | 0x1de0) : r == 0xc00 + 12 ? (model.passes ? 0x03010000u : 0x03000003u) :
               r == 0x1000 + 12 ? (model.single ? 0x00010000u : 0x00036b03u) : r == 0x1800 + 4 * 107 ? 1 : r == 0x1800 + 12 ? 1 :
               r == first ? (model.translated ? 0xe1u : 0xe0u) : r == first + 0x58 ? 0x400 :
               r == second ? 0x00000001 : r == second + 0x20 ? uint32_t(kTables) : r == second + 0x30 ? (24u | 1u << 6) :
               r == second + 0x58 ? (model.faulting && regs[kIn4] == 1 && fromMemory() ? 0x402u : 0x400u) : 0;
        return true;
    }
    if (at >= kTables && at < kTables + 0x4000) {
        // The second stage's table: 40 address bits from level 1, so 1024 entries of a gigabyte each in two pages; the two gigabytes of
        // memory below 4 GiB are each one piece, read and written at their own addresses. With a gap: the gigabyte at 80000000 is a
        // table of 2 MiB pieces (the third page), one of which, inside the picture's memory, is missing.
        const uint64_t index = (at - kTables) / 8;
        uint64_t word = 0;
        if (index == 2) word = model.hole ? (kTables + 0x2000) | 3 : 0x80000000ull | 0x4c1;
        else if (index == 3) word = 0xc0000000ull | 0x4c1;
        else if (index >= 1024 && index < 1536) word = 0x80000000ull + (index - 1024) * 0x200000 == 0x8f000000ull ? 0 : (0x80000000ull + (index - 1024) * 0x200000) | 0x4c1;
        *out = at & 4 ? uint32_t(word >> 32) : uint32_t(word);
        return true;
    }
    if (at >= kPort1 && at < kPort1 + 0x3000) {
        const uint32_t r = uint32_t(at - kPort1);
        touch(at);
        *out = r == 0 ? 0x10020003u : r == 0x20 ? aux.status | aux.enables : r == 0x230 ? aux.control : r == 0x238 || r == 0x2bc ? 0 : regs[at];
        if (r == 0x234) { if (aux.first) { aux.first = false; *out = 0; } else if (aux.in_at < aux.in_n) { *out = aux.in_at << 16 | uint32_t(aux.in[aux.in_at]) << 8; ++aux.in_at; } else *out = 0xffu << 16; }
        if (r == 0x24) {                                           // its second status word: ready for video, and a frame's end, latched
            const double now = now_ms * 1000.0 + micro, period = framesASecond() > 0 ? 1e6 / framesASecond() : 0;
            if (!video() || period <= 0) model.nextEnd = 0;
            else {
                if (model.nextEnd == 0) model.nextEnd = now + period;
                for (; now >= model.nextEnd; model.nextEnd += period) model.ended = !model.mute;
            }
            *out = (video() ? 1 : 0) | (model.ended ? 0x40 : 0);
        }
        if (r == 0x1040) {                                         // what the controller says it sends
            const uint32_t state = regs[kPort1 + 0x1004];
            *out = !sending() ? 0 : (state & 15) << 3 | (state == 0x80 && ticks(0x8068) && ((regs[kPort1 + 0x2010] == 1 && regs[kPort1 + 0x2000] == 1) || fed()) ? 1 : 0);
        }
        return true;
    }
    fail("a read of something the external display has no business with", at);
}
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *p, uint32_t v, uint64_t *)
{
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    if (at >= kClocks && at < kClocks + 0x10000) {
        const uint32_t r = uint32_t(at - kClocks);
        // Port 1's own and nothing else: the side channel's clock and source, the link's, the pixel clock's with its divider.
        const bool own = r == 0x8080 || r == 0x8298 || r == 0x829c || r == 0x8070 || r == 0x8078 || r == 0x8068 || r == 0x827c || r == 0x8280 || (r >= 0x824c && r <= 0x825c);
        if (!own) fail("a write to the display clock block outside port 1's registers", at);
        regs[at] = v & 0x7fffffffu;
        if ((r == 0x827c || r == 0x824c || r == 0x8298) && (v & 1)) {                               // take the setting over: only with a source that runs
            const uint32_t wanted = regs[at + 4] >> 8 & 7;
            const bool runs = !wanted || (phy.pll && wanted == (r == 0x827c ? 2u : r == 0x824c ? 4u : 9u));
            if (runs) { regs[at + 0x100000] = regs[at + 4]; regs[at] &= ~1u; }
        }
        return true;
    }
    if (at >= kBuiltIn && at < kBuiltIn + 0x3000) fail("a write to the built-in panel's controller", at);
    if (at >= kDpu && at < kDpu + 0x93000) {
        // Of the display processor only the second path's three blocks: control path 2, mixer 2, interface 4. And nothing of them
        // while any of them is in somebody's use, which the driver has to have looked for.
        // For a picture from memory also the pipe that is taken, mixer 2's partner and their merge block.
        const bool pipe = at >= kPipe1 && at < kPipe2 + 0x2000, more = pipe || (at >= kMixer3 && at < kMixer3 + 0x400) || (at >= kMerge1 && at < kMerge1 + 0x100);
        const bool own = (at >= kPath2 && at < kPath2 + 0x1000) || (at >= kMixer2 && at < kMixer2 + 0x400) || (at >= kIn4 && at < kIn4 + 0x400);
        if (!own && !more) fail("a write to the display processor outside the second path", at);
        if (model.busy || (model.busyPipe && more)) fail("a write to a block of the display processor that was in use", at);
        if (pipe) ++model.pipeWrites;
        // Stage 5: a pipe that is reading is told of another buffer. It has to be all inside the picture's memory.
        if ((at == kPipe1 + 0x14 || at == kPipe2 + 0x14) && regs[kIn4] == 1 && regs[kPath2 + 0xfc]) {
            const uint64_t bytes = uint64_t(regs[at - 0x14 + 0x24]) * (regs[at - 0x14] >> 16);
            if (v < kSpareAt || v + bytes > kSpareAt + kSpareSize) fail("a pipe that is reading is told of memory that is not the picture's", v);
        }
        if (at == kPath2 + 0x18) model.took |= v;
        if (at == kIn4 && !(v & 1)) model.took = 0;
        // A pipe begins to read: what it reads has to be the picture's memory, all of which the unit lets the display's stream reach.
        if ((at == kPath2 + 0xfc && v) || (at == kIn4 && (v & 1) && regs[kPath2 + 0xfc])) {
            const uint32_t reading = at == kIn4 ? regs[kPath2 + 0xfc] : v;
            for (unsigned side = 0; side < 2; ++side) {
                const uint64_t block = side ? kPipe2 : kPipe1;
                if (!(reading >> (17 + side) & 1)) continue;
                const uint64_t from = regs[block + 0x14], bytes = uint64_t(regs[block + 0x24]) * (regs[block] >> 16);
                if (at == kIn4 && (from < kSpareAt || from + bytes > kSpareAt + kSpareSize || !bytes)) fail("a pipe of the display processor reads what is not the picture's memory", from);
                if (model.translated || (model.hole && !model.passes && !model.single && from < 0x8f200000ull && from + bytes > 0x8f000000ull) || model.deadRam || ram.empty())
                    fail("a pipe of the display processor reads memory the I/O memory unit does not let it reach: the display block stops", from);
            }
            if (reading & ~0x60000u) fail("a pipe that was not taken is made to read", reading);
        }
        if (at >= kIn4 && at < kIn4 + 0x400) need(ticks(0x8068), "the display processor's interface touched with its pixel clock off", at);
        if (at == kIn4 && v == 1 && regs[at] != 1) model.fedAt = now_ms;
        if (at == kPath2 + 0x18) regs[kPath2 + 0x1000000] = (v >> 31 & 1) && (v >> 17 & 1) && (v >> 8 & 1) && regs[kPath2 + 0x110] == 0x10 ? 1 : regs[kPath2 + 0x1000000];
        ++model.dpuWrites;
        regs[at] = v;
        return true;
    }
    if (!ram.empty() && at >= reinterpret_cast<uint64_t>(ram.data()) && at < reinterpret_cast<uint64_t>(ram.data()) + kSpareSize) {      // the picture's memory
        if (!model.deadRam) memcpy(reinterpret_cast<void *>(at), &v, 4);
        return true;
    }
    if (at >= kUnitAt && at < kUnitAt + 0x100000) fail("a write to the I/O memory unit", at);
    if (at >= kTables && at < kTables + 0x4000) fail("a write to the I/O memory unit's tables", at);
    if (at < kPort1 || at >= kPort1 + 0x3000) fail("a write to something the external display has no business with", at);
    const uint32_t r = uint32_t(at - kPort1);
    touch(at);
    switch (r) {
    case 0x10:
        if (v & 1) {                                               // the controller's reset: its link and picture blocks and its side channel start anew
            for (auto &e : regs) if (e.first >= kPort1 + 0x1000 && e.first < kPort1 + 0x3000) e.second = 0;
            aux.control = 0;
        }
        return true;
    case 0x14: return true;
    case 0x20: aux.status &= ~(v >> 1 & 0x09249249u); if ((v & 0x24924924u) != aux.enables) fail("an interrupt enable of the controller changed", at); return true;
    case 0x24: if (v & 0x24924924u) fail("an interrupt enable of the controller set", at); if (v & 0x80) model.ended = false; return true;
    case 0x230: aux.control = v; return true;
    case 0x234: if (v & 1) { aux.in_at = 0; aux.first = true; } else { if (v >> 31) aux.out_n = 0; aux.out[aux.out_n++] = uint8_t(v >> 8); } return true;
    case 0x238: if (v & 1u << 9) transfer(v); return true;
    case 0x23c: case 0x240: case 0x24c: return true;
    }
    if (r < 0x1000) fail("a write to the controller's first block outside its reset and side channel", at);
    if (r == 0x1004 && v == 8) model.patternAt = now_ms;
    if (r == 0x1004 && v == 0x80 && !model.pictureAt) model.pictureAt = now_ms;
    if (r == 0x1004 && v == 0x80) {
        // The picture is sent: by now training is over, and the stream is described in full.
        assert(!(dpcd[0x102] & 0x0f) && regs[kPort1 + 0x1010] && regs[kPort1 + 0x1018] > 0x4000 && regs[kPort1 + 0x104c] >= 31 && regs[kPort1 + 0x1030]);
        if (regs[kIn4] == 1) assert(!regs[kPort1 + 0x2000] && !regs[kPort1 + 0x2010] && !regs[kPort1 + 0x2060]);      // two sources at once: the controller's own generator is off
        if (fed()) assert(fedRight() || model.lame[0] || model.lame[1]);          // the processor's picture: its path is complete before the controller sends
        else assert(regs[kPort1 + 0x2060] == 0x100 && regs[kPort1 + 0x2064] == 5 && regs[kPort1 + 0x2000] == 1 && regs[kPort1 + 0x2010] == 1);
        assert(regs[kPort1 + 0x1038] == 0xe4);
        ++model.pictures;
    }
    if (r == 0x1000 && (regs[at] & 1) && !(v & 1)) ++model.tookDown;
    regs[at] = v;
    return true;
}

// The PHY as SurfaceUsb3.cpp presents it to SurfaceDp.cpp.
extern "C" {
void surface_usb3_dp_describe(unsigned, const char *) {}
void surface_usb3_dp_take(unsigned n) { assert(n == 1); phy.taken = true; phy.powered = false; phy.channel = phy.pll = false; ++phy.takes; }
int surface_usb3_dp_aux(unsigned n, unsigned reversed, unsigned lanes, unsigned *cold)
{
    assert(n == 1 && (lanes == 2 || lanes == 4));
    *cold = !phy.powered;
    if (*cold) { assert(lanes != 4 || phy.taken || surface_dp_stage < 3); phy.reversed = reversed; }
    phy.powered = phy.channel = true;
    ++phy.setups;
    return 0;
}
void surface_usb3_dp_off(unsigned n) { assert(n == 1); if (phy.taken) ++phy.releases; phy.taken = phy.channel = phy.pll = false; }
int surface_usb3_dp_lanes(unsigned n, unsigned reversed, unsigned lanes, unsigned rate, uint32_t seen[5])
{
    assert(n == 1 && phy.taken && phy.powered && reversed == phy.reversed && (lanes == 4 || lanes == 2 || lanes == 1) && !phy.pll);
    assert(!ticks(0x8070) && !ticks(0x8078) && !ticks(0x8068));    // the PLL is not changed under clocks that run from it
    seen[0] = seen[1] = seen[2] = seen[3] = seen[4] = 0;
    phy.channel = true;                                            // its power word switches the side channel on with the rest
    phy.rate = rate; phy.lanes = lanes; phy.swing = phy.emphasis = 0;
    if (model.deadPll) return 213;                                 // a status did not come; the sequence was run all the same
    if (model.quiet) { phy.pll = true; return 214; }               // the PLL runs and its status is not where it is looked for
    phy.pll = true;
    seen[0] = 1; seen[1] = 3; seen[2] = 3;
    return 0;
}
int surface_usb3_dp_levels(unsigned n, unsigned rate, unsigned swing, unsigned emphasis)
{
    assert(n == 1 && phy.taken && rate == phy.rate);
    if (swing + emphasis > 3) return 2;
    phy.swing = swing; phy.emphasis = emphasis;
    return 0;
}
void surface_usb3_dp_lanes_off(unsigned n)
{
    assert(n == 1);
    assert(!ticks(0x8070) && !ticks(0x8078) && !ticks(0x8068));    // the clocks that run from the PLL are switched off first
    phy.pll = phy.channel = false;
}
uint32_t surface_usb3_dp_pixel_source(unsigned rate) { return rate == 162 ? 810000 : rate == 270 || rate == 540 || rate == 810 ? 1350000 : 0; }
}

#include "dp.h"

// ---- macOS's side of stage 5, as this test has it: it asks what SurfaceExternalDisplay.cpp asks ----------------------------------------
static struct { int built; unsigned came, went; bool ranAtGoing, gotAtGoing; surface_dp_screen is; } client;
static bool whole();
static void watcher(int there, void *ctx)
{
    assert(ctx == &client && !gScreenLock->held);
    if (there) {
        ++client.came;
        // The picture runs, both buffers are black, and the first is the one being read.
        const uint32_t *pixel = reinterpret_cast<const uint32_t *>(ram.data());
        assert(surface_dp_screen_get(&client.is) && surface_dp_screen_buffer(0) == ram.data() && regs[kIn4] == 1 && regs[kPipe1 + 0x14] == kSpareAt && g->port[1].lit);
        for (uint64_t k = 0; k < uint64_t(client.is.stride) * client.is.picture.height * client.is.buffers / 4; k += 4099) assert(!pixel[k]);
    } else {
        ++client.went;
        // The picture still runs while macOS ends its frames; nothing more is given or taken.
        surface_dp_screen scratch;
        client.ranAtGoing = regs[kIn4] == 1 && g->port[1].lit;
        client.gotAtGoing = surface_dp_screen_get(&scratch) || surface_dp_screen_show(0) || surface_dp_screen_buffer(0);
    }
}
extern "C" int surface_screen_attach(void)
{
    if (client.built) surface_dp_screen_watch(watcher, &client);
    return client.built ? 0 : 1;
}
extern "C" void surface_screen_stats(uint32_t out[24]) { for (unsigned k = 0; k < 24; ++k) out[k] = 1000 * k; }

static void timing(uint8_t *d, uint32_t khz, unsigned w, unsigned hb, unsigned h, unsigned vb, unsigned hf, unsigned hs, unsigned vf, unsigned vs, uint8_t flags)
{
    d[0] = uint8_t(khz / 10); d[1] = uint8_t(khz / 10 >> 8);
    d[2] = uint8_t(w); d[3] = uint8_t(hb); d[4] = uint8_t((w >> 8) << 4 | hb >> 8);
    d[5] = uint8_t(h); d[6] = uint8_t(vb); d[7] = uint8_t((h >> 8) << 4 | vb >> 8);
    d[8] = uint8_t(hf); d[9] = uint8_t(hs); d[10] = uint8_t((vf & 15) << 4 | (vs & 15));
    d[11] = uint8_t((hf >> 8) << 6 | (hs >> 8) << 4 | (vf >> 4) << 2 | vs >> 4);
    d[12] = 0x58; d[13] = 0x2c; d[14] = 0x21; d[17] = flags;
}
static void sum(uint8_t *b) { uint8_t s = 0; for (unsigned n = 0; n < 127; ++n) s = uint8_t(s + b[n]); b[127] = uint8_t(0 - s); }

// A start with the owner's display plugged into port 1: 3840 x 2160 at 59.998 Hz, four lanes, the plug reversed, pin assignment C.
static void begin(unsigned lanesUse = SURFACE_TYPEC_DP4)
{
    regs.clear(); lines.clear(); aux = {}; phy = {}; model = {}; now_ms = 60000; micro = announcedAt = 0; acknowledged = 0;
    memset(dpcd, 0, sizeof dpcd); memset(edid, 0, sizeof edid);
    aux.enables = 1u << 5;                                         // somebody's enable: to be left as it is
    regs[kDpu + 0x15000 + 0x14] = 0xf0000000; regs[kDpu + 0x15000 + 0xf4] = 0x20; regs[kDpu + 0x15000 + 0x130] = 1; regs[kDpu + 0x15000 + 0xfc] = 0x10000;    // the built-in screen's path
    regs[kDpu + 0x4000 + 0x14] = 0xf9a20000; regs[kDpu + 0x4000 + 0x24] = 0x2250; regs[kDpu + 0x39000] = 1; regs[kIn4 + 0x25c] = 0xf000f;
    regs[kDpu + 0x15000 + 0x12c] = 0x10000;                        // path 0 as build 8f9c9e2 read it: pipes 10000/10000
    regs[kPipe0 + 0x00] = regs[kPipe0 + 0x0c] = regs[kMixer0 + 4] = 0x05b80894; regs[kPipe0 + 0x30] = 0x237ff; regs[kPipe0 + 0x34] = 0x03020001; regs[kPipe0 + 0x38] = 0x80000000;
    regs[kPipe0 + 0x60] = 0xffff; regs[kPipe0 + 0x64] = 0xff00; regs[kPipe0 + 0x6c] = 0x10001; regs[kPipe0 + 0x74] = 0x00112233; regs[kPipe0 + 0x108] = 0x05b80894; regs[kPipe0 + 0xa04] = 0x4000;
    regs[kMixer0 + 0x14] = 0xc0c0; regs[kMixer0 + 0x40] = 0x22; regs[kMixer0 + 0x44] = 0x00c0c040; regs[kMixer0 + 0x48] = 0xff;
    for (unsigned k = 1; k < 11; ++k) regs[kMixer0 + 0x44 + 0x30 * k] = 0xc0c0;
    regs[kMixer2 + 0x14] = 0xc0c0; regs[kDpu + 0x6b000] = 4;      // mixer 2 and its ping-pong as that build read them
    if (!ram.empty()) memset(ram.data(), 0, ram.size());
    spareMaps = wrongMaps = 0;
    regs[kClocks + 0x80b0] = 1;                                    // the display's bus clock runs; every clock of port 1 is off, as the firmware leaves it
    const uint8_t abilities[16] = {0x14, 0x14, 0xc4, 0x83, 0x01, 0, 0x01, 0, 0, 0, 0, 0, 0, 0, 0x84, 0};       // 16 ms between two looks at a training pattern, as the owner's display
    memcpy(dpcd, abilities, 16);
    static const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memcpy(edid, header, 8);
    edid[8] = 0x06; edid[9] = 0x10; edid[18] = 1; edid[19] = 4; edid[21] = 60; edid[22] = 34; edid[126] = 1;
    timing(edid + 54, 529190, 3840, 80, 2160, 90, 8, 32, 12, 8, 0x1a);
    sum(edid);
    edid[128] = 2; edid[129] = 3; edid[130] = 4;                   // a CTA block with one more picture in detail: 2560 x 1440 at 60 Hz
    timing(edid + 132, 241500, 2560, 160, 1440, 41, 48, 32, 3, 5, 0x1a);
    timing(edid + 150, 148500, 1920, 280, 1080, 45, 88, 44, 4, 5, 0x1e);      // and 1920 x 1080 at 60 Hz, as every display knows it
    sum(edid + 128);
    if (!g) g = static_cast<Dp *>(calloc(1, sizeof(Dp)));
    else memset(static_cast<void *>(g), 0, sizeof(Dp));
    g->dispcc.at = reinterpret_cast<volatile uint8_t *>(kClocks);
    g->controller[0].at = reinterpret_cast<volatile uint8_t *>(kPort0);
    g->controller[1].at = reinterpret_cast<volatile uint8_t *>(kPort1);
    g->walked = 0x3ff;                                             // as the thread sets it: every kind of step has run on the device
    gWatcher = nullptr;
    client.came = client.went = 0;
    client.ranAtGoing = client.gotAtGoing = false;
    surface_dp_probe();
    Port &p = g->port[1];
    p.report = {1, SURFACE_TYPEC_REVERSED, uint8_t(lanesUse), 1, 'C', 1, 0, 0xff01};
    p.reported = p.waiting = true;
    p.reports = 1;
}
static void unplug()
{
    model.pictureAt = 0;
    Port &p = g->port[1];
    p.report = {1, SURFACE_TYPEC_NO_PLUG, SURFACE_TYPEC_NOTHING, 0, 0, 0, 0, 0};
    p.waiting = true;
    handle(1, true);
}
// Everything of stage 3 is off: no clock of the link or the picture, the PLL, and the controller sends nothing.
static void allOff(bool released)
{
    Port &p = g->port[1];
    assert(!(regs[kClocks + 0x8070] & 1) && !(regs[kClocks + 0x8078] & 1) && !(regs[kClocks + 0x8068] & 1) && !phy.pll);
    assert(!p.lanes && !p.linkClocks && !p.pixelClock && !p.lit);
    if (!model.busy) assert(!p.fed && !regs[kIn4] && !regs[kPath2 + 0xf4] && !regs[kPath2 + 0x130]);      // the display processor's second path is nobody's again
    assert(!p.piped && !p.paired && !regs[kPath2 + 0x12c] && !regs[kPath2 + 0xfc] && !regs[kPath2 + 0xe4] && !regs[kMerge1 + 4] && !wrongMaps);      // no pipe reads, no mixers joined
    assert(regs[kDpu + 0x15000 + 0xf4] == 0x20 && regs[kDpu + 0x15000 + 0x12c] == 0x10000 && regs[kPipe0 + 0x14] == 0xf9a20000 && regs[kMixer0 + 0x44] == 0x00c0c040);      // the firmware's own path is as it was
    if (released) assert(!phy.taken && phy.takes == phy.releases);
    assert(aux.enables == 1u << 5 && !model.restarts);
}

static void told(int) { fputs(lines.c_str(), stderr); }                 // a failed assertion: the log up to it

// The pixel clock the divider is set to give from a source of so many kHz.
static double divided(double source)
{
    const uint32_t m = regs[kClocks + 0x8254], n = (~regs[kClocks + 0x8258] & 0xffff) + m;
    return regs[kClocks + 0x8250] & 0x2000 ? source * m / n : source;
}
static double words() { return (double)regs[kPort1 + 0x1010] / regs[kPort1 + 0x1018]; }

int main()
{
    signal(SIGABRT, told);
    // 1. The machine as the device's logs make it out: at 5.4 Gbit/s the PHY's output for the pixel clock is half of Linux's number.
    //    The measuring way shows it (30 frames a second where 60 were set), is set up again with the true number and gives a whole
    //    picture; so do the two ways with two pixels a tick and half the widths; the preferred picture with one pixel a tick is too
    //    fast for the controller, and two pixels a tick with whole widths is no picture. Way 2 stays.
    begin();
    model.half = true;
    {
        const uint64_t from = now_ms;
        handle(1, true);
        Port &p = g->port[1];
        assert(acknowledged == 1 && p.asked && p.known && p.pictures == 3 && p.picture[0].pixel_khz == 529190 && p.picture[1].width == 2560 && p.picture[2].width == 1920);
        assert(phy.takes == 1 && phy.reversed == 1 && p.lit && p.lanes && p.linkClocks && p.pixelClock && p.rate == 540 && p.width == 4);
        assert(said("way 1: the small picture, one pixel a clock tick") && said("it also names 2560 x 1440") && said("try 1, 4 lanes at 5.40 Gbit/s: trained; drive level 1, emphasis 0, second pattern 4"));
        assert(said("frames in 800 ms: 29.9") && said("measured: at 5.40 Gbit/s the PHY's output for the pixel clock is 675000 kHz, 1/2 of Linux's number (1350000 kHz): set up again with that"));
        assert(said("(the PHY's output as measured here, not Linux's number)") && said("frames in 800 ms: 59.9") && p.sourceKhz == 675000 && p.sourceRate == 540);
        assert(said("ways 1 to 5: 1 1 1 0 0") && said("Way 2 stays: a whole picture arrives with it") && model.pictures == 7);
        assert(said("they stand still: a whole picture arrives") && said("they change from frame to frame: what arrives is not the picture"));
        // What stays: the preferred picture, two pixels a tick, 264595 kHz out of the PHY's true 675 MHz, the generator at half the
        // widths, the link told the picture as it is, the stream's clock words the picture's own rate over the link's.
        assert((regs[kClocks + 0x8280] & 0x71f) == (2u << 8 | 1) && (regs[kClocks + 0x8250] & 0x3700) == (4u << 8 | 0x2000));
        assert(divided(675000) > 264594 && divided(675000) < 264596 && (regs[kPort1 + 0x2014] & 0x10) && words() > 0.97998 && words() < 0.97999);
        assert(regs[kPort1 + 0x2018] == (1960u << 16 | 16) && regs[kPort1 + 0x201c] == 1960u * 2250 && regs[kPort1 + 0x204c] == ((1960u - 4 - 1) << 16 | 36));
        assert(dpcd[0x600] == 1 && dpcd[0x100] == 0x14 && dpcd[0x101] == 0x84 && dpcd[0x107] == 0x10 && dpcd[0x108] == 1 && dpcd[0x102] == 0 && (dpcd[0x103] & 3) == 1);
        assert(regs[kPort1 + 0x1008] == (2u << 13 | 0x107 | 3u << 4 | 0x40) && regs[kPort1 + 0x101c] == (2250u << 16 | 3920) && regs[kPort1 + 0x1028] == (2160u << 16 | 3840));
        assert(regs[kPort1 + 0x104c] == 0x21 && regs[kPort1 + 0x1030] == 0x00110019 && regs[kPort1 + 0x1034] == 0 && said("(Linux's numbers)"));
        assert((regs[kPort1 + 0x1000] & (3u << 23 | 1u << 25 | 1)) == (3u << 23 | 1u << 25 | 1) && (regs[kPort1 + 0x102c] & 0xe1) == 0x21);
        assert((dpcd[0x270] & 1) && regs[kPort1 + 0x2060] == 0x100 && regs[kPort1 + 0x1004] == 0x80 && said("port 1, link block at 40:") && said("the display's registers at 200:"));
        // The first picture came within a second and a half of the plug; all of it took under a minute; every way was on the screen for
        // some seconds.
        assert(model.firstPicture - 60000 < 1500 && now_ms - from < 60000 && now_ms - from > 7 * 3000 && p.watched == 0 && g->walked == 1023);
        // A report that changes nothing leaves the picture alone; the plug pulled takes everything down and gives the lanes back.
        p.waiting = true;
        handle(1, true);
        assert(p.lit && model.pictures == 7 && phy.takes == 1);
        unplug();
        assert(!p.asked && said("the display is gone") && model.tookDown == 7);
        allOff(true);
        // Plugged in again in the same start: what was measured is kept, the measuring way runs once.
        lines.clear();
        p.report = {1, SURFACE_TYPEC_REVERSED, SURFACE_TYPEC_DP4, 1, 'C', 1, 0, 0xff01};
        p.waiting = true;
        handle(1, true);
        assert(p.lit && !said("measured:") && said("Way 2 stays") && model.pictures == 13 && divided(675000) > 264594 && divided(675000) < 264596);
        unplug();
        allOff(true);
    }

    // 2. A machine on which Linux's number holds: said, nothing is set up twice, way 2 stays with the same picture from 1350 MHz.
    begin();
    handle(1, true);
    assert(g->port[1].lit && said("is 1350000 kHz, 1/1 of Linux's number (1350000 kHz)") && !said("the ways start again with that") && !said("not Linux's number") && model.pictures == 6);
    assert(said("ways 1 to 5: 1 1 1 0 0") && said("Way 2 stays") && divided(1350000) > 264594 && divided(1350000) < 264596 && (regs[kPort1 + 0x2014] & 0x10) && regs[kPort1 + 0x2018] == (1960u << 16 | 16));
    unplug();
    allOff(true);

    // 3. The controller's generator does not follow two pixels a tick: the small picture with one pixel a tick stays, at its true
    //    clock, the generator counting whole widths.
    begin();
    model.half = model.narrow = true;
    handle(1, true);
    assert(g->port[1].lit && said("ways 1 to 5: 1 0 0 0 0") && said("Way 1 stays: a whole picture arrives with it") && !(regs[kPort1 + 0x2014] & 0x10));
    assert(divided(675000) > 241499 && divided(675000) < 241501 && regs[kPort1 + 0x1028] == (1440u << 16 | 2560) && regs[kPort1 + 0x2018] == (2720u << 16 | 32));
    assert(regs[kPort1 + 0x104c] == 0x34 && regs[kPort1 + 0x1034] == 0x00270023);
    unplug();
    allOff(true);

    // 4. Nothing gives a whole picture: way 1 stays as the plainest. And a controller whose status word never shows a frame's end:
    //    the display's own count of frames is gone by, and the half is found all the same.
    begin();
    model.half = model.narrow = true;
    model.limit = 1;
    handle(1, true);
    assert(g->port[1].lit && said("ways 1 to 5: 0 0 0 0 0") && said("Way 1 stays: none gave a whole picture, this is the plainest") && regs[kPort1 + 0x1028] == (1440u << 16 | 2560) && regs[kPort1 + 0x1004] == 0x80);
    unplug();
    allOff(true);
    begin();
    model.half = model.mute = true;
    handle(1, true);
    assert(g->port[1].lit && said("ended 0 frames in 800 ms") && said("the controller's status word shows no frame ends: the display's count of frames is gone by") && said("the display counts 30.0"));
    assert(said("is 675000 kHz, 1/2 of Linux's number") && said("Way 2 stays: a whole picture arrives with it") && g->port[1].sourceKhz == 675000);
    unplug();
    allOff(true);
    //    Neither counts: said, Linux's number is kept, the ways run all the same, and a whole picture is still told: by its sums.
    begin();
    model.mute = model.blind = true;
    handle(1, true);
    assert(g->port[1].lit && said("neither the controller nor the display counts frames: the PHY's output for the pixel clock is left at Linux's number, 1350000 kHz, for now") && said("its counts 22 22 22 22: they stand still: a whole picture arrives"));
    assert(said("ways 1 to 5: 1 1 1 0 0") && said("Way 2 stays") && !g->port[1].sourceKhz);      // a whole picture is told by its sums alone, as on the owner's display
    unplug();
    allOff(true);

    // 5. One way asked for (kern.surface_dp_try=4): the measuring one first, then that one alone, left whatever arrives. Changed to 3
    //    while it runs: taken down and set up again from the start, as the thread does it.
    begin();
    model.half = true;
    surface_dp_try = 4;
    handle(1, true);
    assert(g->port[1].lit && said("way 4: the preferred picture, one pixel a tick") && said("Way 4 stays as asked") && !said("way 2:") && !said("way 5:") && !(regs[kPort1 + 0x2014] & 0x10));
    assert(divided(675000) > 529189 && divided(675000) < 529191 && regs[kPort1 + 0x2018] == (3920u << 16 | 32));
    surface_dp_try = 3;
    {
        Port &p = g->port[1];
        down(1, false);
        surface_usb3_dp_off(1);
        p.asked = p.known = false;
        lines.clear();
        handle(1, false);
        assert(p.lit && said("Way 3 stays: a whole picture arrives with it") && regs[kPort1 + 0x1028] == (1440u << 16 | 2560) && (regs[kPort1 + 0x2014] & 0x10) && phy.takes == 2);
        assert(regs[kPort1 + 0x2018] == (1360u << 16 | 16) && divided(675000) > 120749 && divided(675000) < 120751);
    }
    unplug();
    allOff(true);
    surface_dp_try = 0;

    // 6. A cable that carries 2.7 Gbit/s and no more: at 5.4 the display does not find the clock; the small picture comes up on the
    //    slower link, is measured there, and stays; what is left cannot carry the preferred picture.
    begin();
    model.half = true;
    model.fastest = 270;
    handle(1, true);
    {
        Port &p = g->port[1];
        assert(said("try 1, 4 lanes at 5.40 Gbit/s: the display did not find the clock") && said("what is left (4 lanes at 2.70 Gbit/s) cannot carry this picture"));
        assert(p.lit && p.rate == 270 && p.width == 4 && said("try 2, 4 lanes at 2.70 Gbit/s: trained") && dpcd[0x100] == 0x0a && p.sourceRate == 270 && p.sourceKhz == 675000);
        assert(said("ways 1 to 5: 1 -1 1 -1 -1") && said("Way 1 stays") && regs[kPort1 + 0x104c] == 0x34 && regs[kPort1 + 0x1030] == 0x001c0024 && regs[kPort1 + 0x1034] == 0x00450047);
    }
    unplug();
    allOff(true);

    //    A display that takes 200 ms to line the lanes up, twice what the standard's six looks give it: the looks go on, it trains at
    //    the first try, nothing is given away. One that takes longer than all the looks: the same link is set up twice more, then
    //    the slower ones as before, and that is the end.
    begin();
    model.half = true;
    model.settle = 200;
    handle(1, true);
    assert(g->port[1].lit && g->port[1].rate == 540 && g->port[1].width == 4 && !said("the same link is set up again") && !said("found the clock and not the symbols") && said("Way 2 stays"));
    assert(said("second pattern 4 at 13 looks") || said("second pattern 4 at 12 looks"));
    unplug();
    allOff(true);
    begin();
    model.settle = 5000;
    handle(1, true);
    assert(!g->port[1].lit && said("try 1, 4 lanes at 5.40 Gbit/s: the display found the clock and not the symbols") && said("second pattern 4 at 36 looks"));
    assert(said("the same link is set up again (1 of 2)") && said("the same link is set up again (2 of 2)") && said("the measuring way did not come up") && !model.pictures);
    allOff(false);
    unplug();
    allOff(true);
    //    A display that begins to sum frames only three seconds into its first picture (the default here, as the owner's) is waited
    //    for; one that takes ten is not there for the first way: said, the next way that it counts in is the measurement, and the ways
    //    start again from the first with what was found.
    begin();
    model.half = model.mute = true;                                // as on the device: the controller's word shows no frame ends
    model.wake = 10000;
    handle(1, true);
    assert(g->port[1].lit && said("neither the controller nor the display counts frames") && said("is 675000 kHz, 1/2 of Linux's number") && g->port[1].sourceKhz == 675000);
    assert(said("ways 1 to 5: 1 1 1 0 0") && said("Way 2 stays: a whole picture arrives with it"));
    unplug();
    allOff(true);

    // 7. The PLL does not lock: a status that did not come is said, and what ends the try is the display clock block not taking the
    //    PLL's clock. Nothing of the controller's link is touched, everything is off, the display stays asked.
    begin();
    model.deadPll = true;
    handle(1, true);
    assert(!g->port[1].lit && said("a status did NOT come (step 213)") && said("NOT taken over (the PLL's clock does not arrive)") && !model.firstLink && !model.pictures && g->port[1].asked);
    assert(said("the measuring way did not come up: nothing shown") && !said("way 2:"));
    allOff(false);
    unplug();
    allOff(true);
    //    The PLL locks and its status registers are not where they are looked for: said, and the picture comes all the same.
    begin();
    model.quiet = true;
    handle(1, true);
    assert(g->port[1].lit && said("a status did NOT come (step 214)") && said("Way 2 stays"));
    unplug();
    allOff(true);

    // 8. A display that never finds the clock, whatever the drive: every rate is tried with the drive raised to the top, down to the one
    //    that cannot carry the small picture, and that is the end of it.
    begin();
    model.deaf = true;
    model.swing = 3;
    handle(1, true);
    assert(!g->port[1].lit && !model.pictures && said("try 2, 4 lanes at 2.70 Gbit/s: the display did not find the clock; drive level 3, emphasis 0"));
    assert(said("what is left (4 lanes at 1.62 Gbit/s) cannot carry this picture") && said("the measuring way did not come up") && g->port[1].asked);
    allOff(false);
    unplug();
    allOff(true);

    // 9. A dock: two lanes for the display, two for USB 3, at 5.4 Gbit/s a lane. They do not carry 3840 x 2160 at 60 Hz: the best
    //    picture they do carry is shown, the PHY is DisplayPort's alone, and the dock says what it is.
    begin(SURFACE_TYPEC_USB3_DP2);
    model.half = true;
    dpcd[5] = 1; dpcd[7] = 1; dpcd[0x80] = 3;
    memcpy(dpcd + 0x500, "\x00\x1c\xf8" "Dock12", 9);
    handle(1, true);
    {
        Port &p = g->port[1];
        assert(p.asked && p.known && phy.takes == 1 && p.lit && p.width == 2 && p.rate == 540 && phy.lanes == 2 && p.picture[0].width == 2560 && p.picture[0].height == 1440 && whole());
        assert(said("two lanes are the display's") && said("2560 x 1440 at 59.950 Hz is the best picture they carry") && said("a dock or adapter is in between: maker 001cf8 \"Dock12\"") && said("the first HDMI"));
    }
    unplug();
    allOff(true);

    // 10. Stage 2 as it was: the display is asked, nothing more; no picture is collected, no lane is taken.
    stageSwitch = 2;
    begin();
    handle(1, true);
    assert(surface_dp_stage == 2 && g->port[1].asked && !phy.takes && !g->port[1].pictures && !model.firstLink && !said("way 1"));
    unplug();
    allOff(true);
    stageSwitch = 9;                                               // more than there is: the last stage written
    begin();
    assert(surface_dp_stage == 5 && said("the screen for macOS: this build has none: stage 4 instead (1)") && !gWatcher);

    // 12. What a display gets without anything asked (surface-dptry unset), stage 3: the picture known to work, at once, with the
    //     PHY's output at 5.4 Gbit/s as measured on the device; nothing is measured, no other way is put on the screen.
    stageSwitch = 3;
    trySwitch = 0;
    begin();
    model.half = model.mute = true;
    {
        const uint64_t from = now_ms;
        handle(1, true);
        Port &p = g->port[1];
        assert(p.lit && !p.fed && p.sourceKhz == 675000 && said("way 2 stays: the controller's own picture, as it is known to work") && !said("way 1:") && !said("ended 0 frames"));
        assert(regs[kPort1 + 0x1028] == (2160u << 16 | 3840) && (regs[kPort1 + 0x2014] & 0x10) && model.pictures == 1 && model.firstPicture - from < 1500 && whole() && !model.dpuWrites);
        assert(divided(675000) > 264594 && divided(675000) < 264596 && !said("the display processor"));
    }
    unplug();
    allOff(true);
    //     A cable for 2.7 Gbit/s: the small picture comes up there, the PHY's output is not known at that rate, and the five ways with
    //     their measuring follow by themselves.
    begin();
    model.half = true;
    model.fastest = 270;
    handle(1, true);
    assert(g->port[1].lit && g->port[1].rate == 270 && said("the PHY's output for the pixel clock is not known at this link rate: the five ways in turn") && g->port[1].sourceKhz == 675000);
    assert(said("ways 1 to 5: 1 -1 1 -1 -1") && said("Way 1 stays") && whole());
    unplug();
    allOff(true);

    // 13. Stage 4, first part: a picture of one colour from the display processor (as build 8f9c9e2 ran it on the device; asked for
    //     alone by surface-dptry=8). The second path is found free and set up (control path 2, mixer 2, interface 4, nothing else:
    //     the model fails any other write, and any touch of the interface without its pixel clock), three colours are shown in each
    //     of the two ways, and the first that runs stays. Pulled: the path is taken away before the clocks go.
    stageSwitch = 4;
    trySwitch = 8;
    begin();
    model.half = model.mute = true;
    handle(1, true);
    {
        Port &p = g->port[1];
        assert(surface_dp_stage == 4 && p.lit && p.fed && !p.piped && fedRight() && !fromMemory() && whole() && said("the display processor's picture stays, one pixel a tick") && g->walked == 1023);
        assert(said("the display processor's second path as found: path 2 interfaces 0 mixers 0 pipes 0/0; interface 4 on=0 mux=f000f; used by other paths 0 (0 not read)"));
        // The interface's timing for the model's 2560 x 1440 in 2720 x 1481: the sync 32 and the back porch 80 before the picture, 5
        // lines of sync and 33 of back porch above it, the front porches (48, 3 lines) after.
        assert(regs[kIn4 + 0x8] == (2720u << 16 | 32) && regs[kIn4 + 0xc] == 1481u * 2720 && regs[kIn4 + 0x14] == 5u * 2720 && regs[kIn4 + 0x3c] == ((112u + 2559) << 16 | 112));
        assert(regs[kIn4 + 0x1c] == 38u * 2720 + 112 && regs[kIn4 + 0x24] == 1478u * 2720 - 1 - 48 && regs[kIn4 + 0x4] == 0x60000000 && regs[kIn4 + 0x60] == 0x10 && regs[kIn4 + 0x90] == 0x213f);
        assert(regs[kIn4 + 0x50] == 2 /* sync across positive, down negative */ && (regs[kIn4 + 0x25c] & 15) == 2 && regs[kIn4 + 0x25c] >> 4 == 0xf000 && regs[kPath2 + 0x14] == 0xf0000000 && regs[kMixer2 + 4] == (1440u << 16 | 2560));
        assert(said("colour 3: the interface has ended") && said("one pixel a tick: the interface ends 60.0") && said("two pixels a tick: the interface ends 60.0") && said(": runs"));
        // The built-in screen's path is as it was, the controller's own generator is off, and neither the pipe nor the unit was wanted.
        assert(regs[kDpu + 0x15000 + 0xf4] == 0x20 && regs[kDpu + 0x15000 + 0x130] == 1 && regs[kDpu + 0x39000] == 1 && !regs[kPort1 + 0x2060] && !regs[kPort1 + 0x2000]);
        assert(!model.pipeWrites && !model.unitReads && !spareMaps && said("the display processor's path 0: top f0000000 interfaces 20 mixers 1 pipes 10000/10000 merge 0"));
        assert(said("the display processor's mixer 2: mode 0 size 0 source c0c0 colour 0 0; ping-pong 2: 4 0 0 0; its merge block: 0 0 0 (0 not read)") && said("they stand still: a whole picture arrives"));
        const unsigned looks = model.dpuWrites;
        lines.clear();
        p.waiting = true;                                          // a report that changes nothing: the picture is left, the processor is not looked at again
        handle(1, true);
        assert(p.lit && p.fed && model.dpuWrites == looks && !said("the display processor's path"));
    }
    unplug();
    assert(said("the display processor's second path is taken away") && !regs[kIn4] && !regs[kPath2 + 0xf4] && !regs[kPath2 + 0x130] && (regs[kIn4 + 0x25c] & 15) == 15 && !g->port[1].fed);
    allOff(true);
    //     The interface does not run with one pixel a tick: two stay. With neither: said, the processor's path is taken away, and the
    //     controller's own picture is there as in stage 3.
    begin();
    model.half = model.mute = true;
    model.lame[0] = true;
    handle(1, true);
    assert(g->port[1].lit && g->port[1].fed && fedRight() && said("one pixel a tick: the interface ends 0.000") && said("the display processor's picture stays, two pixels a tick"));
    // Two pixels a tick: the front porches counted into the back ones, the widths halved.
    assert(regs[kIn4 + 0x8] == (1360u << 16 | 16) && regs[kIn4 + 0x60] == 0x11 && regs[kIn4 + 0x3c] == ((80u + 1279) << 16 | 80) && regs[kIn4 + 0xc] == 1481u * 1360 && (regs[kPort1 + 0x2014] & 0x10));
    assert(regs[kIn4 + 0x1c] == 41u * 1360 + 80 && regs[kIn4 + 0x24] == 1481u * 1360 - 1);
    unplug();
    allOff(true);
    begin();
    model.half = model.mute = true;
    model.lame[0] = model.lame[1] = true;
    handle(1, true);
    assert(g->port[1].lit && !g->port[1].fed && !regs[kIn4] && !regs[kPath2 + 0xf4] && said("ran in neither way: back to the controller's own") && said("way 2 stays: the controller's own picture"));
    assert(regs[kPort1 + 0x2060] == 0x100 && regs[kPort1 + 0x1028] == (2160u << 16 | 3840) && whole());
    unplug();
    allOff(true);
    //     The second path is somebody's (its control path names an interface): nothing of the processor is written, stage 3's picture.
    begin();
    model.half = model.mute = true;
    model.busy = true;
    regs[kPath2 + 0xf4] = 0x10;
    handle(1, true);
    assert(g->port[1].lit && !g->port[1].fed && !model.dpuWrites && said("the second path is not free: the display processor is left alone") && said("way 2 stays: the controller's own picture") && whole());
    unplug();
    allOff(true);
    //     Another path uses the interface: the same.
    begin();
    model.half = model.mute = true;
    model.busy = true;
    regs[kDpu + 0x16000 + 0xf4] = 0x10;
    handle(1, true);
    assert(g->port[1].lit && !g->port[1].fed && !model.dpuWrites && said("used by other paths 2") && said("way 2 stays: the controller's own picture"));
    unplug();
    allOff(true);

    // 14. Stage 4, second part: a picture from memory, what a display gets with nothing asked. The unit is read and not written
    //     (the model fails a write): the stream goes to a first stage that is off and a second stage whose table has the firmware's
    //     picture and all of the new one at their own addresses. The memory is mapped write-combining and tried. The pipe and the
    //     mixers are set from the firmware's own; the small picture on one mixer, then the preferred one on two, each with the bars
    //     and then the bars turned round; the preferred one stays. The model fails the test if a pipe reads anything but that memory,
    //     or memory the unit does not let the stream reach.
    trySwitch = 0;
    begin();
    model.half = model.mute = true;
    {
        const uint64_t from = now_ms;
        handle(1, true);
        Port &p = g->port[1];
        const uint32_t *pixel = reinterpret_cast<const uint32_t *>(ram.data());
        assert(p.lit && p.fed && p.piped && p.paired && fromMemory() && memoryRight() && whole() && g->walked == 1023 && spareMaps == 1 && !wrongMaps && now_ms - from < 40000);
        assert(said("the display's stream: entry 3, context 3 (kind 36b03, control e0); behind it context 107 (kind 0, 64-bit 1, control 1, table f0000000, setup 58)"));
        assert(said("second stage, 40 address bits from level 1: the firmware's picture at f9a20000: level 1 entry c00004c1: read at f9a20000"));
        assert(said("the new picture's 33177600 bytes at 8d900000: 1 pieces, the first at level 1 entry 800004c1: all of it is read at its own address"));
        assert(said("the picture's memory: 64 MiB at 8d900000") && said("mapped, 65 places tried, 0 did NOT hold"));
        assert(said("the firmware's picture: pipe 0 size 5b80894 shown 5b80894, mixer 0 mode 0 source c0c0, first stage 22 c0c041 ff; its pipe is named 1 times in the mixer (0 not read)"));
        assert(said("mixer 0 mode 0 source c0c0, first stage 22 c04241 ff") && said("the display processor's clock: source 0 0; its PLL:"));
        assert(said("the firmware's pipe: 0=5b80894 c=5b80894 24=2250 30=237ff 34=3020001 38=80000000 60=ffff 64=ff00 6c=10001 74=112233 108=5b80894"));
        assert(said("a picture from memory, the small picture on one mixer: 60.0") && said("a picture from memory, the preferred picture on two mixers: 60.0") && !said("does NOT run"));
        assert(said(": EQUAL; count") && !said("NOT equal") && !said("none yet") && said("the display's sums are the picture's: runs, and every pixel arrives as written"));
        assert(said("the picture from memory stays: the preferred picture on two mixers, proven by the display's sums") && !said("the least picture"));
        // The pipes: each its half of the preferred picture, lines of 3840 pixels, the same memory, the right one beginning half way
        // across in the memory and on the screen; the sizes the firmware's pipe holds elsewhere follow; everything else is the
        // firmware's. The mixers: half the width each, the right one marked, both with both pipes staged.
        assert(regs[kPipe1] == (2160u << 16 | 1920) && regs[kPipe1 + 0x24] == 15360 && regs[kPipe1 + 0x14] == 0x8d900000 && regs[kPipe1 + 0x108] == (2160u << 16 | 1920) && regs[kPipe1 + 0x60] == 0xffff);
        assert(regs[kPipe2] == (2160u << 16 | 1920) && regs[kPipe2 + 0x8] == 1920 && regs[kPipe2 + 0x10] == 1920 && regs[kPipe2 + 0x14] == 0x8d900000 && !regs[kPipe1 + 0x8] && regs[kPath2 + 0xfc] == 0x60000);
        assert(regs[kPipe1 + 0x38] == 0x80000000 && regs[kPipe1 + 0x74] == 0x00112233 && regs[kMixer2 + 4] == (2160u << 16 | 1920) && regs[kMixer3 + 4] == (2160u << 16 | 1920) && regs[kMixer3] == 0x80000000);
        assert(regs[kIn4 + 0x60] == 0x11 && regs[kIn4 + 0x8] == (1960u << 16 | 16) && (regs[kPort1 + 0x2014] & 0x10) && regs[kPath2 + 0x130] == 0xc && regs[kMixer2 + 0x48] == 0xff && regs[kMixer3 + 0x40] == 0x22);
        // What the memory holds at the end: the bars in their first order (white, yellow ... black), a white line round them, the ramp
        // below, and two grey squares.
        assert(pixel[0] == 0xffffffff && pixel[2160u * 3840 - 1] == 0xffffffff && pixel[100u * 3840 + 100] == 0xffffffff && pixel[100u * 3840 + 600] == 0xffffff00 && pixel[100u * 3840 + 3700] == 0xff000000);
        assert(pixel[2000u * 3840 + 10] == 0xff000000 && pixel[2000u * 3840 + 3829] == 0xfffefefe && pixel[810u * 3840 + 960] == 0xff808080 && pixel[810u * 3840 + 2880] == 0xff808080 && pixel[810u * 3840 + 1920] != 0xff808080);
        if (getenv("SURFACE_DP_DUMP")) fputs(lines.c_str(), stderr);      // the whole log of this case, to read it as the device would write it
        const unsigned looks = model.dpuWrites, asked = model.unitReads;
        lines.clear();
        p.waiting = true;                                          // a report that changes nothing: the picture is left
        handle(1, true);
        assert(p.lit && p.piped && model.dpuWrites == looks && model.unitReads == asked && spareMaps == 1);
    }
    unplug();
    assert(said("the display processor's second path is taken away") && !g->port[1].fed);
    allOff(true);
    //     Plugged in again: the unit is not asked a second time, the memory not mapped a second time, and the picture is there.
    {
        Port &p = g->port[1];
        const unsigned asked = model.unitReads;
        p.report = {1, SURFACE_TYPEC_NORMAL, SURFACE_TYPEC_DP4, 1, 'C', 1, 0, 0xff01};
        p.waiting = true;
        lines.clear();
        handle(1, true);
        assert(p.lit && p.piped && p.paired && memoryRight() && spareMaps == 1 && !said("the display's stream: entry") && model.unitReads > asked);      // only its faults are read again
    }
    unplug();
    allOff(true);
    //     The interface does not run with two pixels a tick: the small picture on one mixer stays, set up again, and the merge block
    //     is as it was found.
    begin();
    model.half = model.mute = true;
    model.lame[1] = true;
    handle(1, true);
    {
        const uint32_t *pixel = reinterpret_cast<const uint32_t *>(ram.data());
        assert(g->port[1].lit && g->port[1].piped && !g->port[1].paired && memoryRight() && whole() && said("two mixers: 0.000 frames") && !said("the least picture") &&
               said("the picture from memory stays: the small picture on one mixer, proven by the display's sums"));
        assert(regs[kPipe1] == (1440u << 16 | 2560) && regs[kPipe1 + 0x24] == 10240 && regs[kMixer2 + 4] == (1440u << 16 | 2560) && !regs[kMerge1 + 4] && !regs[kPath2 + 0xe4] && regs[kPath2 + 0x130] == 4);
        assert(pixel[100u * 2560 + 400] == 0xffffff00 && pixel[540u * 2560 + 1280] == 0xff808080 && pixel[540u * 2560 + 640] != 0xff808080 && regs[kIn4 + 0x60] == 0x10);
    }
    unplug();
    allOff(true);
    //     Neither runs: the pipe is let go, and the first part's colours and then its verdict follow (here: they do not run either).
    begin();
    model.half = model.mute = true;
    model.lame[0] = model.lame[1] = true;
    handle(1, true);
    assert(g->port[1].lit && !g->port[1].fed && !g->port[1].piped && said("no picture from memory ran") && said("ran in neither way: back to the controller's own") && said("way 2 stays: the controller's own picture"));
    unplug();
    allOff(true);
    //     The unit would not let the stream reach all of the memory (a gap in the second stage's table under it): no pipe is written,
    //     nothing reads, and the first part's picture of one colour is there.
    begin();
    model.half = model.mute = true;
    model.hole = true;
    handle(1, true);
    assert(g->port[1].lit && g->port[1].fed && !g->port[1].piped && !model.pipeWrites && !spareMaps && said("NOT all mapped one to one: no picture from memory") && said("the display processor's picture stays, one pixel a tick"));
    assert(said("the first at level 2 entry 8d8004c1") && said("no picture from memory: the unit or the memory does not allow it"));
    unplug();
    allOff(true);
    //     The first stage translates: the same. The stream passes untranslated, or there is no second stage: the picture comes
    //     without a table being walked.
    begin();
    model.half = model.mute = true;
    model.translated = true;
    handle(1, true);
    assert(g->port[1].fed && !g->port[1].piped && !model.pipeWrites && said("the stream is translated at the first stage, or stopped, or was not read: no picture from memory"));
    unplug();
    allOff(true);
    begin();
    model.half = model.mute = true;
    model.passes = model.hole = true;
    handle(1, true);
    assert(g->port[1].piped && g->port[1].paired && memoryRight() && said("the display's stream passes through as it is (entry 3, action 3010000)") && !said("second stage"));
    unplug();
    allOff(true);
    begin();
    model.half = model.mute = true;
    model.single = model.hole = true;
    handle(1, true);
    assert(g->port[1].piped && memoryRight() && said("no stage translates the display's stream: it reads memory at the addresses it is given") && !said("second stage,"));
    unplug();
    allOff(true);
    //     The memory does not hold what is written into it: no picture from memory.
    begin();
    model.half = model.mute = true;
    model.deadRam = true;
    handle(1, true);
    assert(g->port[1].fed && !g->port[1].piped && !model.pipeWrites && said("65 places tried, 65 did NOT hold") && said("the display processor's picture stays, one pixel a tick"));
    unplug();
    allOff(true);
    //     The pipe that would be taken is in another path's list: nothing of it is written. The firmware's path is not one pipe on one
    //     mixer (here: two pipes): nothing is copied from it.
    begin();
    model.half = model.mute = true;
    model.busyPipe = true;
    regs[kDpu + 0x16000 + 0x12c] = 0x20000;
    handle(1, true);
    assert(g->port[1].fed && !g->port[1].piped && !model.pipeWrites && said("used by other paths 2") && said("no picture from memory ran") && said("the display processor's picture stays, one pixel a tick"));
    unplug();
    allOff(true);
    begin();
    model.half = model.mute = true;
    model.busyPipe = true;
    regs[kDpu + 0x15000 + 0x12c] = regs[kDpu + 0x15000 + 0xfc] = 0x50000;
    handle(1, true);
    assert(g->port[1].fed && !g->port[1].piped && !model.pipeWrites && said("the firmware's path is not one unscaled pipe on one mixer, named there: no picture from memory this way") && said("the display processor's picture stays"));
    regs[kDpu + 0x15000 + 0x12c] = 0x10000;                        // as allOff() expects the firmware's path
    unplug();
    allOff(true);
    //     The unit records a fault while the pipe reads: that way does not count as running, whatever is on the screen.
    begin();
    model.half = model.mute = true;
    model.faulting = true;
    handle(1, true);
    assert(g->port[1].fed && !g->port[1].piped && said("unit faults 2") && said("no picture from memory ran") && said("the display processor's picture stays, one pixel a tick"));
    unplug();
    allOff(true);
    //     A fault the unit held before any pipe of this driver's read is not this picture's.
    begin();
    model.half = model.mute = true;
    model.oldFault = true;
    handle(1, true);
    assert(g->port[1].piped && g->port[1].paired && said("faults held before any pipe of ours reads: 80") && said("unit faults 0; the display's sums are the picture's") && !said("does NOT run"));
    unplug();
    allOff(true);
    //     The display gets red and blue the other way round (the memory's format is not the one the bars were written for): said, and
    //     it is still every pixel that arrives.
    begin();
    model.half = model.mute = true;
    model.turned = true;
    handle(1, true);
    assert(g->port[1].piped && g->port[1].paired && said(": equal with red and blue exchanged; count") && !said(": EQUAL;") && said("proven by the display's sums"));
    unplug();
    allOff(true);
    //     The processor's clock is too slow for the small picture's pipe (and for the preferred picture's two): the link holds, the
    //     interface keeps its pace, and the display's sums are not the picture's. The least picture the display names is tried,
    //     arrives whole, and stays, with three squares.
    begin();
    model.half = model.mute = true;
    model.slow = true;
    handle(1, true);
    {
        const uint32_t *pixel = reinterpret_cast<const uint32_t *>(ram.data());
        assert(g->port[1].piped && !g->port[1].paired && memoryRight() && said("the small picture on one mixer: 60.0") && said("the display's sums are NOT the picture's: does NOT run"));
        assert(!said("the preferred picture on two mixers") && said("the picture from memory stays: the least picture on one mixer, proven by the display's sums") && regs[kPipe1] == (1080u << 16 | 1920));
        assert(pixel[405u * 1920 + 320] == 0xff808080 && pixel[405u * 1920 + 960] == 0xff808080 && pixel[405u * 1920 + 1600] == 0xff808080 && regs[kMixer2 + 4] == (1080u << 16 | 1920));
    }
    unplug();
    allOff(true);

    // 15. Stage 5: the display is a second screen of macOS. The service is made at the start; a display that comes gets the preferred
    //     picture from memory at once (no small picture first), black from the start (four lanes at 5.4 Gbit/s are proven on
    //     the device: no bars and no wait for the display's sums, which the other ways of this stage have, the docks below); macOS
    //     is told, with nobody's lock held, and gets the picture, the display's name and size and its identity blocks as they are.
    //     A frame goes into the buffer that is not read, and the pipes are told of it: three writes, both pipes the same address
    //     inside the picture's memory (the model fails any other), the path's word naming the two pipes and nothing else.
    stageSwitch = 5;
    trySwitch = 0;
    client.built = 1;
    begin();
    model.half = model.mute = true;
    {
        const uint64_t from = now_ms;
        assert(said("the screen for macOS: its service is there, without a display yet (0)") && gWatcher == watcher && !client.came);
        handle(1, true);
        Port &p = g->port[1];
        const surface_dp_screen &is = client.is;
        assert(p.lit && p.fed && p.piped && p.paired && fromMemory() && memoryRight() && whole() && client.came == 1 && !client.went && now_ms - from < 2500 && spareMaps == 1 && !wrongMaps);
        assert(said("a screen for macOS: 3840 x 2160 on two mixers, 2 buffer(s) of 33177600 bytes") && !said(": EQUAL; count") && said("the display's sums are not waited for: runs"));
        for (size_t k = 0; k < 2u * 33177600u; k += 4093) assert(!ram[k]);        // both buffers: nothing of an earlier start, no bars
        assert(said("macOS is told of the display (2 of its 2 identity blocks)") && !said("a picture from memory: the small picture") && !said("does NOT") && !dpcd[0x270]);
        assert(is.picture.width == 3840 && is.picture.height == 2160 && is.picture.h_blank == 80 && is.picture.pixel_khz == 529190 && is.stride == 15360 && is.buffers == 2);
        assert(is.picture.refresh_mhz > 59900 && is.picture.refresh_mhz < 60100 && !strcmp(is.maker, "APP") && is.width_cm == 60 && is.height_cm == 34 && is.edid_bytes == 256 && !memcmp(is.edid, edid, 256));
        uint8_t *back = static_cast<uint8_t *>(surface_dp_screen_buffer(1));
        assert(back == ram.data() + 33177600 && !surface_dp_screen_buffer(2) && !surface_dp_screen_show(2) && surface_dp_screen_taken() == 1);
        memset(back, 0x80, 33177600);
        const unsigned writes = model.dpuWrites, unit = model.unitReads;
        const uint32_t frames = surface_dp_screen_frames();
        assert(surface_dp_screen_show(1) == 1 && model.dpuWrites == writes + 3 && regs[kPipe1 + 0x14] == 0x8d900000 + 33177600 && regs[kPipe2 + 0x14] == regs[kPipe1 + 0x14] && regs[kPath2 + 0x18] == 6);
        assert(surface_dp_screen_taken() == 1 && memoryRight() && fromMemory() && !gScreenLock->held && g->screen.told == 1 && !g->screen.faults);
        IOSleep(40);
        assert(surface_dp_screen_frames() > frames && surface_dp_screen_show(0) == 1 && regs[kPipe1 + 0x14] == 0x8d900000 && regs[kPipe2 + 0x14] == 0x8d900000 && memoryRight());
        lines.clear();
        screenLook();
        assert(said("screen, look 1: macOS's frames taken 5000, refused 6000 (last reason 7000), ended 9000; buffers shown 8000, not taken in time 12000; frame clocks 10000"));
        assert(said("last copy 13000 us, longest 14000; waits for the GPU 15000; interface frame ") && said(", to take 0, ran dry 0, unit faults 0, failed 0") && model.unitReads > unit);
        assert(said("screen, look 1: format 3e80, 23000 plane(s), 22000 bytes a line, tone 8, 1312 helper(s); the middle pixel 00004268 00004650 is shown as 00004a38; slices by the frame's thread 20000"));
        // A report that changes nothing: the screen is left as it is, macOS is told nothing.
        const unsigned looks = model.dpuWrites;
        p.waiting = true;
        handle(1, true);
        assert(p.lit && model.dpuWrites == looks && client.came == 1 && !client.went && g->screen.up);
        // macOS switches its screen off: the picture and the link go down, and macOS is told nothing of its display. A buffer can
        // still be named; nothing is written to the display processor for it and nothing is waited for.
        surface_dp_screen_power(0);
        screenPower(1);
        assert(g->screen.up && g->screen.dark && !p.lit && dpcd[0x600] == 2 && !regs[kIn4] && client.came == 1 && !client.went && said("macOS switches its screen off: the picture and the link are down"));
        const unsigned dark = model.dpuWrites;
        const uint32_t tick = surface_dp_screen_frames();
        assert(surface_dp_screen_show(1) == 1 && model.dpuWrites == dark && surface_dp_screen_taken() == 1 && surface_dp_screen_frames() != tick && surface_dp_screen_buffer(1) == back);
        screenPower(1);                                                // nothing new was asked: nothing is done
        assert(model.dpuWrites == dark && g->screen.dark);
        // The sleeping display takes its "there" signal away, the plug still in: it stays macOS's display, and nothing is taken down.
        p.report = {1, SURFACE_TYPEC_REVERSED, SURFACE_TYPEC_DP4, 1, 'C', 0, 0, 0xff01};
        p.waiting = true;
        handle(1, true);
        assert(g->screen.up && g->screen.dark && p.asked && !client.went && said("it stays macOS's display"));
        // On again: lit from the buffer named last, with the lanes as they were, and macOS still has its display.
        surface_dp_screen_power(1);
        screenPower(1);
        assert(!g->screen.dark && p.lit && dpcd[0x600] == 1 && regs[kIn4] == 1 && regs[kPipe1 + 0x14] == 0x8d900000 + 33177600 && regs[kPipe2 + 0x14] == regs[kPipe1 + 0x14] && memoryRight() && fromMemory() && whole());
        assert(client.came == 1 && !client.went && g->screen.up && said("macOS switches its screen on: lit again from buffer 1") && surface_dp_screen_show(0) == 1 && regs[kPipe1 + 0x14] == 0x8d900000);
        // The same by the built-in panel's darkness, which is how the machine says it: after three looks, and back at the first without it.
        for (gDarkLooks = 0; gDarkLooks < 2; ++gDarkLooks) { screenPower(1); assert(!g->screen.dark && p.lit); }
        gDarkLooks = 3;
        screenPower(1);
        assert(g->screen.up && g->screen.dark && !p.lit && !regs[kIn4] && !client.went && surface_dp_screen_show(1) == 1 && surface_dp_screen_taken() == 1);
        gDarkLooks = 0;
        screenPower(1);
        assert(!g->screen.dark && p.lit && whole() && !client.went && regs[kPipe1 + 0x14] == 0x8d900000 + 33177600 && surface_dp_screen_show(0) == 1);
        // The display goes: macOS is told first, while the picture still runs (the watcher looks), and then can ask nothing more.
        lines.clear();
        unplug();
        assert(client.went == 1 && client.ranAtGoing && !client.gotAtGoing && !g->screen.up && !surface_dp_screen_buffer(0) && !surface_dp_screen_show(0) && surface_dp_screen_taken() == 1);
        assert(said("macOS is told that its screen's display is going (buffers it asked for 6, accesses failed 0)") &&
               lines.find("its screen's display is going") < lines.find("the display processor's second path is taken away"));
    }
    allOff(true);
    //     A screen switched off whose display does not light again (the PLL does not lock): it is gone for macOS, and the port is
    //     as after a pulled cable. And a cable pulled while the screen is off: macOS is told then.
    begin();
    model.half = model.mute = true;
    handle(1, true);
    surface_dp_screen_power(0);
    screenPower(1);
    model.deadPll = true;
    surface_dp_screen_power(1);
    screenPower(1);
    assert(client.came == 1 && client.went == 1 && !g->screen.up && !g->screen.dark && !g->port[1].asked && !g->port[1].lit && said("does NOT light again: it is gone for macOS"));
    model.deadPll = false;
    //     Nobody pulled the cable: it is looked at again from the start and is macOS's screen again.
    assert(g->port[1].again && gRelit == 1);
    handle(1, false);
    assert(client.came == 2 && g->screen.up && g->port[1].lit && !g->port[1].again && whole());
    surface_dp_screen_power(0);
    screenPower(1);
    surface_dp_screen_power(1);
    screenPower(1);
    assert(g->port[1].lit && !gRelit);
    unplug();
    allOff(true);
    begin();
    model.half = model.mute = true;
    handle(1, true);
    surface_dp_screen_power(0);
    screenPower(1);
    assert(g->screen.up && g->screen.dark && !client.went);
    unplug();
    assert(client.went == 1 && !client.ranAtGoing && !client.gotAtGoing && !g->screen.up && !g->screen.dark);
    allOff(true);
    //     Docks as macOS's screen. Two lanes at 5.4: 2560 x 1440 on one mixer. With a longer list that names 8.1: 3840 x 2160 at that
    //     rate, where the PHY's output is measured by the interface's frames and the picture set up once more. A link that does not
    //     hold 8.1 falls to the plain rate and its picture. Each goes through a sleep and a pull as any other.
    for (unsigned dock = 0; dock < 3; ++dock) {
        begin(SURFACE_TYPEC_USB3_DP2);
        model.half = model.mute = true;
        if (dock) { model.faster = 0x1e; dpcd[14] |= 0x80; }
        if (dock == 2) model.fastest = 540;
        handle(1, true);
        Port &p = g->port[1];
        const bool fast = dock == 1;
        assert(client.came == 1 && g->screen.up && p.lit && p.width == 2 && p.rate == (fast ? 810u : 540u) && client.is.picture.width == (fast ? 3840 : 2560) && client.is.picture.height == (fast ? 2160 : 1440));
        assert(whole() && fromMemory() && g->screen.pair == fast && p.sourceKhz == 675000);
        if (fast) assert(said("tried first: 3840 x 2160") && said("measured: at 8.10 Gbit/s the PHY's output for the pixel clock is 675000 kHz, 1/2 of Linux's number"));
        assert(said(": EQUAL; count") && said("the display's sums are the picture's: runs"));
        if (dock == 2) assert(said("tried first: 3840 x 2160") && said("2560 x 1440 at 59.950 Hz is the best picture they carry"));
        surface_dp_screen_power(0);
        screenPower(1);
        surface_dp_screen_power(1);
        screenPower(1);
        assert(p.lit && whole() && !client.went && p.width == 2);
        unplug();
        assert(client.went == 1);
        allOff(true);
    }
    //     A display with four identity blocks, as the owner's: macOS gets the two that were read, as a display of two.
    begin();
    model.half = model.mute = true;
    edid[126] = 3;
    sum(edid);
    handle(1, true);
    {
        const surface_dp_screen &is = client.is;
        uint8_t all = 0;
        for (unsigned k = 0; k < 128; ++k) all = uint8_t(all + is.edid[k]);
        assert(client.came == 1 && said("macOS is told of the display (2 of its 4 identity blocks)") && is.edid_bytes == 256 && is.edid[126] == 1 && !all && edid[126] == 3);
        assert(!memcmp(is.edid, edid, 126) && !memcmp(is.edid + 128, edid + 128, 128));
    }
    unplug();
    allOff(true);
    //     A setting for the test picture (surface-dptry): no screen, that setting's picture.
    trySwitch = 8;
    begin();
    model.half = model.mute = true;
    handle(1, true);
    assert(!client.came && !g->screen.up && g->port[1].fed && !g->port[1].piped && said("the display processor's picture stays"));
    unplug();
    allOff(true);
    //     The picture from memory does not run (the unit reports a fault while the pipe reads): macOS is told of no display, and
    //     what stage 4 does follows.
    trySwitch = 0;
    begin();
    model.half = model.mute = model.faulting = true;
    handle(1, true);
    assert(!client.came && !client.went && !g->screen.up && said("the screen's picture:") && said("unit faults 2") && said(": does NOT run") && g->port[1].fed && !g->port[1].piped &&
           said("no picture from memory ran") && said("the display processor's picture stays, one pixel a tick"));
    unplug();
    allOff(true);
    //     A build without the class: stage 5 is stage 4.
    client.built = 0;
    begin();
    model.half = model.mute = true;
    handle(1, true);
    assert(!client.came && !gWatcher && said("the picture from memory stays: the preferred picture on two mixers, proven by the display's sums") && g->port[1].piped);
    unplug();
    allOff(true);
    stageSwitch = 3;
    trySwitch = 9;
    begin();

    // 11. The disk's port is never touched: a display on port 0 is reported and left.
    {
        Port &p = g->port[0];
        p.report = {0, SURFACE_TYPEC_NORMAL, SURFACE_TYPEC_DP4, 1, 'C', 1, 0, 0xff01};
        p.reported = p.waiting = true;
        handle(0, true);
        assert(!p.asked && said("it carries the system disk") && !phy.takes);
    }
    puts("PASS: external display stages 3 to 5 against a model: the PHY's pixel clock, five ways, the display processor's second path, slower links, a picture from memory, a screen for macOS, a dead PLL, take-down, what is never touched");
    return 0;
}
