// SPDX-License-Identifier: BSD-2-Clause-Patent
// The external display as a second screen of macOS (Surface Pro 12-inch 2nd Edition), 2027-01-01, switch dp, stage 5.
//
// A second service of the system's own display family (IOMobileFramebufferLegacy) that is not the main display: macOS finds it beside
// the panel's, is told when a display is plugged in and what it is (its identity block, its one picture), and sends its frames here.
// SurfaceDp.cpp owns the hardware (the link, the display processor's second path, the picture's memory); this file is only the screen.
//
// Derived from UniXNU-sheng (github.com/UniXNU/UniXNU-sheng, commit 70a7880, BSD-2-Clause-Patent): package/ShengExternalDisplay.cpp,
// the class, and package/LegacyDisplayProbe.cpp (sheng_ext_display_attach), how it is attached. That file's own header says its
// architecture is adapted from breezeczz/UniXNU-caihong (PadExternalDisplay); that project was not opened for this one. The owner
// agreed to this use on 2027-01-01. What is different here:
//   - The display processor of this machine reads memory by its physical address (no unit translates for it, SurfaceDp.cpp's part 2)
//     and only below 4 GiB, so no frame of macOS's can be shown where it lies. Every frame is copied into one of two buffers in the
//     64 MiB SurfaceDp.cpp has for it, and the display processor is told to read that one from its next frame on.
//   - No interrupt of the display hardware is switched on. macOS's frame clock for this screen is a timer at the picture's rate; when
//     a buffer has been taken is asked of the display processor (its flush word and the interface's count of frames).
//   - One picture: the one SurfaceDp.cpp has running. Another would need the link set up again.
// Compiled and bound to the family in the system's own collection by scripts/build-yoga-display.py, as NativeLegacyDisplay is.
#include <stdint.h>
#include "surface_dp_screen.h"
#if SURFACE_SCREEN_NONE                                     // the class did not build (scripts/build-yoga-display.py): no screen for macOS
int surface_screen_attach(void) { return 1; }
void surface_screen_stats(uint32_t out[24]) { for (unsigned i = 0; i < 24; ++i) out[i] = 0; }
#else
#include "NativeLegacyRequest.h"
#include "OriginalLegacyFramebufferABI.h"
#include "NativeHalfCodes.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSet.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>
#include <mach/vm_param.h>
#include <string.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
void surface_external_display_static_init(void) __asm__("__GLOBAL__sub_I_SurfaceExternalDisplay.cpp");
void flush_dcache64(addr64_t addr, unsigned count, int phys);
uint64_t mach_continuous_time(void);

// The family's own functions, bound by scripts/build-yoga-display.py (original-bindings.o, LegacyDisplaySupport27.o).
IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
uint64_t native_legacy_surface_width(OSObject *);
uint64_t native_legacy_surface_height(OSObject *);
uint64_t native_legacy_surface_stride(OSObject *);
uint64_t native_legacy_surface_allocation(OSObject *);
uint32_t native_legacy_surface_format(OSObject *);
uint32_t native_legacy_surface_planes(OSObject *);
void native_legacy_vsync_notify(void *display, uint64_t timestamp, uint64_t continuousTime, uint64_t interval);
bool native_legacy_set_refresh_properties(void *display);
void native_legacy_swap_info_dispatch(void *display, void *blob);
IOReturn native_legacy_relbufinfo_notify_dispatch(void *display, uint32_t swapID, uint64_t time1, uint64_t time2);
void native_legacy_hotplug_notify(void *display, uint64_t state);
OSObject *native_legacy_ioav_timing(const void *data, uint32_t standardType, uint32_t timingStandard);
void native_legacy_ioav_timing_colors(OSObject *timing, OSArray *colors);
OSObject *native_legacy_ioav_color(uint32_t standardType, uint32_t depth, uint32_t encoding, uint32_t range, uint32_t eotf, uint32_t colorimetry, bool, const OSDictionary *,
                                   const OSDictionary *, const OSDictionary *, const OSSet *);

// This port's GPU driver (YogaAdrenoRuntime.cpp) and display probe (YogaDisplay.cpp): what the GPU has been given and has finished,
// and whether a frame is to wait for it (the panel's class asks the same).
bool native_adreno_fences(uint32_t *submitted, uint32_t *retired);
bool surface_display_waits(void);
extern int surface_screen_tone;                            // surface_optim_ctl.c: kern.surface_screen_tone
extern int surface_screen_crew;                            // and kern.surface_screen_crew
extern int surface_screen_sizes;                           // and kern.surface_screen_sizes
}

#include "surface_screen_copy.h"

IOReturn surfaceScreenSendAsyncResult(io_user_reference_t *reference, IOReturn result, io_user_reference_t *args, UInt32 count, IOOptionBits options)
    __asm("__ZN12IOUserClient28sendAsyncResult64WithOptionsEPyiS0_jj");

namespace {

constexpr unsigned kIOAVElementID = 16;
constexpr unsigned kIOAVElementScore = 24;
constexpr uint64_t kExtColorID = 200;
constexpr uint64_t kExtTimingBase = 2000;

// [0] a display is there [1] width [2] height [3] Hz [4] timing id [5] frames taken [6] frames refused [7] the last reason [8] buffers
// shown [9] frames ended [10] frame clocks told [11] plug changes [12] buffers not taken in 100 ms [13] the last copy in microseconds
// [14] the longest [15] waits for the GPU [16] the frames' format [17] [18] the middle pixel as macOS gave it (a half-float pixel's
// red and green, then blue and alpha) [19] as it was put into the buffer [20] was: of the last copy, the microseconds spent on throwing
// the cache's copy away: since the helpers, the slices of all frames that the thread with the frame did itself [21]
// kern.surface_screen_tone as used, and in the next four bits the helpers that could take part [22] the frame's bytes a line [23] its planes
volatile uint32_t gStats[24];
uint8_t *volatile gHalfLut[3] = {};
// The helpers that put a frame into its buffer with the thread that has it (surface_screen_copy.h). Started once, with the screen.
constexpr unsigned kHelpers = 3;
surfaceScreenCopy::Crew gCrew;

void crewThread(void *who, wait_result_t)
{
    surfaceScreenCopy::help(gCrew, static_cast<unsigned>(reinterpret_cast<uintptr_t>(who)));       // does not come back
    thread_terminate(current_thread());
}

// An 8-bit code of the sRGB curve as the linear light it stands for, again in 8 bits (kern.surface_screen_tone=2).
const uint8_t kDecode[256] = {
      0,   0,   0,   0,   0,   0,   0,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   2,   2,   2,   2,   2,   2,   2,   2,   3,   3,   3,   3,   3,   3,
      4,   4,   4,   4,   4,   5,   5,   5,   5,   6,   6,   6,   6,   7,   7,   7,   8,   8,   8,   8,   9,   9,   9,  10,  10,  10,  11,  11,  12,  12,  12,  13,
     13,  13,  14,  14,  15,  15,  16,  16,  17,  17,  17,  18,  18,  19,  19,  20,  20,  21,  22,  22,  23,  23,  24,  24,  25,  25,  26,  27,  27,  28,  29,  29,
     30,  30,  31,  32,  32,  33,  34,  35,  35,  36,  37,  37,  38,  39,  40,  41,  41,  42,  43,  44,  45,  45,  46,  47,  48,  49,  50,  51,  51,  52,  53,  54,
     55,  56,  57,  58,  59,  60,  61,  62,  63,  64,  65,  66,  67,  68,  69,  70,  71,  72,  73,  74,  76,  77,  78,  79,  80,  81,  82,  84,  85,  86,  87,  88,
     90,  91,  92,  93,  95,  96,  97,  99, 100, 101, 103, 104, 105, 107, 108, 109, 111, 112, 114, 115, 116, 118, 119, 121, 122, 124, 125, 127, 128, 130, 131, 133,
    134, 136, 138, 139, 141, 142, 144, 146, 147, 149, 151, 152, 154, 156, 157, 159, 161, 163, 164, 166, 168, 170, 171, 173, 175, 177, 179, 181, 183, 184, 186, 188,
    190, 192, 194, 196, 198, 200, 202, 204, 206, 208, 210, 212, 214, 216, 218, 220, 222, 224, 226, 229, 231, 233, 235, 237, 239, 242, 244, 246, 248, 250, 253, 255,
};

inline void tally(unsigned which) { __atomic_fetch_add(&gStats[which], 1u, __ATOMIC_RELAXED); }

inline bool extIsBgra(uint32_t fmt, uint32_t planes)
{
    return (fmt == 0x42475241u && planes == 0u) || (fmt == 0x26424741u && planes <= 1u);
}

// A frame of the background colour alone: bit 31 updated and disabled, no layer in use, no bit that is not known.
inline int extBackgroundOnlyState(uint32_t updated, uint32_t disabled, uint32_t background)
{
    const uint32_t known = 0x8000000fU;
    if (((updated | disabled) & ~known) || (updated & ~disabled)) return 0;
    return (updated & 0x80000000U) != 0U && (disabled & 0x80000000U) != 0U && background != 0U;
}

inline bool extIsHalf(uint32_t fmt, uint32_t planes)
{
    return fmt == 0x52476841u && planes == 0u;
}

// The 8-bit code of every positive half-float. tone 0: the value is linear light and gets the sRGB curve (what the panel's class
// does with the built-in screen's frames); 1: the value is encoded already; 2: as 1, shown as the linear light the code stands for.
// 1 is what this screen's frames are (the owner on the Studio Display, 2027-01-01, macOS's colour profile "Studio Display": 0 too
// pale, 1 right, 2 wrong), and what kern.surface_screen_tone starts with.
uint8_t *extHalfTable(unsigned tone)
{
    if (tone > 2) tone = 0;
    uint8_t *tbl = __atomic_load_n(&gHalfLut[tone], __ATOMIC_ACQUIRE);
    if (tbl) return tbl;
    uint8_t *made = static_cast<uint8_t *>(IOMallocData(32768));
    if (!made) return nullptr;
    const uint16_t *thresholds = tone ? native_half::kEncoded : native_half::kLinear;
    unsigned code = 0;
    for (unsigned bits = 0; bits < 32768u; ++bits) {
        while (code < 255u && bits >= thresholds[code]) ++code;
        const uint8_t as = (bits >= 0x7c00u) ? (bits == 0x7c00u ? 255u : 0u) : static_cast<uint8_t>(code);
        made[bits] = tone == 2 ? kDecode[as] : as;
    }
    uint8_t *expected = nullptr;
    if (!__atomic_compare_exchange_n(&gHalfLut[tone], &expected, made, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        IOFreeData(made, 32768);
        return expected;
    }
    return made;
}

__attribute__((noreturn, noinline, used))
void surfaceScreenBackendGuard(unsigned slot, void *object, void *caller)
{
    panic("SurfaceExternalDisplay: a method of the display family that is not written: slot=%u obj=%p caller=%p there=%u picture=%ux%u@%u", slot, object, caller, gStats[0], gStats[1],
          gStats[2], gStats[3]);
}

}  // namespace

class SurfaceExternalDisplay : public IOMobileFramebufferLegacy {
    OSDeclareDefaultStructors(SurfaceExternalDisplay)

    struct SwapInfo {
        uint32_t swapID;
        uint32_t pad;
        uint64_t words[5];
    };
    static_assert(sizeof(SwapInfo) == 48, "IOMobileFramebufferLegacy::SwapInfoBlob");

    bool logicalPM;
    bool connected;                     // a display is there and macOS has been told
    bool awake;                         // macOS has this screen switched on
    bool transferred;
    bool kicking;
    bool rekick;
    bool displayChildAttached;
    IOPMPowerState pmStates[2];

    surface_dp_screen screen;           // the display and its picture, as SurfaceDp.cpp gave them when it came
    uint32_t activeTimingID;
    uint32_t activeWidth;               // what macOS is told and draws at: the picture's size, or the chosen one of `modes`
    uint32_t activeHeight;
    // kern.surface_screen_sizes (2027-01-01; 4608 x 2592 ran on build 41acc4f): the sizes macOS may choose between, the first the one it
    // starts with. More than one: macOS draws at the chosen size and the copy fits the frame onto the display's picture
    // (surface_screen_copy.h). The largest comes first, because on the built-in screen a size above the start's could not be
    // switched to (SurfaceScale.h). One: the picture's own, as before.
    uint32_t modes[4][2];
    unsigned modeCount, modeNow;
    uint32_t *fitWork, *fitColumn;      // the copy's working lines for every thread, and the columns' places for fitFrom -> fitTo
    uint32_t fitFrom, fitTo;
    uint32_t drawn[8];                  // what the last frame's request said, for the log when it changes
    uint32_t vsyncHz;
    uint64_t vsyncInterval;
    uint64_t nextVsync;
    uint64_t lastVsyncSent;
    uint32_t colorRemapMode;
    unsigned shown;                     // the buffer the display processor reads
    int pendingBuffer;                  // the one it has been told to read and has not taken yet, or -1

    IOTimerEventSource *vsyncTimer;
    IOTimerEventSource *fenceTimer;
    IOTimerEventSource *latchTimer;

    static constexpr unsigned kValidatedCap = 16;
    const OriginalLegacySwapRequest *volatile validated[kValidatedCap];
    const OriginalLegacySwapRequest *fenceFor;
    uint32_t fenceTarget;
    uint64_t fenceSince;
    bool fenceCaptured;

    uint32_t lastFormat;                // of the last frame copied, for the log

    const OriginalLegacySwapRequest *latchRequest;
    uint64_t latchStart;
    uint32_t latchFrameCount;

    static constexpr unsigned kSwapInfoRing = 6;
    SwapInfo swapInfo[kSwapInfoRing];
    unsigned swapInfoRead;
    unsigned swapInfoWrite;

    IOService *childDisplay;

    static bool putNumber(OSDictionary *d, const char *key, uint64_t value, unsigned bits = 32)
    {
        OSNumber *n = OSNumber::withNumber(value, bits);
        const bool ok = n && d->setObject(key, n);
        OSSafeReleaseNULL(n);
        return ok;
    }
    static bool putString(OSDictionary *d, const char *key, const char *value)
    {
        OSString *s = OSString::withCString(value);
        const bool ok = s && d->setObject(key, s);
        OSSafeReleaseNULL(s);
        return ok;
    }
    static OSDictionary *makePoint(uint32_t x, uint32_t y)
    {
        OSDictionary *d = OSDictionary::withCapacity(3);
        if (d && (!putNumber(d, "X", x) || !putNumber(d, "Y", y))) OSSafeReleaseNULL(d);
        return d;
    }
    static bool putPoint(OSDictionary *d, const char *key, uint32_t x, uint32_t y)
    {
        OSDictionary *v = makePoint(x, y);
        const bool ok = v && d->setObject(key, v);
        OSSafeReleaseNULL(v);
        return ok;
    }

    // The screen's own name for macOS: made from the machine's chip number and a word, the same at every start; the number itself
    // is not in it.
    static void makeExternalUuid(uint8_t uuid[16])
    {
        uint64_t seed = 0;
        if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
            OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
            if (id && id->getLength() >= sizeof(seed)) memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
            chosen->release();
        }
        static const char label[] = "surface-external-dp-0";
        uint64_t h = 0xcbf29ce484222325ull;
        for (unsigned i = 0; i < 8u; ++i) h = (h ^ ((seed >> (8u * i)) & 0xffu)) * 0x100000001b3ull;
        for (unsigned half = 0; half < 2u; ++half) {
            for (const char *c = label; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 0x100000001b3ull;
            h = (h ^ half) * 0x100000001b3ull;
            for (unsigned i = 0; i < 8u; ++i) uuid[half * 8u + i] = static_cast<uint8_t>(h >> (8u * i));
        }
        uuid[6] = static_cast<uint8_t>((uuid[6] & 0x0fu) | 0x50u);
        uuid[8] = static_cast<uint8_t>((uuid[8] & 0x3fu) | 0x80u);
    }

    bool isValidated(const OriginalLegacySwapRequest *request) const
    {
        if (!request) return false;
        for (unsigned i = 0; i < kValidatedCap; ++i) {
            if (__atomic_load_n(&validated[i], __ATOMIC_ACQUIRE) == request) return true;
        }
        return false;
    }
    void addValidated(const OriginalLegacySwapRequest *request)
    {
        if (!request || isValidated(request)) return;
        for (unsigned i = 0; i < kValidatedCap; ++i) {
            const OriginalLegacySwapRequest *expected = nullptr;
            if (__atomic_compare_exchange_n(&validated[i], &expected, request, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return;
        }
        __atomic_store_n(&validated[0], request, __ATOMIC_RELEASE);
    }
    void removeValidated(const OriginalLegacySwapRequest *request)
    {
        if (!request) return;
        for (unsigned i = 0; i < kValidatedCap; ++i) {
            const OriginalLegacySwapRequest *expected = request;
            (void)__atomic_compare_exchange_n(&validated[i], &expected, nullptr, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        }
    }
    void clearValidated()
    {
        for (unsigned i = 0; i < kValidatedCap; ++i) __atomic_store_n(&validated[i], nullptr, __ATOMIC_RELEASE);
    }

    bool vsyncWanted() const
    {
        const void *head = nullptr;
        memcpy(&head, reinterpret_cast<const unsigned char *>(this) + kLegacyVsyncClients, sizeof(head));
        return head != nullptr;
    }

    uint64_t bufferBytes() const { return static_cast<uint64_t>(screen.stride) * screen.picture.height; }

    // The sizes on offer for a picture. With the switch: four thirds and six fifths of the picture's, where those are whole and even
    // numbers within what the copy can fit (for 3840 x 2160: 5120 x 2880 and 4608 x 2592, which macOS shows as 2560 x 1440 and
    // 2304 x 1296 points at two pixels a point; the picture's own is 1920 x 1080 points), the largest first.
    void chooseModes()
    {
        const uint32_t w = screen.picture.width, h = screen.picture.height;
        modeCount = 0;
        modeNow = 0;
        auto offer = [&](uint32_t mw, uint32_t mh) {
            if (modeCount < 4u) { modes[modeCount][0] = mw; modes[modeCount][1] = mh; ++modeCount; }
        };
        // Nothing said: on offer in the start under test, not in an entry of the menu (surface-entry=) until the largest has run too.
        char entry[16];
        const bool larger = surface_screen_sizes < 0 ? !PE_parse_boot_argn("surface-entry", entry, sizeof(entry)) : surface_screen_sizes == 1;
        if (larger && w >= 1920u && h >= 1080u) {
            static const uint32_t scale[][2] = {{4, 3}, {6, 5}};
            for (const auto &k : scale) {
                const uint32_t mw = w / k[1] * k[0], mh = h / k[1] * k[0];
                if (w % k[1] || h % k[1] || (mw & 1u) || (mh & 1u) || mw > surfaceScale::kMost || mh > surfaceScale::kMost) continue;
                offer(mw, mh);
            }
            if (modeCount && !fitWork) {
                fitWork = static_cast<uint32_t *>(IOMallocZero(sizeof(uint32_t) * surfaceScreenCopy::kWorkWords * (kHelpers + 1u)));
                fitColumn = static_cast<uint32_t *>(IOMallocZero(sizeof(uint32_t) * surfaceScale::kMost));
                fitFrom = fitTo = 0;
            }
            if (!fitWork || !fitColumn) modeCount = 0;      // no working lines: the one size
        }
        offer(w, h);
    }

    // The part of its surface a frame's request names, from the surface's corner: the first of the request's two rectangles that is
    // one (the source comes first, by the order of the family's own call).
    bool drawnPart(const unsigned char *bytes, OSObject *surface, uint32_t *w, uint32_t *h) const
    {
        const uint64_t surfaceWidth = native_legacy_surface_width(surface), surfaceHeight = native_legacy_surface_height(surface);
        const unsigned rectOffsets[2] = {kRequestRect0, kRequestRect1};
        for (unsigned off : rectOffsets) {
            uint32_t r[4] = {};
            memcpy(r, bytes + off, sizeof(r));
            if (!r[0] && !r[1] && r[2] && r[3] && r[2] <= surfaceScale::kMost && r[3] <= surfaceScale::kMost && r[2] <= surfaceWidth && r[3] <= surfaceHeight) {
                *w = r[2];
                *h = r[3];
                return true;
            }
        }
        return false;
    }
    // The buffer a frame is put into: the one not being read, when there are two.
    unsigned back() const { return screen.buffers > 1u ? shown ^ 1u : shown; }

    // What macOS reads of a display: its one picture as a timing element, one colour, and the display's own identity.
    bool publishEdidProperties()
    {
        const surface_dp_picture &m = screen.picture;
        chooseModes();
        activeTimingID = static_cast<uint32_t>(kExtTimingBase);
        activeWidth = modes[0][0];
        activeHeight = modes[0][1];
        vsyncHz = (m.refresh_mhz + 500u) / 1000u;
        if (!vsyncHz) vsyncHz = 60u;
        nanoseconds_to_absolutetime(m.refresh_mhz ? 1000000000000ull / m.refresh_mhz : 1000000000ull / vsyncHz, &vsyncInterval);

        char mfg[4] = {};
        char name[16] = {};
        memcpy(mfg, screen.maker, 3);
        memcpy(name, screen.name, sizeof(screen.name) < sizeof(name) - 1 ? sizeof(screen.name) : sizeof(name) - 1);
        if (!mfg[0]) { mfg[0] = 'D'; mfg[1] = 'P'; mfg[2] = 'X'; }
        if (!name[0]) strlcpy(name, "External DP", sizeof(name));

        // Colour 1 (8 bits, sRGB) and not 16 (the display's own): with 16, macOS 27.3 takes a screen that is not the main one for one
        // with extended colours and draws into two-plane 10-bit surfaces, which the Metal layer here does not map (the finding of
        // UniXNU-sheng's class, kept).
        OSObject *color = native_legacy_ioav_color(2, 8, 0, 0, 0, 1, false, nullptr, nullptr, nullptr, nullptr);
        OSArray *colors = OSArray::withCapacity(1);
        OSArray *timingColors = OSArray::withCapacity(1);
        OSArray *timings = OSArray::withCapacity(1);
        OSDictionary *attributes = OSDictionary::withCapacity(16);
        OSDictionary *product = OSDictionary::withCapacity(8);
        OSDictionary *chromaticity = OSDictionary::withCapacity(3);
        OSDictionary *white = makePoint(20493, 21561);
        OSDictionary *transport = OSDictionary::withCapacity(2);
        OSDictionary *source = OSDictionary::withCapacity(6);
        OSDictionary *scaling = OSDictionary::withCapacity(2);

        bool done = false;
        do {
            if (!color || !colors || !timingColors || !timings || !attributes || !product || !chromaticity || !white || !transport || !source || !scaling) break;

            auto setElemId = [](OSObject *elem, uint64_t id, uint32_t score) {
                uint8_t *base = reinterpret_cast<uint8_t *>(elem);
                memcpy(base + kIOAVElementID, &id, 8);
                memcpy(base + kIOAVElementScore, &score, 4);
            };
            setElemId(color, kExtColorID, static_cast<uint32_t>(kExtColorID));
            if (!colors->setObject(color) || !timingColors->setObject(color)) break;

            // A timing element for each size on offer: the display's own blanking around it, the pixel clock that goes with that
            // (for the picture's own size, the display's own clock). The first is the one macOS starts with.
            const uint32_t hBp = m.h_blank > m.h_front + m.h_sync ? static_cast<uint32_t>(m.h_blank - m.h_front - m.h_sync) : 16u;
            const uint32_t vBp = m.v_blank > m.v_front + m.v_sync ? static_cast<uint32_t>(m.v_blank - m.v_front - m.v_sync) : 4u;
            bool listed = true;
            for (unsigned i = 0; i < modeCount && listed; ++i) {
                uint8_t td[80] = {};
                auto putW = [&](unsigned off, uint32_t val) { memcpy(td + off, &val, 4); };
                const uint32_t w = modes[i][0], h = modes[i][1], across = w + m.h_blank, down = h + m.v_blank;
                putW(4, across);
                putW(8, w);
                putW(12, m.h_sync);
                putW(16, hBp);
                putW(20, m.h_front);
                putW(28, m.h_positive ? 1u : 0u);
                putW(36, down);
                putW(40, h);
                putW(44, m.v_sync);
                putW(48, vBp);
                putW(52, m.v_front);
                putW(56, vsyncHz << 16);
                putW(68, w == m.width && h == m.height ? m.pixel_khz * 1000u : static_cast<uint32_t>(static_cast<uint64_t>(across) * down * vsyncHz));
                OSObject *te = native_legacy_ioav_timing(td, 2, 4);
                if (!te) {
                    listed = false;
                    break;
                }
                setElemId(te, kExtTimingBase + i, i ? 100000u - i : 200000u);
                native_legacy_ioav_timing_colors(te, timingColors);
                listed = timings->setObject(te);
                te->release();
            }
            if (!listed) break;

            if (!putString(product, "ManufacturerID", mfg) || !putNumber(product, "ProductID", screen.product) || !putNumber(product, "SerialNumber", 0) ||
                !putString(product, "ProductName", name)) break;
            if (!putPoint(chromaticity, "Red", 41943, 21627) || !putPoint(chromaticity, "Green", 19661, 39322) || !putPoint(chromaticity, "Blue", 9830, 3932) ||
                !putNumber(white, "Gamma", 144179)) break;
            if (!attributes->setObject("SupportsPQEOTF", kOSBooleanFalse) || !attributes->setObject("ProductAttributes", product) ||
                !attributes->setObject("Chromaticity", chromaticity) || !attributes->setObject("DefaultColorSpaceIsSRGB", kOSBooleanTrue) ||
                !attributes->setObject("DefaultWhitePoint", white) || !attributes->setObject("SupportsStandby", kOSBooleanTrue) ||
                !putNumber(attributes, "ContinuousFrequencySupport", 3) || !putNumber(attributes, "NativeFormatHorizontalPixels", activeWidth) ||
                !putNumber(attributes, "NativeFormatVerticalPixels", activeHeight) ||
                !putNumber(attributes, "PreciseAspectRatio", (static_cast<uint64_t>(activeWidth) << 16) / activeHeight)) break;
            if (screen.width_cm && screen.height_cm) {
                putNumber(attributes, "MaxHorizontalImageSize", screen.width_cm);
                putNumber(attributes, "MaxVerticalImageSize", screen.height_cm);
            }
            if (!putString(transport, "Upstream", "DisplayPort") || !putString(transport, "Downstream", "DisplayPort")) break;
            if (!putNumber(source, "MaxSrcBufferWidth", 16384) || !putNumber(source, "MaxSrcBufferHeight", 16384) || !putNumber(source, "MaxSrcRectWidth", 8192) ||
                !putNumber(source, "MaxSrcRectTotal", 0) || !putNumber(source, "IOMFBMaxCompressedSizeInBytes", 0)) break;
            // With several sizes: what the built-in screen says of itself for its own (down to a half, up to four times).
            if (!putNumber(scaling, "RGBLayer_MinScaleFraction", modeCount > 1u ? 2 : 1) || !putNumber(scaling, "RGBLayer_MaxScale", modeCount > 1u ? 4 : 1)) break;

            done = setProperty("DisplayAttributes", attributes) && setProperty("Transport", transport) && setProperty("ColorElements", colors) &&
                   setProperty("TimingElements", timings) && setProperty("IOMFBMaxSrcPixels", source) && setProperty("IOMFBScalingLimits", scaling);
        } while (false);

        OSSafeReleaseNULL(attributes);
        OSSafeReleaseNULL(product);
        OSSafeReleaseNULL(chromaticity);
        OSSafeReleaseNULL(white);
        OSSafeReleaseNULL(transport);
        OSSafeReleaseNULL(source);
        OSSafeReleaseNULL(scaling);
        OSSafeReleaseNULL(colors);
        OSSafeReleaseNULL(timings);
        OSSafeReleaseNULL(timingColors);
        OSSafeReleaseNULL(color);

        // The display's identity blocks, as every display gives them to the system it is plugged into. They are not logged.
        if (screen.edid_bytes >= 128u && screen.edid_bytes <= sizeof(screen.edid)) {
            OSData *edidData = OSData::withBytes(screen.edid, screen.edid_bytes);
            if (edidData) {
                const uint8_t *edid = screen.edid;
                setProperty("NativeDisplayEDID", edidData);
                if (childDisplay) {
                    childDisplay->setProperty("IODisplayEDID", edidData);
                    childDisplay->setProperty("DisplayVendorID", static_cast<unsigned long long>((edid[8] << 8) | edid[9]), 32);
                    childDisplay->setProperty("DisplayProductID", static_cast<unsigned long long>(edid[10] | (edid[11] << 8)), 32);
                } else if (!displayChildAttached) {
                    displayChildAttached = true;
                    retain();
                    thread_t th = nullptr;
                    if (kernel_thread_start(attachChildDisplayThread, this, &th) == KERN_SUCCESS && th) {
                        thread_deallocate(th);
                    } else {
                        displayChildAttached = false;
                        release();
                    }
                }
                edidData->release();
            }
        }
        return done;
    }

    static void attachChildDisplayThread(void *ctx, wait_result_t)
    {
        auto *self = static_cast<SurfaceExternalDisplay *>(ctx);
        const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
        OSObject *obj = (loaded == kOSReturnSuccess || loaded == kOSKextReturnStartStopError) ? OSMetaClass::allocClassWithName("IODisplay") : nullptr;
        IOService *disp = OSDynamicCast(IOService, obj);
        OSData *edid = OSDynamicCast(OSData, self->getProperty("NativeDisplayEDID"));
        bool attached = false;
        if (disp && edid && edid->getLength() >= 128u && disp->init()) {
            const uint8_t *b = static_cast<const uint8_t *>(edid->getBytesNoCopy());
            disp->setProperty("IODisplayEDID", edid);
            disp->setProperty("DisplayVendorID", static_cast<unsigned long long>((b[8] << 8) | b[9]), 32);
            disp->setProperty("DisplayProductID", static_cast<unsigned long long>(b[10] | (b[11] << 8)), 32);
            disp->setName("ExternalDisplay");
            attached = disp->attach(self);
            if (attached) {
                disp->retain();
                self->childDisplay = disp;
            }
        }
        IOLog("Surface screen: the display's own entry for macOS (IODisplay): %s (family %x)\n", attached ? "there" : "NOT there", static_cast<unsigned>(loaded));
        OSSafeReleaseNULL(obj);
        self->release();
        thread_terminate(current_thread());
    }

    // macOS's frame clock for this screen: a timer at the picture's rate, on the screen's own work loop. Every turn also looks
    // whether a buffer that was asked for has been taken.
    static void vsyncTimerFired(OSObject *owner, IOTimerEventSource *)
    {
        static_cast<SurfaceExternalDisplay *>(owner)->vsyncTick();
    }

    void vsyncTick()
    {
        if (!connected) return;
        const uint64_t now = mach_absolute_time();
        if (awake && vsyncWanted()) {
            lastVsyncSent = now;
            native_legacy_vsync_notify(this, now, mach_continuous_time(), vsyncInterval);
            tally(10);
        }
        checkLatchComplete();
        nextVsync += vsyncInterval;
        if (nextVsync <= now || nextVsync > now + 2 * vsyncInterval) nextVsync = now + vsyncInterval;
        if (vsyncTimer) vsyncTimer->wakeAtTime(nextVsync);
    }

    void armVsync()
    {
        if (!vsyncTimer || !connected) return;
        nextVsync = mach_absolute_time() + vsyncInterval;
        vsyncTimer->wakeAtTime(nextVsync);
    }

    // Has the GPU finished what it had been given when this frame was first looked at? Asked again by a timer until it has.
    bool gpuWrote(const OriginalLegacySwapRequest *request)
    {
        if (fenceFor != request) {
            fenceFor = request;
            fenceTarget = 0;
            fenceSince = 0;
            fenceCaptured = false;
        }
        uint32_t submitted = 0, retired = 0;
        const bool known = native_adreno_fences(&submitted, &retired);
        if (known && !fenceCaptured) {
            fenceTarget = submitted;
            fenceCaptured = true;
        }
        if (!known || static_cast<int32_t>(retired - fenceTarget) >= 0) {
            fenceFor = nullptr;
            return true;
        }
        if (!fenceSince) {
            fenceSince = mach_absolute_time();
            tally(15);
        }
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - fenceSince, &ns);
        if (ns >= 1000000000ull) {                          // a second: the frame goes as it is, as the panel's class does after its own limit
            fenceFor = nullptr;
            return true;
        }
        if (fenceTimer) fenceTimer->setTimeoutUS(ns >= 250000000ull ? 8000 : 200);
        return false;
    }

    static void fenceTimerFired(OSObject *owner, IOTimerEventSource *)
    {
        auto *self = static_cast<SurfaceExternalDisplay *>(owner);
        self->transferred = false;
        self->kickSwapQueue();
    }

    static void latchTimerFired(OSObject *owner, IOTimerEventSource *)
    {
        static_cast<SurfaceExternalDisplay *>(owner)->checkLatchComplete();
    }

    // The frame is ended for macOS when the display processor reads its buffer: its flush word has nothing of ours left and the
    // interface has ended a frame since. After a tenth of a second it is ended anyway, and counted.
    void checkLatchComplete()
    {
        if (!latchRequest) return;
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - latchStart, &ns);
        const bool taken = surface_dp_screen_taken() && surface_dp_screen_frames() != latchFrameCount;
        if (connected && !taken && ns < 100000000ull) {
            if (latchTimer) latchTimer->setTimeoutUS(1000);
            return;
        }
        if (latchTimer) latchTimer->cancelTimeout();
        if (connected && !taken) tally(12);
        if (pendingBuffer >= 0) {
            shown = static_cast<unsigned>(pendingBuffer);
            pendingBuffer = -1;
        }
        const OriginalLegacySwapRequest *req = latchRequest;
        latchRequest = nullptr;
        finishTransfer(req);
    }

    void finishTransfer(const OriginalLegacySwapRequest *request)
    {
        if (activateOnlyPendingSwap(request)) {
            removeValidated(request);
            IOMobileFramebufferLegacy::completeCurrentSwap();
            tally(9);
        }
        transferred = false;
        kickSwapQueue();
    }

    // The frame is in the back buffer: the display processor is told to read it, and the frame waits until it does.
    void present(const OriginalLegacySwapRequest *request)
    {
        const unsigned to = back();
        transferred = true;
        if (to == shown || !surface_dp_screen_show(to)) {   // one buffer (it is being read already), or the display is going
            finishTransfer(request);
            return;
        }
        tally(8);
        pendingBuffer = static_cast<int>(to);
        latchRequest = request;
        latchStart = mach_absolute_time();
        latchFrameCount = surface_dp_screen_frames();
        if (latchTimer) latchTimer->setTimeoutUS(1000);
    }

    void kickOnce()
    {
        if (!logicalPM || !connected || transferred) return;
        const OriginalLegacySwapRequest *request = pendingSwapRequest();
        if (!request || !isValidated(request)) return;
        uint8_t *dst = static_cast<uint8_t *>(surface_dp_screen_buffer(back()));
        if (!awake || !dst) {                               // switched off, or the display is going: the frame is ended and not shown
            finishTransfer(request);
            return;
        }

        auto bytes = reinterpret_cast<const unsigned char *>(request);
        OSObject *surface = nullptr;
        memcpy(&surface, bytes + kRequestSurfaces, sizeof(surface));
        const uint64_t room = bufferBytes();
        const uint32_t pictureWidth = screen.picture.width, pictureHeight = screen.picture.height;
        const uint32_t rowBytes = pictureWidth * 4u;

        if (!surface) {
            uint32_t masks[3] = {};
            memcpy(masks, bytes + kRequestMasks, sizeof(masks));
            if (native_legacy_blank_state(masks[0], masks[1], masks[2])) {
                bzero(dst, room);
                present(request);
                return;
            }
            finishTransfer(request);
            return;
        }

        if (surface_display_waits() && !gpuWrote(request)) {
            transferred = true;
            return;
        }

        IOMemoryDescriptor *memory = native_legacy_surface_descriptor(surface);
        if (!memory) {
            finishTransfer(request);
            return;
        }
        const uint32_t fmt = native_legacy_surface_format(surface);
        const uint32_t planes = native_legacy_surface_planes(surface);
        const uint64_t srcStride = native_legacy_surface_stride(surface);
        const uint64_t allocBytes = native_legacy_surface_allocation(surface);

        // The copy. The frame's memory is mapped with a cache; what the cache still has of an earlier frame at these addresses is
        // thrown away first, since the GPU writes past it (as the panel's class does).
        bool ok = false;
        const bool half = extIsHalf(fmt, planes);
        const unsigned tone = surface_screen_tone == 1 || surface_screen_tone == 2 ? static_cast<unsigned>(surface_screen_tone) : 0;
        if (fmt != lastFormat) {
            lastFormat = fmt;
            IOLog("Surface screen: macOS draws the display in format %x (%c%c%c%c), %u plane(s), %llu bytes a line, %llu x %llu, %llu bytes in all\n", fmt, static_cast<int>(fmt >> 24 & 0x7f),
                  static_cast<int>(fmt >> 16 & 0x7f), static_cast<int>(fmt >> 8 & 0x7f), static_cast<int>(fmt & 0x7f), planes, srcStride, native_legacy_surface_width(surface),
                  native_legacy_surface_height(surface), allocBytes);
        }
        const unsigned helpers = surface_screen_crew > 0 ? (surface_screen_crew < static_cast<int>(kHelpers) ? static_cast<unsigned>(surface_screen_crew) : kHelpers) : 0;
        const uint32_t pixel = half ? 8u : 4u;
        const uint8_t *table = half ? extHalfTable(tone) : tone == 2 ? kDecode : nullptr;
        // The part of the frame to show: the picture's size, or with several sizes on offer what the request names.
        uint32_t fromWidth = pictureWidth, fromHeight = pictureHeight;
        bool sized = true;
        if (modeCount > 1u) {
            sized = drawnPart(bytes, surface, &fromWidth, &fromHeight);
            uint32_t now[8] = {fromWidth, fromHeight};
            memcpy(now + 2, bytes + kRequestRect1, 16);
            memcpy(now + 6, bytes + kRequestDims, 8);
            if (sized && memcmp(now, drawn, sizeof(drawn))) {
                memcpy(drawn, now, sizeof(drawn));
                IOLog("Surface screen: macOS draws %u x %u of a %llu x %llu surface for the display's %u x %u (second rectangle %u,%u %u x %u; dimensions %u x %u; size %u of %u named)\n",
                      fromWidth, fromHeight, native_legacy_surface_width(surface), native_legacy_surface_height(surface), pictureWidth, pictureHeight, now[2], now[3], now[4], now[5],
                      now[6], now[7], modeNow + 1u, modeCount);
            }
        }
        const bool fit = fromWidth != pictureWidth || fromHeight != pictureHeight;
        if (fit && sized && fitWork && fitColumn && (fitFrom != fromWidth || fitTo != pictureWidth)) {
            surfaceScreenCopy::columns(fitColumn, fromWidth, pictureWidth);
            fitFrom = fromWidth;
            fitTo = pictureWidth;
        }
        const uint64_t began = mach_absolute_time();
        // A frame of up to 96 MiB is mapped in one piece. The largest size's is 118 million bytes, and the kernel did not map that (build
        // 41acc4f: every one of its frames ended after 5 microseconds without a copy, and the screen stayed black; 95 million went): such
        // a frame is copied in parts, each with its own rows mapped.
        const uint64_t frameBytes = srcStride * (fromHeight - 1u) + static_cast<uint64_t>(fromWidth) * pixel, length = memory->getLength();
        const unsigned parts = frameBytes > (96ull << 20) ? static_cast<unsigned>((frameBytes + (48ull << 20) - 1) / (48ull << 20)) : 1u;
        unsigned failed = 0;
        if ((!half || table) && pictureWidth && pictureHeight && sized && (!fit || (fitWork && fitColumn)) && fromWidth <= surfaceScale::kMost && fromHeight <= surfaceScale::kMost &&
            pictureWidth <= surfaceScale::kMost && srcStride >= static_cast<uint64_t>(fromWidth) * pixel && screen.stride >= rowBytes && frameBytes <= length && parts <= pictureHeight / 16u &&
            static_cast<uint64_t>(screen.stride) * (pictureHeight - 1u) + rowBytes <= room) {
            ok = true;
            for (unsigned part = 0; part < parts && ok; ++part) {
                surfaceScreenCopy::Job job = {nullptr, dst, srcStride, screen.stride, pictureWidth, pictureHeight, half, table, fit ? fromWidth : 0u, fit ? fromHeight : 0u, fitWork, fitColumn,
                                              pictureHeight / parts * part, part + 1u == parts ? pictureHeight : pictureHeight / parts * (part + 1u)};
                uint32_t first = 0, count = 0;
                surfaceScreenCopy::sourceRows(job, job.from, job.to, &first, &count);
                const uint64_t at = (srcStride * first) & ~0x3fffull, end = srcStride * (first + count - 1u) + static_cast<uint64_t>(fromWidth) * pixel;
                IOMemoryMap *view = parts == 1u ? memory->map(kIOMapAnywhere | kIOMapReadOnly | kIOMapCopybackCache)
                                                : memory->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly | kIOMapCopybackCache, static_cast<mach_vm_size_t>(at),
                                                                              static_cast<mach_vm_size_t>((end + 0x3fff < length ? (end + 0x3fff) & ~0x3fffull : length) - at));
                const uint64_t begins = parts == 1u ? 0 : at;
                ok = view && view->getVirtualAddress() && end <= begins + view->getLength();
                if (!ok) failed = part + 1u;
                else {
                    job.src = reinterpret_cast<const uint8_t *>(view->getVirtualAddress() - begins);
                    if (helpers && gCrew.lock && gCrew.helpers) {
                        // The frame in slices of rows, by this thread and the helpers: each clears the cache for its rows and converts them.
                        surfaceScreenCopy::run(gCrew, job, helpers);
                    } else {
                        surfaceScreenCopy::rows(job, job.from, job.to);         // one thread, as before
                    }
                    const uint64_t middle = static_cast<uint64_t>(fromHeight / 2u) * srcStride + static_cast<uint64_t>(fromWidth / 2u) * pixel;
                    if (middle >= srcStride * first && middle + 8u <= end) {    // the middle pixel, as given and as shown, for the log
                        uint32_t given[2] = {}, shownAs = 0;
                        memcpy(given, job.src + middle, pixel);
                        memcpy(&shownAs, dst + static_cast<uint64_t>(pictureHeight / 2u) * screen.stride + static_cast<uint64_t>(pictureWidth / 2u) * 4u, 4);
                        gStats[17] = given[0];
                        gStats[18] = given[1];
                        gStats[19] = shownAs;
                    }
                }
                OSSafeReleaseNULL(view);
            }
        }
        if (!ok) {
            static uint32_t lost;
            if (++lost <= 8) IOLog("Surface screen: a frame of %u x %u could not be copied: %llu of %llu bytes, %u part(s), part %u not mapped (%u times)\n", fromWidth, fromHeight, frameBytes,
                                   length, parts, failed, lost);
        }
        gStats[16] = fmt;
        gStats[21] = tone | (gCrew.lock && gCrew.helpers ? helpers : 0u) << 4;
        gStats[22] = static_cast<uint32_t>(srcStride);
        gStats[23] = planes;
        uint64_t ns = 0;
        gStats[20] = gCrew.took[0];                         // slices this thread did itself, of all frames
        absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
        const uint32_t micros = static_cast<uint32_t>(ns / 1000u);
        gStats[13] = micros;
        if (micros > gStats[14]) gStats[14] = micros;
        if (ok) present(request);
        else finishTransfer(request);
    }

    // SurfaceDp.cpp's thread tells of a display that came or is going; the rest is done on the screen's own work loop, and the
    // thread waits until it is done (a display that is going has its picture until then).
    static void dpHotplugCallback(int plug, void *ctx)
    {
        auto *self = static_cast<SurfaceExternalDisplay *>(ctx);
        if (!self) return;
        IOWorkLoop *loop = self->getWorkLoop();
        if (!loop) return;
        loop->runAction([](OSObject *owner, void *a0, void *, void *, void *) -> IOReturn {
            static_cast<SurfaceExternalDisplay *>(owner)->handleHotplugOnGate(a0 != nullptr);
            return kIOReturnSuccess;
        }, self, reinterpret_cast<void *>(static_cast<uintptr_t>(plug ? 1u : 0u)));
    }

    void announcePowered(bool on = true)
    {
        const uint32_t v = on ? 1u : 0u;
        OriginalLegacyStateRequest req = {0, v, 0, v, 1, {}};
        applyStateRequest(&req, false);
    }

    // Every frame macOS still has waiting here is ended without being shown.
    void endWaiting()
    {
        if (fenceTimer) fenceTimer->cancelTimeout();
        if (latchTimer) latchTimer->cancelTimeout();
        fenceFor = nullptr;
        fenceCaptured = false;
        pendingBuffer = -1;
        if (latchRequest) {
            const OriginalLegacySwapRequest *req = latchRequest;
            latchRequest = nullptr;
            if (activateOnlyPendingSwap(req)) {
                removeValidated(req);
                IOMobileFramebufferLegacy::completeCurrentSwap();
            }
        }
        for (unsigned n = 0; n < 16u; ++n) {
            const OriginalLegacySwapRequest *req = pendingSwapRequest();
            if (!req) break;
            if (!activateOnlyPendingSwap(req)) break;
            removeValidated(req);
            IOMobileFramebufferLegacy::completeCurrentSwap();
        }
        clearValidated();
        transferred = false;
    }

    void handleHotplugOnGate(bool plug)
    {
        tally(11);
        if (plug) {
            if (connected) return;
            if (!surface_dp_screen_get(&screen) || !screen.picture.width || !screen.picture.height || !screen.buffers || screen.stride < screen.picture.width * 4u ||
                !surface_dp_screen_buffer(0)) {
                IOLog("Surface screen: told of a display, but there is no picture to give macOS\n");
                return;
            }
            if (!publishEdidProperties()) {
                IOLog("Surface screen: what macOS reads of the display could not be made\n");
                return;
            }
            installBootDimensions(activeWidth, activeHeight);
            setProperty("DisplayWidth", activeWidth, 32);
            setProperty("DisplayHeight", activeHeight, 32);
            setProperty("DPTimingModeId", activeTimingID, 32);
            native_legacy_set_refresh_properties(this);
            shown = 0;
            pendingBuffer = -1;
            connected = true;
            gStats[0] = 1;
            gStats[1] = activeWidth;
            gStats[2] = activeHeight;
            gStats[3] = vsyncHz;
            gStats[4] = activeTimingID;
            IOLog("Surface screen: a display for macOS: %s %04x \"%.13s\", %u x %u at %u Hz, %u buffer(s) of %u bytes a line, identity %u bytes\n", screen.maker, screen.product,
                  screen.name, screen.picture.width, screen.picture.height, vsyncHz, screen.buffers, screen.stride, screen.edid_bytes);
            if (modeCount > 1u)
                IOLog("Surface screen: %u sizes on offer (kern.surface_screen_sizes): macOS starts at %u x %u, then %u x %u%s, each fitted onto the picture by the copy\n", modeCount,
                      modes[0][0], modes[0][1], modes[1][0], modes[1][1], modeCount > 2u ? " and the picture's own" : "");
            memset(drawn, 0, sizeof(drawn));
            announcePowered(true);
            native_legacy_hotplug_notify(this, 1);
            armVsync();
        } else {
            if (!connected) return;
            connected = false;
            gStats[0] = 0;
            if (vsyncTimer) vsyncTimer->cancelTimeout();
            endWaiting();
            IOLog("Surface screen: the display is gone for macOS (frames taken %u, refused %u, shown %u, ended %u)\n", gStats[5], gStats[6], gStats[8], gStats[9]);
            announcePowered(false);
            native_legacy_hotplug_notify(this, 0);
        }
    }

    void publishBaselineLimits()
    {
        OSDictionary *layers = OSDictionary::withCapacity(1);
        if (layers && putNumber(layers, "MaxNumLayers", 1)) setProperty("IOMFBNumLayers", layers);
        OSSafeReleaseNULL(layers);

        OSDictionary *transport = OSDictionary::withCapacity(2);
        OSDictionary *source = OSDictionary::withCapacity(6);
        OSDictionary *scaling = OSDictionary::withCapacity(2);
        if (transport && putString(transport, "Upstream", "DisplayPort") && putString(transport, "Downstream", "DisplayPort")) setProperty("Transport", transport);
        if (source && putNumber(source, "MaxSrcBufferWidth", 16384) && putNumber(source, "MaxSrcBufferHeight", 16384) && putNumber(source, "MaxSrcRectWidth", 8192) &&
            putNumber(source, "MaxSrcRectTotal", 0) && putNumber(source, "IOMFBMaxCompressedSizeInBytes", 0)) {
            setProperty("IOMFBMaxSrcPixels", source);
        }
        if (scaling && putNumber(scaling, "RGBLayer_MinScaleFraction", 1) && putNumber(scaling, "RGBLayer_MaxScale", 1)) setProperty("IOMFBScalingLimits", scaling);
        setProperty("SupportRelbufInfoCb", 1ULL, 32);
        OSSafeReleaseNULL(transport);
        OSSafeReleaseNULL(source);
        OSSafeReleaseNULL(scaling);
    }

    // macOS switches the screen off and on (its display sleep, the system's sleep). SurfaceDp.cpp takes the picture and the link down
    // and lights them again; the last frame stays in its buffer, and is named again for the moment the picture is back.
    void powerOnGate(bool on)
    {
        const bool was = awake;
        awake = on;
        if (!connected) return;
        if (was != on) IOLog("Surface screen: macOS switches the display %s\n", on ? "on" : "off");
        surface_dp_screen_power(on ? 1 : 0);
        if (on) {
            (void)surface_dp_screen_show(shown);
            armVsync();
        }
    }

public:
    void free() override
    {
        surface_dp_screen_watch(nullptr, nullptr);
        OSSafeReleaseNULL(childDisplay);
        if (logicalPM) {
            PMstop();
            logicalPM = false;
        }
        IOMobileFramebufferLegacy::free();
    }

    void stop(IOService *provider) override
    {
        surface_dp_screen_watch(nullptr, nullptr);
        if (IOWorkLoop *loop = getWorkLoop()) {
            if (vsyncTimer) { vsyncTimer->cancelTimeout(); loop->removeEventSource(vsyncTimer); OSSafeReleaseNULL(vsyncTimer); }
            if (fenceTimer) { fenceTimer->cancelTimeout(); loop->removeEventSource(fenceTimer); OSSafeReleaseNULL(fenceTimer); }
            if (latchTimer) { latchTimer->cancelTimeout(); loop->removeEventSource(latchTimer); OSSafeReleaseNULL(latchTimer); }
        }
        connected = false;
        if (logicalPM) {
            PMstop();
            logicalPM = false;
        }
        IOMobileFramebufferLegacy::stop(provider);
    }

    bool startHardware() override
    {
        // As Apple's own machines report it: no colour remap, so mirroring is done by the GPU.
        colorRemapMode = 0;
        activeWidth = 1920;
        activeHeight = 1080;
        vsyncHz = 60;
        activeTimingID = static_cast<uint32_t>(kExtTimingBase);
        nanoseconds_to_absolutetime(1000000000ull / 60u, &vsyncInterval);
        pendingBuffer = -1;

        installBootDimensions(activeWidth, activeHeight);
        if (!installDefaultSurface(activeWidth, activeHeight)) {
            IOLog("Surface screen: the family's default surface could not be made\n");
            return false;
        }

        uint8_t u[16];
        makeExternalUuid(u);
        char uuidStr[37];
        snprintf(uuidStr, sizeof(uuidStr), "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10],
                 u[11], u[12], u[13], u[14], u[15]);
        setProperty("IOMFBUUID", uuidStr);
        setProperty("external", kOSBooleanTrue);
        publishBaselineLimits();

        // Without a display until SurfaceDp.cpp has one with a picture running.
        native_legacy_hotplug_notify(this, 0);
        return true;
    }

    bool start(IOService *provider) override
    {
        if (!IOMobileFramebufferLegacy::start(provider)) return false;

        awake = true;
        announcePowered(true);

        bzero(pmStates, sizeof(pmStates));
        pmStates[0].version = pmStates[1].version = 1;
        pmStates[1].capabilityFlags = kIOPMDeviceUsable;
        PMinit();
        logicalPM = initialized;
        if (logicalPM) {
            provider->joinPMtree(this);
            if (registerPowerDriver(this, pmStates, 2) == kIOReturnSuccess) changePowerStateToPriv(1);
        }

        if (IOWorkLoop *loop = getWorkLoop()) {
            vsyncTimer = IOTimerEventSource::timerEventSource(this, &SurfaceExternalDisplay::vsyncTimerFired);
            fenceTimer = IOTimerEventSource::timerEventSource(this, &SurfaceExternalDisplay::fenceTimerFired);
            latchTimer = IOTimerEventSource::timerEventSource(this, &SurfaceExternalDisplay::latchTimerFired);
            if (vsyncTimer) loop->addEventSource(vsyncTimer);
            if (fenceTimer) loop->addEventSource(fenceTimer);
            if (latchTimer) loop->addEventSource(latchTimer);
        }

        // The helpers for a frame's copy (kern.surface_screen_crew says how many of them take part). They are never ended.
        if (!gCrew.lock) gCrew.lock = IOLockAlloc();
        while (gCrew.lock && gCrew.helpers < kHelpers) {
            thread_t made = nullptr;
            if (kernel_thread_start(crewThread, reinterpret_cast<void *>(static_cast<uintptr_t>(gCrew.helpers + 1u)), &made) != KERN_SUCCESS || !made) break;
            thread_deallocate(made);
            ++gCrew.helpers;
        }

        surface_dp_screen_watch(&SurfaceExternalDisplay::dpHotplugCallback, this);
        surface_dp_screen scratch;
        if (surface_dp_screen_get(&scratch)) dpHotplugCallback(1, this);
        IOLog("Surface screen: started for macOS, without a display yet (power management %u, timers %u%u%u, %u helpers for a frame's copy)\n", logicalPM ? 1u : 0u, vsyncTimer ? 1u : 0u,
              fenceTimer ? 1u : 0u, latchTimer ? 1u : 0u, gCrew.helpers);
        return true;
    }

    void registerService(IOOptionBits options = 0) override
    {
        IOService::registerService(options);
    }

    bool isMainDisplay() override { return false; }

#if defined(NATIVE_LEGACY_PROTECTION_BITS) && NATIVE_LEGACY_PROTECTION_BITS
    // No protected content on this screen.
    uint64_t protectionBits() override { return 0; }
#endif

    bool getRefreshAttributes(uint64_t *words, bool fixed) override
    {
        if (!IOMobileFramebufferLegacy::getRefreshAttributes(words, fixed) || !words) return false;
        const uint32_t hz = vsyncHz ? vsyncHz : 60u;
        const uint64_t interval = (1ull << 32) / hz;
        uint64_t machTime = 0;
        nanoseconds_to_absolutetime((interval * 1000000000ull) >> 32, &machTime);
        words[0] = interval;
        words[1] = machTime;
        if (fixed) {
            words[2] = interval;
            words[3] = machTime;
        }
        return true;
    }

    IOReturn setPowerState(unsigned long ordinal, IOService *device) override
    {
        if (!logicalPM) return IOMobileFramebufferLegacy::setPowerState(ordinal, device);
        if (ordinal > 1) return kIOReturnUnsupported;
        if (IOWorkLoop *loop = getWorkLoop()) {
            loop->runAction([](OSObject *owner, void *a0, void *, void *, void *) -> IOReturn {
                static_cast<SurfaceExternalDisplay *>(owner)->powerOnGate(a0 != nullptr);
                return kIOReturnSuccess;
            }, this, reinterpret_cast<void *>(static_cast<uintptr_t>(ordinal ? 1u : 0u)));
        }
        return IOMobileFramebufferLegacy::setPowerState(ordinal, device);
    }

    // One colour, and the picture or one of the sizes on offer: macOS can ask for them and for nothing else.
    IOReturn setDigitalOutMode(uint32_t colorID, uint32_t timingID) override
    {
        const unsigned mode = timingID >= kExtTimingBase ? static_cast<unsigned>(timingID - kExtTimingBase) : ~0u;
        if (colorID != kExtColorID || mode >= (modeCount ? modeCount : 1u)) return kIOReturnBadArgument;
        activeTimingID = timingID;
        if (modeCount > 1u) {
            modeNow = mode;
            activeWidth = modes[mode][0];
            activeHeight = modes[mode][1];
        }
        installBootDimensions(activeWidth, activeHeight);
        setProperty("DisplayWidth", activeWidth, 32);
        setProperty("DisplayHeight", activeHeight, 32);
        setProperty("DPTimingModeId", activeTimingID, 32);
        native_legacy_set_refresh_properties(this);
        gStats[1] = activeWidth;
        gStats[2] = activeHeight;
        gStats[4] = activeTimingID;
        if (modeCount > 1u)
            IOLog("Surface screen: macOS asks for size %u of %u: it draws at %u x %u for the display's %u x %u, at %u Hz (timing %u)\n", mode + 1u, modeCount, activeWidth, activeHeight,
                  screen.picture.width, screen.picture.height, vsyncHz, activeTimingID);
        else IOLog("Surface screen: macOS asks for the picture %u x %u at %u Hz (timing %u)\n", activeWidth, activeHeight, vsyncHz, activeTimingID);
        return kIOReturnSuccess;
    }

    bool validateSwap(const OriginalLegacySwapRequest *request) override
    {
        auto bytes = reinterpret_cast<const unsigned char *>(request);
        auto word = [&](unsigned off) {
            uint32_t v = 0;
            memcpy(&v, bytes + off, 4);
            return v;
        };
        unsigned reason = 1;
        uint32_t refused = 0;
        bool accepted = false;

        if (logicalPM && connected && request) {
            reason = 2;
            OSObject *surfaces[4] = {};
            memcpy(surfaces, bytes + kRequestSurfaces, sizeof(surfaces));
            OSObject *surface = surfaces[0];
            uint32_t width = 0, height = 0;
            getDisplayDimensions(&width, &height);

            if (surface && surface->metaCast("IOSurface") && !surfaces[1] && !surfaces[2] && !surfaces[3] &&
                native_legacy_single_layer_state(word(kRequestMasks), word(kRequestMasks + 4), word(kRequestMasks + 8))) {
                reason = 3;
                bool rectsOk = true;
                const unsigned rectOffsets[2] = {kRequestRect0, kRequestRect1};
                for (unsigned off : rectOffsets) {
                    uint32_t rect[4] = {};
                    memcpy(rect, bytes + off, sizeof(rect));
                    rectsOk = rectsOk && rect[0] == 0 && rect[1] == 0 && rect[2] == width && rect[3] == height;
                }
                bool optsOk = true;
                for (unsigned off = kRequestOptions; off <= kRequestOptions + 8; off += 4) optsOk = optsOk && word(off) == 0;
                // With several sizes on offer the frame is whatever part of its surface the request names, and the copy fits it onto
                // the picture: also when macOS goes on drawing at another size than the one it named last, as it did on the
                // built-in screen after a sleep (SurfaceScale.h).
                uint32_t partWidth = 0, partHeight = 0;
                const bool several = modeCount > 1u;
                if (several ? optsOk && drawnPart(bytes, surface, &partWidth, &partHeight)
                            : width && height && width == activeWidth && height == activeHeight && rectsOk && optsOk && word(kRequestDims) == width && word(kRequestDims + 4) == height) {
                    if (several) {
                        width = partWidth;
                        height = partHeight;
                    }
                    reason = 4;
                    IOMemoryDescriptor *memory = native_legacy_surface_descriptor(surface);
                    const uint32_t fmt = native_legacy_surface_format(surface);
                    const uint32_t planes = native_legacy_surface_planes(surface);
                    const uint64_t stride = native_legacy_surface_stride(surface);
                    const uint32_t bpp = extIsHalf(fmt, planes) ? 8u : 4u;
                    if (native_legacy_surface_width(surface) >= width && native_legacy_surface_height(surface) >= height && (extIsBgra(fmt, planes) || extIsHalf(fmt, planes)) &&
                        memory && memory->metaCast("IOMemoryDescriptor") &&
                        native_legacy_surface_bounds_bpp(width, height, bpp, stride, native_legacy_surface_allocation(surface), memory->getLength())) {
                        reason = 0;
                        accepted = true;
                        // The frames tell what macOS draws at: when that is another of the sizes on offer than the one named last, the
                        // frames are followed (the built-in screen's class does the same).
                        for (unsigned k = 0; several && k < modeCount; ++k) {
                            if (k == modeNow || modes[k][0] != width || modes[k][1] != height) continue;
                            IOLog("Surface screen: macOS draws at size %u of %u, %u x %u, and had named size %u: the frames are followed\n", k + 1u, modeCount, width, height, modeNow + 1u);
                            modeNow = k;
                            activeWidth = width;
                            activeHeight = height;
                            activeTimingID = static_cast<uint32_t>(kExtTimingBase + k);
                            installBootDimensions(activeWidth, activeHeight);
                            setProperty("DisplayWidth", activeWidth, 32);
                            setProperty("DisplayHeight", activeHeight, 32);
                            setProperty("DPTimingModeId", activeTimingID, 32);
                            gStats[1] = activeWidth;
                            gStats[2] = activeHeight;
                            gStats[4] = activeTimingID;
                            break;
                        }
                    } else {
                        refused = fmt;
                    }
                }
            } else if (!surface) {
                bool optsOk = true;
                for (unsigned off = kRequestOptions; off <= kRequestOptions + 8; off += 4) optsOk = optsOk && word(off) == 0;
                const uint32_t bm0 = word(kRequestMasks);
                const uint32_t bm1 = word(kRequestMasks + 4);
                const uint32_t bm2 = word(kRequestMasks + 8);
                if (!surfaces[1] && !surfaces[2] && !surfaces[3] && width && height && optsOk &&
                    (modeCount > 1u || (word(kRequestDims) == width && word(kRequestDims + 4) == height)) &&
                    (native_legacy_blank_state(bm0, bm1, bm2) || extBackgroundOnlyState(bm0, bm1, bm2))) {
                    reason = 0;
                    accepted = true;
                }
            }
        }

        if (accepted) {
            addValidated(request);
            if (__atomic_fetch_add(&gStats[5], 1u, __ATOMIC_RELAXED) == 0) IOLog("Surface screen: macOS's first frame for the display is taken\n");
        } else {
            removeValidated(request);
            // The first eight refusals, with what was refused: 1 no display, 2 not one layer, 3 not the whole picture, 4 not a format or size this can copy.
            if (__atomic_fetch_add(&gStats[6], 1u, __ATOMIC_RELAXED) < 8) IOLog("Surface screen: a frame of macOS's refused: reason %u (format %x)\n", reason, refused);
            gStats[7] = reason;
        }
        return accepted;
    }

    void kickSwapQueue() override
    {
        if (kicking) {
            rekick = true;
            return;
        }
        kicking = true;
        do {
            rekick = false;
            kickOnce();
        } while (rekick && !transferred);
        kicking = false;
    }

    bool cancelSwapsAfterTimeout() override
    {
        if (fenceTimer) fenceTimer->cancelTimeout();
        if (latchTimer) latchTimer->cancelTimeout();
        fenceFor = nullptr;
        fenceTarget = 0;
        fenceSince = 0;
        fenceCaptured = false;
        latchRequest = nullptr;
        pendingBuffer = -1;
        clearValidated();
        transferred = false;
        // On macOS 27.3 this slot answers "are timings enabled": no, as the panel's class answers, so that a screen without clients
        // is not set up again with a frame of the family's own.
        return false;
    }

    IOReturn collectCompletionReports(uint32_t swapID, void *, uint32_t *, uint32_t) override
    {
        auto self = reinterpret_cast<unsigned char *>(this);
        const unsigned char *swap = nullptr;
        memcpy(&swap, self + kLegacyCurrentSwap, sizeof(swap));
        uint32_t dropped = 0;
        if (swap) memcpy(&dropped, swap + kRequestDropReasons, 4);
        if (!swap || dropped) return kIOReturnUnsupported;
        const uint64_t nowTs = mach_absolute_time();
        const uint64_t shownTs = (lastVsyncSent && lastVsyncSent <= nowTs && nowTs - lastVsyncSent < vsyncInterval * 2ULL) ? lastVsyncSent : nowTs;
        memcpy(self + kLegacySwapInfoTime, &shownTs, sizeof(shownTs));
        if (swapID) (void)native_legacy_relbufinfo_notify_dispatch(this, swapID, shownTs, shownTs);
        SwapInfo &info = swapInfo[swapInfoWrite];
        info = {};
        info.swapID = swapID;
        memcpy(&info.words[0], self + kLegacySwapInfoTime, 8);
        memcpy(&info.words[2], swap + kRequestSwapInfoA, 8);
        uint32_t second = 0;
        memcpy(&second, swap + kRequestSwapInfoB, 4);
        info.words[3] = second;
        uint16_t held = 0;
        memcpy(&held, self + kLegacySwapInfoHeld, 2);
        if (held) {
            const unsigned next = (swapInfoWrite + 1u) % kSwapInfoRing;
            if (next == swapInfoRead) swapInfoRead = (swapInfoRead + 1u) % kSwapInfoRing;
            swapInfoWrite = next;
            return kIOReturnSuccess;
        }
        for (; swapInfoRead != swapInfoWrite; swapInfoRead = (swapInfoRead + 1) % kSwapInfoRing) native_legacy_swap_info_dispatch(this, &swapInfo[swapInfoRead]);
        native_legacy_swap_info_dispatch(this, &info);
        return kIOReturnSuccess;
    }

    IOReturn doSwapInfoNotify(void *request, const void *blob) override
    {
        auto r = static_cast<unsigned char *>(request);
        auto info = static_cast<const SwapInfo *>(blob);
        uint32_t mask = 0;
        memcpy(&mask, r + kNotifyMask, 4);
        uint64_t last = 0;
        memcpy(&last, r + kNotifyLastTime, 8);
        io_user_reference_t args[12] = {mask, info->swapID};
        unsigned count = 2;
        for (unsigned word = 0; word < 5u; ++word) {
            if (!((mask >> word) & 1u)) continue;
            const uint64_t value = (word == 1u) ? ((last && info->words[0] >= last) ? (info->words[0] - last) : 0ull) : info->words[word];
            const unsigned need = (mask >> 31) ? 2u : 1u;
            if (count + need > 12u) continue;
            if (need == 2u) {
                args[count++] = static_cast<uint32_t>(value);
                args[count++] = value >> 32;
            } else {
                args[count++] = value;
            }
        }
        if (info->words[0]) memcpy(r + kNotifyLastTime, &info->words[0], 8);
        return surfaceScreenSendAsyncResult(reinterpret_cast<io_user_reference_t *>(r + kNotifyAsyncReference), kIOReturnSuccess, args, count, kIOUserNotifyOptionCanDrop);
    }

    IOReturn setNotifyTagMaskGated(uint32_t type, void *request, uint32_t mask) override
    {
        if (type != 3u) return kIOReturnBadArgument;
        memcpy(static_cast<unsigned char *>(request) + kNotifyMask, &mask, 4);
        return kIOReturnSuccess;
    }

    IOReturn getDotPitch(uint32_t *pitch) override
    {
        if (!pitch) return kIOReturnBadArgument;
        const uint32_t wCm = screen.width_cm;
        *pitch = wCm && activeWidth ? static_cast<uint32_t>((static_cast<uint64_t>(activeWidth) * 254ull + wCm * 50ull) / (wCm * 100ull)) : 96u;
        return kIOReturnSuccess;
    }

    IOReturn supportedFrameInfo(uint32_t, uint32_t *count, char *key, uint32_t *mask) override
    {
        if (!count || !key || !mask) return kIOReturnBadArgument;
        *count = 0;
        *mask = 0;
        bzero(key, 64);
        return kIOReturnUnsupported;
    }

    IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **client) override
    {
        return IOMobileFramebufferLegacy::newUserClient(task, security, type, client);
    }

    bool finfoSupportIOSharedQueue() override { return false; }
    IOReturn factoryPortal(void *, task_t) override { return kIOReturnUnsupported; }
    IOReturn executeFactoryConfigurations() override { return kIOReturnUnsupported; }
    IOReturn setFrameInfoNotificationState(void *request, bool enable) override
    {
        if (!enable && request) {
            auto *r = static_cast<unsigned char *>(request);
            const uint32_t zeroMask = 0;
            const uint64_t zeroTime = 0;
            memcpy(r + kNotifyMask, &zeroMask, 4);
            memcpy(r + kNotifyLastTime, &zeroTime, 8);
        }
        return kIOReturnSuccess;
    }
    IOReturn notifyCrcReady(uint32_t) override { return kIOReturnSuccess; }
    IOReturn setDisplayDevice(uint32_t) override { return kIOReturnSuccess; }
    IOReturn setGammaTable(void *) override { return kIOReturnSuccess; }
    IOReturn setColorRemapMode(uint32_t mode) override
    {
        colorRemapMode = mode;
        return kIOReturnSuccess;
    }
    IOReturn getColorRemapMode(uint32_t *mode) override
    {
        if (!mode) return kIOReturnBadArgument;
        *mode = colorRemapMode;
        return kIOReturnSuccess;
    }
    IOReturn swapSetColorMatrix(void *, uint32_t, uint32_t) override { return kIOReturnSuccess; }

#define LEAF(n) __attribute__((noreturn, noinline)) void opaque##n() override { surfaceScreenBackendGuard(n, this, __builtin_return_address(0)); }
    NATIVE_LEGACY_LEAVES(LEAF)
#undef LEAF
};

OSDefineMetaClassAndStructors(SurfaceExternalDisplay, IOMobileFramebufferLegacy)

extern "C" {
// The screen's service, made once at start: under the resources, and as a node "dispext0" beside the other devices of the tree, as
// Apple's machines have one for every external display. It starts without a display. Negative: where it stopped (everything taken
// back).
int surface_screen_attach(void)
{
    static IOService *display;
    if (display) return 0;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return -1;
    surface_external_display_static_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return -1;

    IOService *parent = IOService::getResourceService();
    IORegistryEntry *dtParent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (!parent || !dtParent) {
        OSSafeReleaseNULL(dtParent);
        return -2;
    }
    IOService *extDisp = new SurfaceExternalDisplay;
    IOService *extNub = new IOService;
    int rc = -3;
    if (extDisp && extNub && extDisp->init() && extNub->init()) {
        extNub->setName("SurfaceExternalFramebuffer");
        const char extType[] = "ext-display-subsystem";
        OSData *extTypeData = OSData::withBytes(extType, sizeof(extType));
        if (extNub->attach(parent) && extNub->start(parent)) {
            bool extDt = false;
            if (extTypeData && extNub->setProperty("device_type", extTypeData)) {
                extNub->setProperty("external", kOSBooleanTrue);
                extNub->setName("dispext0", gIODTPlane);
                extDt = extNub->attachToParent(dtParent, gIODTPlane);
            }
            SInt32 extScore = 0;
            bool extAttached = false, extStarted = false;
            if (extDt && extDisp->probe(extNub, &extScore) == extDisp) {
                extAttached = extDisp->attach(extNub);
                if (extAttached) extStarted = extDisp->start(extNub);
            }
            if (extStarted) {
                display = extDisp;                  // both stay for as long as the system runs
                extDisp = nullptr;
                extNub = nullptr;
                rc = 0;
            } else {
                if (extAttached) extDisp->detach(extNub);
                if (extDt) extNub->detachFromParent(dtParent, gIODTPlane);
                extNub->stop(parent);
                extNub->detach(parent);
                rc = extDt ? (extAttached ? -6 : -5) : -4;
            }
        }
        OSSafeReleaseNULL(extTypeData);
    }
    OSSafeReleaseNULL(extDisp);
    OSSafeReleaseNULL(extNub);
    OSSafeReleaseNULL(dtParent);
    return rc;
}

void surface_screen_stats(uint32_t out[24])
{
    for (unsigned i = 0; i < 24u; ++i) out[i] = gStats[i];
}
}
#endif
