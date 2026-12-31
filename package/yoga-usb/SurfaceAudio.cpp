// SPDX-License-Identifier: BSD-2-Clause-Patent
// The audio processor (ADSP) of the X2: everything this machine plays or records goes through it. This is the way up to the point where it answers, not
// sound yet: no amplifier is touched and nothing is played.
//   surface-audio=1  looks: shared memory, what the firmware left running, the I/O memory unit's rule for the processor. Changes nothing.
//   surface-audio=2  starts it with the owner's own copy of Microsoft's firmware (adsp.mbn, adsp_dtb.elf on the system disk, put there by
//                    tools/fetch-wireless-fw.py --local; without them it stops after looking), brings its message link up, asks its audio
//                    framework whether it is ready and which parts it has, switches on the clocks of the speaker block and reads that block's identity.
// The order and the numbers: UniXNU-sheng 70a7880 (AdspProbe.cpp, ShengQrtr.c; BSD-2-Clause-Patent), whose protocol files Qcom*.c, ShengGpr.c and
// ShengAudioReach.c are compiled from that pinned checkout; Linux's glymur.dtsi for the addresses; Linux's qcom_scm.c for a machine without
// Qualcomm's hypervisor, which is what this one is: there the system itself has to tell the secure world which memory it shares.
// Polled on one thread, no interrupts. Every step is on the disk's log before the next one that could stop the machine. No text the processor
// sends is logged but the reason it gives when it crashes.
#include "SurfaceFirmware.h"
#include "SurfaceSwitch.h"
#include "surface_swr.h"
#include "surface_wsa884x.h"
#include "surface_wsa_macro.h"
#include "surface_va.h"
#include "SurfaceTone.h"
#include "ArmSmmu4KProgram.h"    // UniXNU's kit (MIT); in the kernel with the GPU driver, which uses it for the GPU's unit
#include "SurfaceSound.h"
#include "ShengAudioAbi.h"       // UniXNU-sheng's layout of what its sound plug-in and the kernel share
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
// Round 85: this file's log lines are kept out of the kernel's constant text. That segment has to fit a hole of fixed size in the
// image (XnuPrelink; tools/fetch-yoga-gpu-fw.py tells the same of the firmware arrays), and build dc43e50 was 656 bytes over it
// ("No room for 0x1db290 bytes in __PRELINK_TEXT: 0x1db000 bytes of whole pages are free"). The words of every IOLog here now lie in
// __DATA,__data; the same call on the words themselves, never run, keeps the compiler's check of the arguments.
#ifdef SURFACE_AUDIO_TEST                                   // the test is not built for a Mac: no such section there
#define SURFACE_LOG_DATA
#else
#define SURFACE_LOG_DATA __attribute__((section("__DATA,__data")))
#endif
#pragma clang diagnostic ignored "-Wformat-security"
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] SURFACE_LOG_DATA = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#ifndef SURFACE_AUDIO_TEST
#include <kern/clock.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
extern kmod_info_t g_kernel_kmod_info;
#endif
// UniXNU-sheng's ShengAudioService.cpp, built with this driver: the service its plug-in opens. Its classes are registered late.
extern "C" void native_audio_service_static_init(void) __asm__("__GLOBAL__sub_I_ShengAudioService.cpp");
extern "C" void sheng_audio_service_start(void);
extern "C" volatile int32_t native_audio_service[8];     // defined there: [0] 1 once the service is published, [1] opens, [5] memory maps
extern "C" void surface_light_set(uint32_t millilux);      // SurfaceLight.cpp: the light around the machine, for macOS
bool yogaUsbSensorsRead(uint32_t block, uint8_t *bytes, uint32_t count);           // YogaUsbTransport.h: the sensors' register on the system disk
bool yogaUsbSensorsWrite(uint32_t block, const uint8_t *bytes, uint32_t count);
extern "C" {
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomQrtr.h"
#include "SurfaceSensorData.h"
#include "SurfaceSensorFiles.h"
#include "SurfaceSensors.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "ShengAudioReach.h"
#include "ShengGpr.h"
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t val, uint64_t *fault_esr);
}
#include "SurfaceRouterFlow.h"

extern "C" boolean_t pmap_valid_page(ppnum_t pn);        // osfmk/vm/pmap.h: whether the kernel manages this page
namespace {

constexpr uint64_t kSmem = 0xffe00000, kSmemBytes = 0x200000, kMutex = 0x01f43000, kIpcc = 0x03e04000, kAoss = 0x0c300000, kRsc = 0x18920000, kTcs = 0xd00,
                   kCommands = 0x81c60000, kCommandsBytes = 0x20000, kSmmu = 0x15000000, kCode = 0x89e00000, kCodeBytes = 0x3a00000, kTree = 0x8d800000,
                   kTreeBytes = 0x80000, kSpeakerLink = 0x06c80000, kSpeakerBlock = 0x06c90000;
constexpr uint32_t kProcessor = 1, kFrameBlock = 0x07660000, kProcessorTree = 36, kHost = 2, kStream = 0x1000;            // secure world ids, shared-memory host, SMMU stream
constexpr uint16_t kStateIn = 443, kStateOut = 429, kCrash = 423, kLinkWords = 478, kLinkOut = 479, kLinkIn = 480;
constexpr uint32_t kFatal = 1, kReady = 2, kHandover = 4;

#ifdef SURFACE_AUDIO_TEST                                   // tests/surface-audio.cpp, with a simulated processor on the other side
void publish() {}
void call(uint64_t x[8]) { surface_audio_test_secure(&x[0], &x[1], &x[2], x[3], x[4], x[5]); }
#else
void publish() { __asm__ volatile("dsb sy" ::: "memory"); }
#endif

struct Window {
    IOMemoryMap *map = nullptr;
    volatile uint8_t *at = nullptr;
    // The first word is read with the fault caught: what is not there stops this driver, not the system.
    bool open(uint64_t physical, uint64_t bytes, IOOptionBits how = kIOMapInhibitCache)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        map = memory ? memory->map(kIOMapAnywhere | how) : nullptr;
        if (memory) memory->release();
        if (!map) return false;
        at = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        uint32_t v = 0;
        uint64_t esr = 0;
        if (yoga_safe_mmio_rd32(reinterpret_cast<volatile uint32_t *>(at), &v, &esr)) return true;
        IOLog("Surface audio: %llx does not answer (%llx)\n", physical, esr);
        close();
        return false;
    }
    void close() { if (map) map->release(); map = nullptr; at = nullptr; }
    uint32_t read(uint64_t offset) const { return *reinterpret_cast<volatile uint32_t *>(at + offset); }
    void write(uint64_t offset, uint32_t v) const { *reinterpret_cast<volatile uint32_t *>(at + offset) = v; publish(); }
    uint32_t look(uint64_t offset) const
    {
        uint32_t v = 0;
        uint64_t esr = 0;
        return yoga_safe_mmio_rd32(reinterpret_cast<volatile uint32_t *>(at + offset), &v, &esr) ? v : 0xffffffffu;
    }
};

struct Image { uint8_t *bytes; size_t size; QcomMdtImage layout; IOBufferMemoryDescriptor *header; uint64_t headerAt, headerBytes, headerBridge; };
struct Audio {
    Window smem, mutex, bell, aoss, rsc;
    QcomSmem memory;
    QcomSmemPartition shared;
    QcomSmp2p state;
    QcomQmp power;
    QcomGlink link;
    QcomGlinkChannel *router, *packets;
    QcomQrtr names;
    GprSpfProbe framework;
    Image code, tree;
    uint8_t routerStore[8 * 1200], packetStore[20 * 512], answer[512];
    struct { uint32_t length; uint8_t bytes[1200]; } waiting[16];                   // for the router channel, sent from turn()
    uint32_t first, count, lost;
    surfaceRouter::Flow flow;                               // the router's flow control, answered as the protocol has it
    volatile uint32_t answerBytes;
    uint32_t bits, asked, answered;
    bool bridges, routerUp, packetsUp;
    surfaceSensors::Look sensors;                           // switch peek, bit 4
    struct Sensors *served;                                 // switch sens: their files served, their values used
};
Audio *g;
volatile int gState;

uint64_t milliseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
bool turn();
bool serves();                                              // the sensor part is being served its files, or may ask at any moment
void onDisk()                                               // what was logged so far is on the disk before the next step
{
    if (!serves()) { IOSleep(2200); return; }
    for (const uint64_t end = milliseconds() + 2200; milliseconds() < end; IOSleep(2)) (void)turn();
}
void ring(uint32_t client, uint32_t signal) { g->bell.write(QCOM_IPCC_SEND, qcom_ipcc_id(client, signal)); }

// ---- shared memory -----------------------------------------------------------------------------------------------------------------------
volatile uint8_t *item(uint16_t id, uint32_t *bytes = nullptr)
{
    uint32_t at = 0, size = 0;
    if (qcom_smem_find(&g->memory, &g->shared, id, &at, &size)) return nullptr;
    if (bytes) *bytes = size;
    return g->smem.at + at;
}
bool make(uint16_t id, uint32_t bytes)
{
    unsigned n = 0;
    for (; n < 1000; ++n) {                                 // the chip's own lock for this memory
        g->mutex.write(0, 1);
        if (g->mutex.read(0) == 1) break;
        IODelay(10);
    }
    if (n == 1000) return false;
    const int r = qcom_smem_alloc(&g->memory, &g->shared, id, bytes);
    g->mutex.write(0, 0);
    return !r || r == QcomSmemExists;
}
void crashReason()
{
    QcomSmemPartition common;
    uint32_t at = 0, bytes = 0;
    if (qcom_smem_partition(&g->memory, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &common) || qcom_smem_find(&g->memory, &common, kCrash, &at, &bytes)) return;
    char text[96];
    unsigned n = 0;
    for (; n + 1 < sizeof(text) && n < bytes; ++n) {
        const char c = static_cast<char>(g->smem.at[at + n]);
        if (!c) break;
        text[n] = c >= 32 && c < 127 ? c : '.';
    }
    text[n] = 0;
    if (n) IOLog("Surface audio: the processor's last crash: %s\n", text);
}
uint32_t stateBits()
{
    if (!g->state.in) {
        volatile uint8_t *in = item(kStateIn);
        if (!in) return 0;
        g->state.in = reinterpret_cast<volatile uint32_t *>(in);
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&g->state, "slave-kernel", &value, &changed)) ring(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);
    return g->bits = value;
}

// ---- the secure world --------------------------------------------------------------------------------------------------------------------
#ifndef SURFACE_AUDIO_TEST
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
struct Answer { int64_t error; uint64_t value, second; };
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
constexpr uint32_t kMemory = 0x0c, kInformation = 0x06, kBridgeOn = 0x1c, kBridgeOff = 0x1d, kBridge = 0x1e;

// Tells the secure world that this range is shared with it (both may read and write). 0 if there is no such rule here.
bool share(uint64_t at, uint64_t bytes, uint64_t *handle)
{
    *handle = 0;
    if (!g->bridges) return true;
    const Answer r = secure(kMemory, kBridge, 4, at | 6, at | 6, bytes | 1u << 9, 3);
    if (r.error || r.value) {
        IOLog("Surface audio: sharing %llx bytes refused: %lld/%llx\n", bytes, r.error, r.value);
        return false;
    }
    *handle = r.second;
    return true;
}
void unshare(uint64_t *handle)
{
    if (g->bridges && *handle) (void)secure(kMemory, kBridgeOff, 1, *handle);
    *handle = 0;
}

// ---- power: the two rails the processor starts on, until it votes itself -------------------------------------------------------------------
bool rails()
{
    Window commands;
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kCommandsBytes));
    if (!copy || !commands.open(kCommands, kCommandsBytes)) {
        if (copy) IOFreeData(copy, kCommandsBytes);
        return false;
    }
    for (uint32_t i = 0; i < kCommandsBytes; i += 4) *reinterpret_cast<uint32_t *>(copy + i) = commands.read(i);
    commands.close();
    QcomRpmhResource rail[2] = {};
    uint32_t level[2] = {}, address[2] = {};
    const bool known = !qcom_cmd_db_find(copy, kCommandsBytes, "lcx.lvl", &rail[0]) && !qcom_cmd_db_find(copy, kCommandsBytes, "lmx.lvl", &rail[1]) &&
                       !qcom_rpmh_level_index(&rail[0], 0xffffffffu, &level[0]) && !qcom_rpmh_level_index(&rail[1], 0xffffffffu, &level[1]);
    IOFreeData(copy, kCommandsBytes);
    if (!known) return false;
    address[0] = rail[0].address;
    address[1] = rail[1].address;
    const uint32_t version = g->rsc.read(0);
    const QcomRscLayout l = qcom_rsc_layout(version);
    constexpr unsigned set = 1;                             // of the two sets for requests that count at once
    const uint32_t before = g->rsc.read(kTcs + l.tcs_stride * set + l.status);
    QcomRpmhWrite w[16];
    const unsigned n = qcom_rpmh_active_request(&l, set, address, level, 2, w, 16);
    IOLog("Surface audio: rails %x=%u %x=%u, controller %x, set idle=%x\n", address[0], level[0], address[1], level[1], version, before);
    if (!n || !(before & 1)) return false;
    onDisk();
    g->rsc.write(kTcs, g->rsc.read(kTcs) | 1u << set);
    g->rsc.write(kTcs + l.irq_clear, 1u << set);
    for (unsigned i = 0; i < n; ++i) g->rsc.write(kTcs + w[i].offset, w[i].value);
    bool done = false;
    for (unsigned t = 0; t < 100 && !done; ++t) {
        IOSleep(1);
        done = g->rsc.read(kTcs + l.irq_status) >> set & 1;
    }
    const unsigned m = qcom_rpmh_finish(&l, set, w, 16);
    for (unsigned i = 0; i < m; ++i) g->rsc.write(kTcs + w[i].offset, w[i].value);
    g->rsc.write(kTcs + l.irq_clear, 1u << set);
    IOLog("Surface audio: rails %s\n", done ? "up" : "not confirmed");
    return done;
}

// ---- power: the bus between the processor and memory -----------------------------------------------------------------------------------
// Linux asks for bandwidth from this processor to memory before it starts it (qcom_q6v5.c: icc_set_bw(path, 0, UINT_MAX), on glymur.dtsi's
// MASTER_LPASS_PROC to SLAVE_EBI1). Of the voters on that path (interconnect/qcom/glymur.c) one is the audio subsystem's own, LP0; the
// others (SH0, MC0, ACV) are the memory's, which runs. The request is what icc-rpmh.c and bcm-voter.c make of that for one voter: no
// average, the highest peak (BCM_TCS_CMD: commit, valid, y = 0x3fff). Taken back with a request that is not valid. Boot 30 started the
// processor without it and heard nothing; whether this is why is not known. surface-audiobus=0: not asked for, as then.
bool gBusAsked;
bool bus(bool on)
{
    unsigned wanted = 1;
    PE_parse_boot_argn("surface-audiobus", &wanted, sizeof(wanted));
    if (!wanted || (!on && !gBusAsked)) return false;
    Window commands;
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kCommandsBytes));
    if (!copy || !commands.open(kCommands, kCommandsBytes)) {
        if (copy) IOFreeData(copy, kCommandsBytes);
        return false;
    }
    for (uint32_t i = 0; i < kCommandsBytes; i += 4) *reinterpret_cast<uint32_t *>(copy + i) = commands.read(i);
    commands.close();
    QcomRpmhResource voter = {};
    const int found = qcom_cmd_db_find(copy, kCommandsBytes, "LP0", &voter);
    IOFreeData(copy, kCommandsBytes);
    const QcomRscLayout l = qcom_rsc_layout(g->rsc.read(0));
    constexpr unsigned set = 1;
    const uint32_t before = g->rsc.read(kTcs + l.tcs_stride * set + l.status), address = voter.address, value = on ? 1u << 30 | 1u << 29 | 0x3fffu : 1u << 30;
    QcomRpmhWrite w[16];
    const unsigned n = found ? 0 : qcom_rpmh_active_request(&l, set, &address, &value, 1, w, 16);
    if (!n || !(before & 1)) {
        IOLog("Surface audio: bus voter not asked: found %d, set idle=%x\n", found, before);
        return false;
    }
    onDisk();
    g->rsc.write(kTcs, g->rsc.read(kTcs) | 1u << set);
    g->rsc.write(kTcs + l.irq_clear, 1u << set);
    for (unsigned i = 0; i < n; ++i) g->rsc.write(kTcs + w[i].offset, w[i].value);
    bool done = false;
    for (unsigned t = 0; t < 100 && !done; ++t) {
        IOSleep(1);
        done = g->rsc.read(kTcs + l.irq_status) >> set & 1;
    }
    const unsigned m = qcom_rpmh_finish(&l, set, w, 16);
    for (unsigned i = 0; i < m; ++i) g->rsc.write(kTcs + w[i].offset, w[i].value);
    g->rsc.write(kTcs + l.irq_clear, 1u << set);
    IOLog("Surface audio: bus voter %x=%x: %s\n", address, value, done ? "taken" : "not confirmed");
    if (on) gBusAsked = done;
    return done;
}

// ---- the firmware ------------------------------------------------------------------------------------------------------------------------
int fromImage(void *context, uint64_t offset, void *to, size_t bytes)
{
    const Image *image = static_cast<const Image *>(context);
    if (offset > image->size || bytes > image->size - offset) return -1;
    memcpy(to, image->bytes + offset, bytes);
    return 0;
}
int fetch(Image &image, const char *name, uint64_t base, uint64_t room)
{
    int r = surface_firmware_get(name, &image.bytes, &image.size);
    if (r) return r;
    if ((r = qcom_mdt_parse(&image.layout, image.size, fromImage, &image))) return -100 + r;
    // It was made for this memory, and only for it.
    if (image.layout.min_address != base || qcom_mdt_span(&image.layout) > room) return -120;
    return 0;
}
void drop(Image &image)
{
    if (image.bytes) IOFreeData(image.bytes, (image.size + 4095) & ~size_t(4095));
    image.bytes = nullptr;
}
int hand(Image &image, uint32_t id, uint64_t base)
{
    image.headerBytes = (qcom_mdt_metadata_size(&image.layout) + 4095) & ~uint64_t(4095);
    image.header = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMapWriteCombineCache) | static_cast<IOOptionBits>(kIOMemoryMapperNone), image.headerBytes, 4096);
    if (!image.header || image.header->prepare() != kIOReturnSuccess) return -1;               // it stays: the secure world may still look at it
    uint8_t *bytes = static_cast<uint8_t *>(image.header->getBytesNoCopy());
    bzero(bytes, image.headerBytes);
    if (qcom_mdt_metadata(&image.layout, fromImage, &image, bytes, image.headerBytes)) return -2;
    publish();
    IOByteCount run = 0;
    image.headerAt = image.header->getPhysicalSegment(0, &run, kIOMemoryMapperNone);
    if (!image.headerAt || run < image.headerBytes || !share(image.headerAt, image.headerBytes, &image.headerBridge)) return -3;
    const Answer r = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), id, image.headerAt);
    IOLog("Surface audio: header of %u accepted: %lld/%llx (%llu bytes)\n", id, r.error, r.value, image.headerBytes);
    if (r.error || r.value) return -4;
    if (image.layout.relocatable) {
        const Answer m = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP, 3, id, base, qcom_mdt_span(&image.layout));
        if (m.error || m.value) {
            IOLog("Surface audio: memory of %u refused: %lld/%llx\n", id, m.error, m.value);
            return -5;
        }
    }
    return 0;
}
int place(const Image &image, uint64_t base, uint64_t room)
{
    Window to;
    if (!to.open(base, room, kIOMapWriteCombineCache)) return -6;
    int r = 0;
    for (unsigned i = 0; i < image.layout.count && !r; ++i) {
        const QcomMdtSegment &s = image.layout.segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (s.file_size > s.memory_size || s.file_offset > image.size || s.file_size > image.size - s.file_offset || qcom_mdt_place(&image.layout, i, base, room, &at) ||
            at > room || s.memory_size > room - at) { r = -7; break; }
        uint8_t *target = const_cast<uint8_t *>(to.at) + at;
        memcpy(target, image.bytes + s.file_offset, s.file_size);
        bzero(target + s.file_size, s.memory_size - s.file_size);
        IOSleep(1);
    }
    publish();
    to.close();                                             // from the next call on this memory is the processor's
    return r;
}
int go(uint32_t id, uint64_t base, uint64_t bytes)
{
    uint64_t handle = 0;
    if (!share(base, bytes, &handle)) return -8;
    const Answer r = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_AND_RESET, 1, id);
    unshare(&handle);
    IOLog("Surface audio: %u checked and started: %lld/%llx\n", id, r.error, r.value);
    return r.error || r.value ? -9 : 0;
}

// ---- messages ---------------------------------------------------------------------------------------------------------------------------
void routerState(void *, QcomGlinkChannel *, int up)
{
    g->routerUp = up;
    g->count = 0;
    g->flow.count = 0;                                      // whoever waited for an answer is gone with the channel
    g->names.hello_sent = g->names.hello_received = 0;
    g->names.remote_count = 0;
    g->names.remote_node = QCOM_QRTR_NODE_BROADCAST;
    if (!up) g->sensors.port = 0;
    if (up) qcom_qrtr_start(&g->names);
}
int routerOut(void *, const uint8_t *bytes, uint32_t length)     // called while a message is being read: only kept here
{
    if (g->count == 16 || length > sizeof(g->waiting[0].bytes)) { ++g->lost; return -1; }
    auto &w = g->waiting[(g->first + g->count++) % 16];
    memcpy(w.bytes, bytes, length);
    w.length = length;
    return 0;
}
// A sender that asks whether it may go on is answered here (SurfaceRouterFlow.h); two places of the queue stay free for others.
void flowTurn() { g->flow.turn(g->names.local_node, [](const uint8_t *bytes, uint32_t length) { return g->count < 14 ? routerOut(nullptr, bytes, length) : -1; }); }
void routerIn(void *, QcomGlinkChannel *, const uint8_t *bytes, uint32_t length)
{
    g->flow.seen(bytes, length);
    (void)qcom_qrtr_receive(&g->names, bytes, length);
    flowTurn();
}
// The processor's audio part does not start before somebody has told it which of its parts offers which service (Linux's pd-mapper).
void whereIs(void *, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *bytes, uint32_t length)
{
    static const char *const audio[] = {"avs/audio", nullptr};
    static const QcomPdDomain parts[] = {{"msm/adsp/audio_pd", 74, audio}, {"msm/adsp/root_pd", 74, nullptr}, {"msm/adsp/sensor_pd", 74, nullptr}};
    uint8_t answer[480];
    ++g->asked;
    const uint32_t n = qcom_servloc_answer(parts, 3, bytes, length, answer, sizeof(answer));
    if (n && !qcom_qrtr_send_data(q, port, node, from, answer, n)) ++g->answered;
}
void packetState(void *, QcomGlinkChannel *, int up) { g->packetsUp = up; }
bool soundAnswer(const uint8_t *bytes, uint32_t length);
void packetIn(void *, QcomGlinkChannel *, const uint8_t *bytes, uint32_t length)
{
    (void)gpr_spf_receive(&g->framework, bytes, length);
    if (soundAnswer(bytes, length)) return;                 // a period of the sound device was played: not an answer anybody waits for
    if (length > sizeof(g->answer)) return;
    memcpy(g->answer, bytes, length);
    g->answerBytes = length;
}
// ---- the sensors (switch sens, 2026-12-29) -----------------------------------------------------------------------------------------------
// The motion and the light sensor hang on this processor, and it finds them only after this side has served it the machine's sensor
// settings and a register it can write: SurfaceSensorFiles.h, over the channel "fastrpcglink-apps-dsp" of the same link. The sensors'
// values then come through its sensor service on the router link: SurfaceSensorData.h. All of it happens in turn(), a step at a time.
//   - The settings are the owner's own drivers' (sensors.pak in the firmware image, tools/fetch-wireless-fw.py). Which of them count depends on the
//     chip's number, and the number in Windows's file is another chip's: the running chip's is read from the firmware's shared memory
//     (item 137, Linux's socinfo.c). surface-soc=<number> names another.
//   - The calls' buffers are 512 KiB of the region the memory map keeps for the AV1 encoder's firmware, in front of the sound buffer and for
//     the same reasons (see kLowPlaces); the processor reaches them under streams of its own, which pass through as the sound's do.
//   - What the processor writes is kept on partition 4 of the system disk, 1.5 GiB in, 1 MiB at most, five seconds after it has stopped writing
//     and never while sound plays. Omarchy found on the Laptop 8 that the sensors are looked for as the processor starts, with the
//     register of the time before: so the first start may bring only the register, and the second the sensors. A register that has brought no
//     sensor in three starts is not used again.
//   - The sensor part's end takes the processor and the sound with it, so nothing is tried twice in one start.
struct Sensors {
    surfaceSensorFiles::Store store;
    surfaceSensorFiles::Session session;
    surfaceSensors::Streams streams;
    Window arena;
    QcomGlinkChannel *channel;
    uint8_t channelStore[8 * 256];
    uint8_t *settings, *kept;
    size_t settingsBytes;
    uint32_t key, saved, keptBytes, keptDone, barren, loaded;
    uint64_t served;
    bool judged, again, later;
    char number[16], version[16];
};
constexpr uint64_t kSensorPlace = 0x92870000;               // 512 KiB, up to the sound buffer at 0x928f0000
constexpr uint32_t kKeptBytes = 1u << 20;
volatile int gSensorRest;                                   // the system sleeps, or is about to
volatile uint64_t gSideAsked;                               // when somebody last wanted to know which side is up
volatile int gSide = -1;                                    // surfaceSensors::Side; -1 without the sensors
int gAutoTurn = 1;                                          // kern.surface_autoturn: 0 off, 1 on, 2 on with left and right the other way round
int gTurnLock;                                              // kern.surface_turn_lock: 1 the picture stays as it is

void sensorsSay(const char *what, const char *name, int64_t a, int64_t b) { IOLog("Surface sensors: files: %s %s (%lld %lld)\n", what, name, a, b); }
bool serves() { return g && g->served && g->served->session.stage != surfaceSensorFiles::Off && g->served->session.stage != surfaceSensorFiles::Over; }
bool letThrough(uint32_t stream, uint32_t ignored, int context);
bool usable(const Window &memory, uint32_t bytes);
bool playing();                                             // sound is on its way out

void sensorsPrepare()                                       // before the processor starts; what is missing leaves the sensors out and nothing else
{
    using namespace surfaceSensorFiles;
    Sensors *s = static_cast<Sensors *>(IOMallocZero(sizeof(Sensors)));
    if (!s) return;
    s->store.memory = {[](size_t n) { return IOMallocData(n); }, [](void *p, size_t n) { IOFreeData(p, n); }};
    const int got = surface_firmware_get("sensors.pak", &s->settings, &s->settingsBytes);
    const int files = got ? 0 : s->store.unpack(s->settings, s->settingsBytes, false);
    QcomSmemPartition common;
    uint32_t at = 0, bytes = 0, chip = 0, version = 0;
    if (!qcom_smem_partition(&g->memory, 0xfffe, 0xfffe, &common) && !qcom_smem_find(&g->memory, &common, 137, &at, &bytes) && bytes >= 12) {
        chip = qcom_smem_read32(&g->memory, at + 4);
        version = qcom_smem_read32(&g->memory, at + 8);
    }
    unsigned other = 0;
    if (PE_parse_boot_argn("surface-soc", &other, sizeof(other)) && other) chip = other;
    IOLog("Surface sensors: settings: %d, %lu bytes, %d files; chip %u, version %u.%u (item of %u bytes)\n", got, s->settingsBytes, files, chip, version >> 16, version & 0xffff, bytes);
    bool fit = !got && files > 0 && chip && chip < 100000;
    for (uint64_t page = kSensorPlace; fit && page < kSensorPlace + kArena; page += 4096) fit = !pmap_valid_page(static_cast<ppnum_t>(page >> 12));
    fit = fit && s->arena.open(kSensorPlace, kArena, kIOMapWriteCombineCache) && usable(s->arena, kArena);
    if (fit) {
        const int n = snprintf(s->number, sizeof(s->number), "%u\r\n", chip), v = snprintf(s->version, sizeof(s->version), "%u.%u\r\n", version >> 16, version & 0xffff);
        fit = s->store.fixed("sys/devices/soc0/soc_id", reinterpret_cast<const uint8_t *>(s->number), static_cast<uint32_t>(n)) &&
              s->store.fixed("sys/devices/soc0/revision", reinterpret_cast<const uint8_t *>(s->version), static_cast<uint32_t>(v)) &&
              letThrough(0x1003, 0x80, -1) && letThrough(0x1063, 0x20, -1);
    }
    if (!fit) {
        IOLog("Surface sensors: left out: not everything they need is there\n");
        s->arena.close();
        if (s->settings) IOFreeData(s->settings, (s->settingsBytes + 4095) & ~size_t(4095));
        IOFree(s, sizeof(Sensors));
        return;
    }
    s->key = Store::sum(s->settings, s->settingsBytes) ^ chip * 0x9e3779b1u ^ version;
    uint8_t *kept = static_cast<uint8_t *>(IOMallocData(kKeptBytes));
    if (kept && yogaUsbSensorsRead(0, kept, 1) && !memcmp(kept, kMark, 8) && get32(kept + 8) == s->key && get32(kept + 16) <= kKeptBytes - Store::kHead) {
        const uint32_t whole = (get32(kept + 16) + Store::kHead + 4095) / 4096;
        bool read = true;
        for (uint32_t block = 0; read && block < whole; block += 16) read = yogaUsbSensorsRead(block, kept + block * 4096ul, whole - block < 16 ? whole - block : 16);
        s->barren = kept[24];
        const int n = read && s->barren < 3 ? s->store.unpack(kept, kKeptBytes, true) : 0;
        s->loaded = n > 0 ? static_cast<uint32_t>(n) : 0;
        if (!s->loaded) s->barren = 0;
        IOLog("Surface sensors: the register of an earlier start: read %u, %d files, starts without a sensor %u\n", unsigned(read), n, kept[24]);
    }
    if (kept) IOFreeData(kept, kKeptBytes);
    s->saved = s->store.changes;
    s->streams.begin(milliseconds());
    g->served = s;
}
void sensorsKeep(Sensors *s, uint64_t now)                  // a piece at a time, and not while sound plays
{
    using namespace surfaceSensorFiles;
    if (!s->kept) {
        if (!s->again && (s->store.changes == s->saved || now - s->store.changed < 5000)) return;
        s->saved = s->store.changes;
        s->again = false;
        s->kept = static_cast<uint8_t *>(IOMallocData(kKeptBytes));
        s->keptBytes = s->kept ? s->store.pack(s->kept, kKeptBytes, s->key) : 0;
        s->keptDone = 0;
        if (s->keptBytes) {
            s->kept[24] = static_cast<uint8_t>(s->barren);
            bzero(s->kept + s->keptBytes, ((s->keptBytes + 4095) & ~4095u) - s->keptBytes);
        }
    }
    // The first block, with the mark, last: a register that is only partly there is not taken for one.
    const uint32_t blocks = (s->keptBytes + 4095) / 4096, at = s->keptDone + 1;
    bool ok = blocks != 0;
    if (at < blocks) {
        const uint32_t some = blocks - at < 4 ? blocks - at : 4;
        ok = yogaUsbSensorsWrite(at, s->kept + at * 4096ul, some);
        s->keptDone += some;
        if (ok) return;
    }
    ok = ok && yogaUsbSensorsWrite(0, s->kept, 1);
    static unsigned times;
    if (++times <= 10 || !ok) IOLog("Surface sensors: the register, %u bytes, kept for the next start: %s\n", s->keptBytes, ok ? "yes" : "no");
    if (s->kept) IOFreeData(s->kept, kKeptBytes);
    s->kept = nullptr;
}
// What came of the questions and the sensors, in lines of their own: the log cuts a line off at some 330 characters, and build 9366261's
// one long line ended before the part that was new in it.
void sensorsSay(const Sensors *s)
{
    const auto &t = s->streams;
    IOLog("Surface sensors: asked by name %u times: %u answers with a sensor, %u without, others found %x of %u asked; the service replied %u times, sent %u reports; asked as: %s%s\n", t.questions, t.answers, t.empty,
          t.otherThere, t.others, t.replies, t.reports, surfaceSensors::kWays[t.way].name, t.settled ? " (kept: values came)" : "");
    IOLog("Surface sensors: packets and values: light %u %u, colour %u %u, motion %u %u, from others %u; the router: %u packets asked whether to go on, %u answered, %u still owed, %u forgotten\n",
          t.source[surfaceSensors::Light].events, t.source[surfaceSensors::Light].samples, t.source[surfaceSensors::Colour].events, t.source[surfaceSensors::Colour].samples, t.source[surfaceSensors::Motion].events,
          t.source[surfaceSensors::Motion].samples, t.strays, g->flow.asked, g->flow.sent, g->flow.count, g->flow.forgotten);
}
void sensorsTurn()
{
    Sensors *s = g->served;
    const uint64_t now = milliseconds();
    s->session.turn(now, [](void *, const uint8_t *bytes, uint32_t length) { return qcom_glink_send(&g->link, g->served->channel, bytes, length) == QcomGlinkOk; }, nullptr);
    if (s->session.serving() && !s->served) s->served = now;
    const bool rest = __atomic_load_n(&gSensorRest, __ATOMIC_ACQUIRE) != 0;
    const bool motion = !rest && gAutoTurn && !gTurnLock && gSideAsked && now - gSideAsked < 5000;
    if (g->routerUp) s->streams.turn(now, {!rest, motion}, [](uint32_t node, uint32_t port, const uint8_t *bytes, uint32_t length) {
        return g->count < 8 ? qcom_qrtr_send_data(&g->names, surfaceSensors::kDataPort, node, port, bytes, length) : -1;
    });
    if (!motion) s->streams.standing = {};                  // by the time it is wanted again the tablet may stand otherwise
    __atomic_store_n(&gSide, int(s->streams.standing.side), __ATOMIC_RELEASE);
    static uint32_t passed;
    if (s->streams.lights != passed) { passed = s->streams.lights; surface_light_set(s->streams.millilux); }
    // Three minutes after the files are served: did it bring anything?
    if (s->served && !s->judged && now - s->served > 180000) {
        s->judged = true;
        const bool some = s->streams.found(surfaceSensors::Light) || s->streams.found(surfaceSensors::Colour) || s->streams.found(surfaceSensors::Motion);
        const uint32_t was = s->barren;
        s->barren = some ? 0 : was + 1;
        s->again = s->barren != was;
        const auto &f = s->session;
        IOLog("Surface sensors: after three minutes: light %u, colour %u, motion %u; files: %u calls, %u opened, %u not there, %u bytes written, %u renamed, %u calls not served, %s\n", unsigned(s->streams.found(surfaceSensors::Light)),
              unsigned(s->streams.found(surfaceSensors::Colour)), unsigned(s->streams.found(surfaceSensors::Motion)), f.calls, f.opened, f.missing, f.wrote, f.renamed, f.unknown, surfaceSensorFiles::kStages[f.stage]);
        sensorsSay(s);
    }
    if (s->judged && !s->later && now - s->served > 600000) { s->later = true; sensorsSay(s); }      // and once more after ten minutes
    if (s->served && !playing()) sensorsKeep(s, now);
}

bool turn()                                                 // false: the processor has crashed or the link is broken
{
    if (stateBits() & kFatal) return false;
    if (!g->link.rx.data) {
        uint32_t bytes = 0;
        if (volatile uint8_t *in = item(kLinkIn, &bytes)) qcom_glink_set_rx(&g->link, in, bytes);
    }
    if (qcom_glink_poll(&g->link) == QcomGlinkCorrupt || g->link.broken) return false;
    if (g->routerUp) flowTurn();                            // an answer the queue had no room for
    while (g->routerUp && g->count) {
        const auto &w = g->waiting[g->first];
        if (qcom_glink_send(&g->link, g->router, w.bytes, w.length) == QcomGlinkAgain) break;      // no room or no buffer over there yet
        g->first = (g->first + 1) % 16;
        --g->count;
    }
    if (g->served) {
        // While the sensor part reads its settings, thousands of small calls come one after the other, each after the answer to the one before:
        // the link is looked at again at once then, for a millisecond at most, instead of after the caller's rest.
        sensorsTurn();
        for (unsigned n = 0; n < 20 && g->served->session.lively(milliseconds()) && g->served->session.stage == surfaceSensorFiles::Serve; ++n) {
            IODelay(50);
            if (qcom_glink_poll(&g->link) == QcomGlinkCorrupt || g->link.broken) return false;
            sensorsTurn();
        }
    }
    if (g->routerUp) g->sensors.turn(milliseconds(), [](uint32_t node, uint32_t port, const uint8_t *bytes, uint32_t length) {
        return g->count < 8 ? qcom_qrtr_send_data(&g->names, surfaceSensors::kPort, node, port, bytes, length) : -1;     // half the queue stays free for the sound's own messages
    });
    return true;
}
template <typename F> bool until(uint32_t ms, F done)
{
    for (const uint64_t end = milliseconds() + ms; milliseconds() < end;) {
        if (!turn()) return false;
        if (done()) return true;
        IOSleep(2);
    }
    return done();
}
// One request to the audio part and its answer; true if the answer came and belongs to it.
bool request(const uint8_t *bytes, uint32_t length, uint32_t expected, ArAnswer *a)
{
    GprCommand c;
    if (!length || gpr_command_init(&c, bytes, length, expected)) return false;
    g->answerBytes = 0;
    int sent = QcomGlinkAgain;
    if (!until(1000, [&] { return (sent = qcom_glink_send(&g->link, g->packets, bytes, length)) != QcomGlinkAgain; }) || sent != QcomGlinkOk) return false;
    return until(2000, [&] {
        if (!g->answerBytes) return false;
        const bool mine = ar_parse(g->answer, g->answerBytes, a) > 0 && ar_answer_matches(&c, a) != GprUnmatched;
        g->answerBytes = 0;
        return mine;
    });
}

// ---- the way up ---------------------------------------------------------------------------------------------------------------------------
// What the I/O memory unit does with the processor's accesses. true: they go through as they are.
bool passes()
{
    Window unit;
    if (!unit.open(kSmmu, 0x10000, kIOMapInhibitCache | kIOMapReadOnly)) return false;
    const uint32_t control = unit.look(0), id0 = unit.look(0x20), entries = id0 & 0xff;
    int found = -1;
    uint32_t match = 0, action = 0;
    for (uint32_t n = 0; n < entries && found < 0; ++n) {
        const uint32_t m = unit.look(0x800 + 4 * n);
        if (m == 0xffffffffu || !(m >> 31)) continue;
        const uint32_t ignore = m >> 16 & 0x7fff;
        if (((m & 0x7fff) ^ kStream) & ~ignore & 0x7fff) continue;
        found = static_cast<int>(n);
        match = m;
        action = unit.look(0xc00 + 4 * n);
    }
    unit.close();
    const bool off = control & 1, unmatchedFault = control >> 10 & 1;
    const uint32_t kind = action >> 16 & 3;
    const bool open = control != 0xffffffffu && (off || (found < 0 ? !unmatchedFault : kind == 1));
    IOLog("Surface audio: I/O memory unit: control=%x id=%x entries=%u, stream %x: entry %d (%x) action=%x, passes=%u\n", control, id0, entries, kStream, found, match, action, unsigned(open));
    return open;
}

// Boot 15 of 2026-12-22: the unit is on, lets no unknown stream through and has no entry for this processor's stream, so its accesses to
// memory would be refused. Linux, started the same way on this chip (without Qualcomm's hypervisor), gives the processor an entry of its
// own (glymur.dtsi: iommus = <&apps_smmu 0x1000 0x0>). One is made here in the highest free place: this stream exactly, passed through
// untranslated, which is where the firmware's images and the shared memory are. Nothing is written unless the unit looks as it did in
// that boot: on, with stream matching, no entry matching this stream, and a free place. The entry is read back.
// Round 74: also for the streams the processor reads and writes sound buffers under (glymur.dtsi, the audio framework's "dais":
// 0x1001 with bit 7 ignored, 0x1061 with bit 5 ignored); `ignore` is the entry's mask.
// Round 75: with `context` given the entry sends the stream to that translating context (translate()) instead of passing it through.
bool letThrough(uint32_t stream = kStream, uint32_t ignored = 0, int context = -1)
{
    const uint32_t wanted = context < 0 ? 1u << 16 : static_cast<uint32_t>(context);
    Window unit;
    if (!unit.open(kSmmu, 0x10000)) return false;
    const uint32_t control = unit.look(0), id0 = unit.look(0x20), entries = id0 & 0xff;
    int place = -1;
    bool sane = control != 0xffffffffu && !(control & 1) && !(control >> 3 & 1) && (id0 >> 27 & 1) && entries && entries <= 224;   // on, plain entries, matching
    for (uint32_t n = 0; sane && n < entries; ++n) {
        const uint32_t m = unit.look(0x800 + 4 * n);
        if (m == 0xffffffffu) { sane = false; break; }
        if (!(m >> 31)) { place = static_cast<int>(n); continue; }
        const uint32_t ignore = m >> 16 & 0x7fff;
        if (!(((m & 0x7fff) ^ stream) & ~(ignore | ignored) & 0x7fff)) sane = false;         // somebody's entry already covers it
    }
    uint32_t match = 0, action = 0;
    if (sane && place >= 0) {
        unit.write(0xc00 + 4 * static_cast<uint32_t>(place), wanted);                        // pass through, or translated by that context
        unit.write(0x800 + 4 * static_cast<uint32_t>(place), 1u << 31 | ignored << 16 | stream);   // valid, this stream
        match = unit.look(0x800 + 4 * static_cast<uint32_t>(place));
        action = unit.look(0xc00 + 4 * static_cast<uint32_t>(place));
    }
    unit.close();
    const bool made = sane && place >= 0 && match == (1u << 31 | ignored << 16 | stream) && (action & 0x300ff) == wanted;
    IOLog("Surface audio: I/O memory unit: entry for stream %x: place %d of %u, looks right %u, reads back %x %x: %s\n", stream, place, entries, unsigned(sane), match, action,
          made ? "made" : "not made");
    return made;
}

// The unit's stream entries as they stand, read only (round 76): which streams the firmware routed, and whether it lets them pass or
// sends them to a context. These are the words letThrough() has read since round 47; no other register is touched.
void entries()
{
    Window unit;
    if (!unit.open(kSmmu, 0x10000)) return;
    const uint32_t count = unit.look(0x20) & 0xff;
    unsigned valid = 0, passing = 0, sent = 0, refused = 0, shown = 0;
    char line[200];
    size_t used = 0;
    for (uint32_t n = 0; n < count && n < 224; ++n) {
        const uint32_t m = unit.look(0x800 + 4 * n), a = unit.look(0xc00 + 4 * n);
        if (m == 0xffffffffu || !(m >> 31)) continue;
        ++valid;
        const unsigned kind = a >> 16 & 3;
        if (kind == 0) ++sent; else if (kind == 1) ++passing; else ++refused;
        if (shown >= 96) continue;                          // twelve lines at most
        used += static_cast<size_t>(snprintf(line + used, sizeof line - used, " %u:%x/%x>%x", n, m & 0x7fff, m >> 16 & 0x7fff, a & 0x300ff));
        if (++shown % 8 == 0) { IOLog("Surface audio: I/O memory unit: entries:%s\n", line); used = 0; }
    }
    if (used) IOLog("Surface audio: I/O memory unit: entries:%s\n", line);
    IOLog("Surface audio: I/O memory unit: %u entries in use of %u: %u sent to a context, %u let through, %u refused\n", valid, count, sent, passing, refused);
    unit.close();
}

// The sound buffer, translated (round 75). The processor is given a 32-bit address for the buffer, with the stream's number above
// it (Linux's q6apm-dai and UniXNU-sheng do the same), and this machine's kernel memory lies above 4 GiB (porting.toml, memory: the
// window starts at 0x8C0000000; boot 52: no buffer below 4 GiB was to be had). So the buffer's streams do not pass through: they go
// to a context of the unit that translates one address below 4 GiB to the buffer, as Linux's driver for the unit does for every
// device. The tables and the context's registers are made by UniXNU's ArmSmmu4K kit, which the GPU driver uses on this machine's
// other unit. The context is the highest one that no stream entry names and that is off; registers are read and written with the
// fault caught, except the two 64-bit table addresses, which the kit writes after the same context's control word was read and
// written that way. Tables, buffer and context stay for as long as the system runs: the processor may use them.
struct Translated {
    Window unit;
    ArmSmmu4KIo io;
    IOBufferMemoryDescriptor *tables;
    ArmSmmu4KConfig config;
    ArmSmmu4KRange range;
    ArmSmmu4KResult built;
    ArmSmmu4KContextConfig context;
    uint64_t at, page;                                      // the context's registers in the unit; the size of the unit's pages
    unsigned bank;
};
Translated *gTranslated;
// Round 76: both boots with the translated way ended within a tenth of a second of its start and nothing of it reached the log (boots
// 54 and 55). It now writes a line before every step and waits until the line is on the disk, so a next trial names the step.
unsigned gUnitWrites;
void before(const char *what, uint64_t a = 0, uint64_t b = 0)
{
    IOLog("Surface audio: I/O memory unit: next: %s (%llx %llx)\n", what, a, b);
    onDisk();
}
int unitRead32(void *c, size_t at, uint32_t *v) { uint64_t esr = 0; return !yoga_safe_mmio_rd32(reinterpret_cast<volatile uint32_t *>(static_cast<Translated *>(c)->unit.at + at), v, &esr); }
int unitWrite32(void *c, size_t at, uint32_t v)
{
    uint64_t esr = 0;
    ++gUnitWrites;
    before("a word written at, the word", at, v);
    return !yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(static_cast<Translated *>(c)->unit.at + at), v, &esr);
}
int unitRead64(void *c, size_t at, uint64_t *v) { *v = *reinterpret_cast<volatile uint64_t *>(static_cast<Translated *>(c)->unit.at + at); return 0; }
int unitWrite64(void *c, size_t at, uint64_t v)
{
    ++gUnitWrites;
    before("a double word written at, the word", at, v);
    *reinterpret_cast<volatile uint64_t *>(static_cast<Translated *>(c)->unit.at + at) = v;
    return 0;
}
int unitBarrier(void *) { publish(); return 0; }

// The context that now translates `address` to the `bytes` at `physical`, or -1 with the reason logged and nothing left switched on.
int translate(uint64_t physical, uint32_t bytes, uint32_t address)
{
    constexpr uint32_t kTableBytes = 16384;                 // four tables of 4 KiB; three are used for one piece below 4 GiB
    static const unsigned kWidths[6] = {32, 36, 40, 42, 44, 48};
    if (gTranslated) return -1;                             // once a boot
    Window first;
    if (!first.open(kSmmu, 0x10000)) return -1;
    const uint32_t control = first.look(0), id0 = first.look(0x20), id1 = first.look(0x24), id2 = first.look(0x28);
    first.close();
    const unsigned shift = id1 >> 31 ? 16 : 12, pages = 1u << ((id1 >> 28 & 7) + 1), banks = id1 & 0xff, second = id1 >> 16 & 0xff, entries = id0 & 0xff;
    const unsigned out = (id2 >> 4 & 15) < 6 ? kWidths[id2 >> 4 & 15] : 0;
    const uint64_t whole = 2ull * pages << shift;
    // On, with stream matching and plain entries, first-stage translation with 4 KiB tables, and the buffer within what it puts out.
    const bool sane = control != 0xffffffffu && id1 != 0xffffffffu && id2 != 0xffffffffu && !(control & 1) && !(control >> 3 & 1) && (id0 >> 27 & 1) && (id0 >> 30 & 1) &&
                      (id2 >> 12 & 1) && entries && entries <= 224 && banks && banks <= pages && second < banks && whole <= 0x400000 && out && !((physical + bytes - 1) >> out) &&
                      !(physical & 4095) && !(bytes & 4095) && !(address & 4095);
    before("the whole unit opened; its identification, its size", static_cast<uint64_t>(id1) << 32 | id2, whole);
    Translated *t = sane ? static_cast<Translated *>(IOMallocZero(sizeof(Translated))) : nullptr;
    if (!t || !t->unit.open(kSmmu, whole)) {
        IOLog("Surface audio: I/O memory unit: no translation: control=%x ids %x %x %x, looks right %u\n", control, id0, id1, id2, unsigned(sane));
        if (t) IOFree(t, sizeof(Translated));
        return -1;
    }
    uint32_t named[8] = {};                                  // the contexts that stream entries send their streams to
    bool read = true;
    for (uint32_t n = 0; n < entries; ++n) {
        const uint32_t m = t->unit.look(0x800 + 4 * n), a = t->unit.look(0xc00 + 4 * n);
        if (m == 0xffffffffu || a == 0xffffffffu) { read = false; break; }
        if ((m >> 31) && !(a >> 16 & 3)) named[(a & 0xff) >> 5] |= 1u << (a & 31);
    }
    before("the contexts looked at from the highest; those named by entries, low and high half", static_cast<uint64_t>(named[1]) << 32 | named[0],
           static_cast<uint64_t>(named[3]) << 32 | named[2]);
    int bank = -1;
    for (unsigned b = banks; read && b-- > second;) {
        if (named[b >> 5] >> (b & 31) & 1) continue;
        before("a context's control word read; the context, its place", b, static_cast<uint64_t>(pages + b) << shift);
        const uint32_t on = t->unit.look(static_cast<uint64_t>(pages + b) << shift);
        if (on == 0xffffffffu || (on & 1)) continue;         // not this side's to read, or in use
        bank = static_cast<int>(b);
        break;
    }
    before("tables made for the context", static_cast<uint64_t>(bank));
    IOByteCount run = 0;
    uint64_t tablesAt = 0;
    if (bank >= 0) {
        t->tables = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
            static_cast<IOOptionBits>(kIOMapWriteCombineCache) | static_cast<IOOptionBits>(kIOMemoryMapperNone), kTableBytes, kTableBytes);
        tablesAt = t->tables && t->tables->prepare() == kIOReturnSuccess ? t->tables->getPhysicalSegment(0, &run, kIOMemoryMapperNone) : 0;
    }
    int built = -1, programmed = -1;
    ArmSmmu4KProgramResult result = {};
    if (tablesAt && run >= kTableBytes && !(tablesAt & 4095) && !((tablesAt + kTableBytes - 1) >> out)) {
        uint64_t *tables = static_cast<uint64_t *>(t->tables->getBytesNoCopy());
        bzero(tables, kTableBytes);
        t->config = {32, out, tablesAt, bytes / 4096};
        t->range = {address, physical, bytes, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 2};
        built = static_cast<int>(ArmSmmu4KBuild(&t->config, &t->range, 1, tables, kTableBytes / 4096, &t->built));
        publish();
        if (!built) {
            t->io = {t, static_cast<size_t>(whole), unitRead32, unitRead64, unitWrite32, unitWrite64, unitBarrier};
            t->context = {};
            t->context.lower = &t->config;
            t->context.lower_tables = &t->built;
            t->context.asid = static_cast<unsigned>(bank);
            t->context.coherent_walk = 1;                   // the unit's node is dma-coherent in glymur.dtsi
            t->context.continue_after_fault = 1;            // a fault is recorded and the access ends; nothing waits for a handler
            programmed = static_cast<int>(ArmSmmu4KProgramDisabledContext(&t->io, static_cast<unsigned>(bank), &t->context, 1000, &result));
        }
    }
    IOLog("Surface audio: I/O memory unit: translation: context %d of %u (entries read %u), tables %d (%u pages, %u leaves), context %d (phase %u, %u writes, on %u, fault %x)\n",
          bank, banks, unsigned(read), built, static_cast<unsigned>(t->built.table_pages), static_cast<unsigned>(t->built.leaf_pages), programmed, result.phase, result.writes,
          result.enabled, result.fault_status);
    t->bank = bank < 0 ? 0 : static_cast<unsigned>(bank);
    t->at = result.context_offset;
    t->page = 1ull << shift;
    gTranslated = t;                                        // kept whatever happened: what was written may be in use
    onDisk();
    return !programmed && result.enabled ? bank : -1;
}

// What the translating context recorded: its fault status, the address asked for, the kind of access, and the stream.
void translated(const char *when)
{
    const Translated *t = gTranslated;
    if (!t || !t->at) return;
    IOLog("Surface audio: I/O memory unit %s: context %u: on %x, fault status %x, address %x%08x, access %x, stream %x\n", when, t->bank, t->unit.look(t->at) & 1,
          t->unit.look(t->at + 0x58), t->unit.look(t->at + 0x64), t->unit.look(t->at + 0x60), t->unit.look(t->at + 0x68),
          t->unit.look(t->page + 0x400 + 4 * t->bank));
}

// The unit's global fault registers, read only: status, and the syndrome of the fault it holds (the second word has the stream).
void faults(const char *when)
{
    Window unit;
    if (!unit.open(kSmmu, 0x10000)) return;
    IOLog("Surface audio: I/O memory unit %s: fault status %x, syndrome %x %x %x\n", when, unit.look(0x48), unit.look(0x50), unit.look(0x54), unit.look(0x58));
    unit.close();
}

int start(unsigned level)
{
    if (max_mem > 8ull << 30) {
        // With more than the first 6 GiB in use the kernel may also take free memory outside its window, and this processor's
        // own memory might be in that: so the driver stopped here. That has been every start of the everyday entry since all the
        // memory became its default (build dba8f56): no sound there, unnoticed until the key-2 look asked for its tone and got -1
        // (boot 36, 2026-12-27). Now, with the switch snd: the kernel is asked about each page of the memory the processor is given
        // (its program, its tree, the shared words and the commands); only if one of them is the kernel's does the driver stop.
        // The upstream change that lets the kernel take such memory makes pmap_valid_page true for exactly the pages it has.
        static const struct { uint64_t base, bytes; } kTheirs[] = {{kCode, kCodeBytes}, {kTree, kTreeBytes}, {kSmem, kSmemBytes}, {kCommands, kCommandsBytes}};
        const bool asked = surfaceSwitch("snd", 1) == 1u;      // the default since it ran on the device (build 9acee5b, boot 39: sound with 14 GiB); surface-snd=0 is the old guard
        unsigned taken = 0;
        for (const auto &part : kTheirs)
            for (uint64_t at = part.base; asked && at < part.base + part.bytes; at += 4096) taken += pmap_valid_page(static_cast<ppnum_t>(at >> 12)) ? 1u : 0u;
        IOLog("Surface audio: %llu MiB of memory in use; the processor's own memory asked about: %u, pages of it that are the kernel's: %u\n",
              max_mem >> 20, unsigned(asked), taken);
        if (!asked || taken) return -40;
    }
    if (!g->smem.open(kSmem, kSmemBytes) || !g->mutex.open(kMutex, 0x1000) || !g->bell.open(kIpcc, 0x1000) || !g->aoss.open(kAoss, 0x1000) || !g->rsc.open(kRsc, 0x10000)) return -41;
    g->memory = {g->smem.at, static_cast<uint32_t>(kSmemBytes)};
    const int partition = qcom_smem_partition(&g->memory, QCOM_SMEM_HOST_APPS, kHost, &g->shared);
    static const uint16_t items[] = {kStateIn, kStateOut, kLinkWords, kLinkOut, kLinkIn};
    unsigned there = 0, k = 0;
    if (!partition) for (const uint16_t id : items) there |= unsigned(item(id) != nullptr) << k++;
    g->state.local_pid = 0;
    g->state.remote_pid = kHost;
    uint32_t running = 0;
    if (there & 1) {
        QcomSmp2p view = {};
        view.in = reinterpret_cast<volatile uint32_t *>(item(kStateIn));
        view.remote_pid = kHost;
        const int n = qcom_smp2p_check_in(view.in, 0, kHost) ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
        if (n >= 0) running = qcom_smp2p_in_value(&view, n);
    }
    IOLog("Surface audio: shared memory: partition=%d items=%x state=%x, power mailbox=%x, rail controller=%x\n", partition, there, running, g->aoss.read(0), g->rsc.read(0));
    if (partition) return -42;
    crashReason();
    const bool open = passes();
    const Answer able = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED, 1, kProcessor), ableTree = secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED, 1, kProcessorTree);
    const Answer rule = secure(kInformation, 1, 1, qcom_scm_fn(kMemory, kBridgeOn) & ~(1u << 30));
    IOLog("Surface audio: secure world: processor %lld/%llx, its tree %lld/%llx, memory sharing %lld/%llx\n", able.error, able.value, ableTree.error, ableTree.value, rule.error, rule.value);
    if (level < 2) return 0;
    if (running & (kReady | kHandover)) return -43;         // the firmware left one running; stopping it is a step of its own
    // Level 3 (menu entry sound): this processor gets its entry in the I/O memory unit, see letThrough().
    if (!open && (level < 3 || !letThrough())) return -44;
    faults("before the start");
    int r = fetch(g->tree, "adsp_dtb.elf", kTree, kTreeBytes);
    if (!r) r = fetch(g->code, "adsp.mbn", kCode, kCodeBytes);
    IOLog("Surface audio: firmware: %d, %lu and %lu bytes, %u and %u parts\n", r, g->tree.size, g->code.size, g->tree.layout.count, g->code.layout.count);
    if (r) return -45;

    // The sensors without a switch since 2026-12-31 (builds 2dcf9b2 and a042203: the light, automatic brightness, the picture turning); surface-sens=0 is without them.
    if (surfaceSwitch("sens", 1) == 1u) sensorsPrepare();

    // This side's half of the state words, before the processor looks for it.
    if (!make(kStateOut, QCOM_SMP2P_ITEM_BYTES)) return -46;
    qcom_smp2p_init_out(&g->state, reinterpret_cast<volatile uint32_t *>(item(kStateOut)), 0, kHost);
    (void)qcom_smp2p_add_entry(&g->state, "master-kernel");
    ring(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);

    // The always-on processor is told that this image is about to be loaded.
    qcom_qmp_init(&g->power, reinterpret_cast<volatile uint32_t *>(g->aoss.at), 0x400, [](void *) { ring(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP); }, nullptr);
    for (unsigned t = 0; t < 500 && qcom_qmp_step(&g->power) > 0 && g->power.state != QcomQmpOpen; ++t) IOSleep(5);
    const int opened = g->power.state;
    if (opened == QcomQmpOpen) {
        (void)qcom_qmp_send(&g->power, "{class: image, res: load_state, name: adsp, val: on}");
        for (unsigned t = 0; t < 300 && qcom_qmp_step(&g->power) != QcomQmpOpen; ++t) IOSleep(5);
    }
    IOLog("Surface audio: power mailbox: opened=%d told=%d\n", opened, g->power.state);
    if (g->power.state != QcomQmpOpen) return -47;
    if (!rails()) return -48;
    (void)bus(true);
    onDisk();

    if (!rule.error && rule.value == 1) {
        const Answer on = secure(kMemory, kBridgeOn, 0);
        g->bridges = !on.error && !on.value;
        IOLog("Surface audio: memory sharing on: %lld/%llx\n", on.error, on.value);
        onDisk();
    }
    r = hand(g->tree, kProcessorTree, kTree);
    if (!r) r = place(g->tree, kTree, kTreeBytes);
    if (!r) { onDisk(); r = go(kProcessorTree, kTree, kTreeBytes); }
    if (r) return -50 + r;
    r = hand(g->code, kProcessor, kCode);
    if (!r) r = place(g->code, kCode, kCodeBytes);
    if (!r) {
        IOLog("Surface audio: loaded; next the processor starts\n");
        onDisk();
        r = go(kProcessor, kCode, kCodeBytes);
    }
    if (r) return -70 + r;
    const uint64_t began = milliseconds();
    while (!(stateBits() & (kReady | kFatal)) && milliseconds() - began < 10000) IOSleep(1);
    IOLog("Surface audio: state=%x after %llu ms\n", g->bits, milliseconds() - began);
    // Boot 30: checked and started by the secure world, and no state within five seconds. Two things tell why: whether the processor has made
    // its half of the state words at all (it has not run if not), and whether the I/O memory unit holds a fault of a stream without an entry.
    faults("after the start");
    IOLog("Surface audio: the processor's state words: %s\n", item(kStateIn) ? "there" : "not made");
    unshare(&g->tree.headerBridge);
    unshare(&g->code.headerBridge);
    drop(g->tree);
    drop(g->code);
    if (!(g->bits & kReady) || (g->bits & kFatal)) {
        crashReason();
        (void)secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1, kProcessor);
        (void)secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1, kProcessorTree);
        (void)bus(false);
        return -80;
    }

    // The message link and the two channels on it.
    uint32_t bytes = 0;
    if (!make(kLinkWords, 32) || !make(kLinkOut, 0x4000)) return -81;
    volatile uint32_t *words = reinterpret_cast<volatile uint32_t *>(item(kLinkWords));
    volatile uint8_t *out = item(kLinkOut, &bytes);
    if (!words || !out) return -81;
    const QcomGlinkFifo tx = {&words[1], &words[0], out, bytes}, rx = {&words[3], &words[2], nullptr, 0};
    qcom_glink_init(&g->link, tx, rx, [](void *) { ring(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP); }, nullptr);
    qcom_qrtr_init(&g->names, 1, routerOut, nullptr);
    (void)qcom_qrtr_add_service(&g->names, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, 1, whereIs, nullptr);
    if (surfaceSwitch("peek") & 4) g->sensors.begin(milliseconds());
    if (g->served || surfaceSwitch("peek") & 4) {
        qcom_qrtr_set_service_hook(&g->names, [](void *, QcomQrtr *, uint32_t service, uint32_t instance, uint32_t node, uint32_t port, int added) {
            g->sensors.service(service, instance, node, port, added != 0);
            if (g->served) g->served->streams.service(service, node, port, added != 0, milliseconds());
        }, nullptr);
        qcom_qrtr_set_data_hook(&g->names, [](void *, QcomQrtr *, uint32_t port, uint32_t, uint32_t, const uint8_t *bytes, uint32_t length) {
            if (port == surfaceSensors::kPort) g->sensors.packet(milliseconds(), bytes, length);
            if (port == surfaceSensors::kDataPort && g->served) g->served->streams.packet(milliseconds(), bytes, length);
        }, nullptr);
    }
    gpr_spf_init(&g->framework, 0x2001, 40);
    static const QcomGlinkClient routerClient = {routerState, routerIn}, packetClient = {packetState, packetIn};
    g->router = qcom_glink_channel(&g->link, "IPCRTR", 1200, 8, g->routerStore, &routerClient, nullptr, 0);
    g->packets = qcom_glink_channel(&g->link, "adsp_apps", 512, 20, g->packetStore, &packetClient, nullptr, 0);
    if (Sensors *s = g->served) {
        static const QcomGlinkClient fileClient = {[](void *, QcomGlinkChannel *, int there) { g->served->session.channel(there != 0, milliseconds()); },
                                                   [](void *, QcomGlinkChannel *, const uint8_t *bytes, uint32_t length) { g->served->session.packet(milliseconds(), bytes, length); }};
        s->session.begin(&s->store, s->arena.at, kSensorPlace, sensorsSay, milliseconds());
        s->channel = qcom_glink_channel(&g->link, "fastrpcglink-apps-dsp", 256, 8, s->channelStore, &fileClient, nullptr, 0);
        if (!s->channel) s->session.stage = surfaceSensorFiles::Over;
    }
    const bool up = until(60000, [] { return g->packetsUp; });
    IOLog("Surface audio: link: version=%u router=%u audio=%u messages=%u/%u where-is=%u/%u lost=%u services=%u other channels: %s\n", g->link.version_agreed, unsigned(g->routerUp),
          unsigned(g->packetsUp), g->link.rx_messages, g->link.tx_messages, g->answered, g->asked, g->lost, g->names.remote_count, g->link.unknown_names);
    if (!up) { crashReason(); return -82; }
    for (unsigned n = 0; n < 40 && g->framework.state != SpfReady; ++n) {
        uint8_t question[GPR_HEADER_BYTES];
        const uint32_t length = gpr_spf_next(&g->framework, question);
        if (length) (void)until(500, [&] { return qcom_glink_send(&g->link, g->packets, question, length) != QcomGlinkAgain; });
        if (!until(500, [] { return g->framework.state == SpfReady; }) && (g->bits & kFatal)) break;
        if (g->framework.state == SpfWaiting) (void)gpr_spf_timeout(&g->framework);
    }
    IOLog("Surface audio: framework: state=%u questions=%u answers=%u status=%u\n", g->framework.state, g->framework.queries, g->framework.answers, g->framework.last_status);
    if (g->framework.state != SpfReady) { crashReason(); return -83; }
    return 1;
}

// surface-audio=4: one look at the two speaker amplifiers (WSA8845 on the SoundWire link, the Surface's device tree: speaker@0,0 and
// @0,1, supplies L15B and L18B). Their supplies are asked for, their control lines are let go, the link's two pins are given to the
// link, the speaker block's own clock and the link's are turned on as Linux does (lpass-wsa-macro.c wsa_swrm_clock: master clock, frame
// counter, link clock with a reset pulse), and the link is asked who answers (surface_swr.c); from each amplifier that does, six
// registers that say what it is are read. Then everything is put back as it was found. Nothing is played and no amplifier is written to.
// Round 68, after boot 40 of 2026-12-23 (the master ran, nobody answered), three things that look was missing:
//  - the link's clock and data leave the chip on the audio block's own pins 10 and 11 (0x07760000, a page a pin), and those have to be
//    given to the link: function 2, 2 mA, slew 1 in bits 12:11 of the same word, a keeper on data. Linux does it through the link's
//    pinctrl state (glymur.dtsi wsa_swr_active; pinctrl-sm8650-lpass-lpi.c, pinctrl-lpass-lpi.c), and yzddmr6/onepluspad-2pro-macos
//    does the same on its device (CaptureHardware.cpp pin()). Without it the master makes frames that never leave the chip.
//  - this machine's ACPI gives the audio codec node (AUCD) two output pins, 204 and 205; only 204 was let go. Both are now.
//  - whether frames run was read at the place of version 1 of the master (surface_swr.h).
// surface-audio=5 (round 70, after both amplifiers answered in boot 44): each amplifier is also set up as after its reset
// (surface_wsa884x.c: Linux's list of settings and the words after it, each read back). Its output stage stays off; the settings
// stay in the amplifier when the link is stopped again, and do nothing there.
// surface-audio=6 (round 74): a test tone, with the path above on and the amplifiers' output stages switched on: one second of a
// quiet 1 kHz from both speakers. The audio processor gets a playback stream and a device that is the speaker block's interface
// (SurfaceTone.h), reads the sound from a buffer of this driver's, and is stopped and closed again. Each step's answer is logged; the
// first that fails ends it, and what was opened is closed. The processor is given a 32-bit address for the buffer, with the stream's
// low four bits above it, as Linux and UniXNU-sheng do, and reaches the buffer under streams of its own. Round 74 asked the kernel
// for a buffer below 4 GiB and let those streams pass through; the kernel's memory on this machine lies above 4 GiB and it had none
// (boot 52). Round 75 translated the streams instead (translate() above): both boots with it ended a tenth of a second after its
// start, the machine restarted and nothing of it was logged (boots 54 and 55).
// Round 76: the buffer is memory below 4 GiB that is not the kernel's: the last 64 KiB of the region the SoC's memory map keeps for
// the video codec's firmware (glymur.dtsi video_mem, 0x92900000 + 0xc00000), which this port never loads and the firmware does not
// start; the audio processor's own image lies in the same block of regions and is written by this driver the same way. Each of its
// pages is read and written with the fault caught and read back before it is used, and the streams pass through as in boot 52,
// which is the way UniXNU-sheng's devices work. The translated way stays for surface-audio=7 and names each of its steps.
// Since round 76 every step up to the start is on the disk before the next one is taken.
bool usable(const Window &memory, uint32_t bytes)
{
    for (uint32_t at = 0; at < bytes; at += 4096) {
        volatile uint32_t *word = reinterpret_cast<volatile uint32_t *>(memory.at + at);
        uint32_t was = 0, now = 0;
        uint64_t esr = 0;
        if (!yoga_safe_mmio_rd32(word, &was, &esr) || !yoga_safe_mmio_wr32(word, ~was, &esr) || !yoga_safe_mmio_rd32(word, &now, &esr) || now != ~was) return false;
        if (!yoga_safe_mmio_wr32(word, was, &esr)) return false;
    }
    return true;
}
// Round 77, after boot 57 (every step answered with status 0 and the three buffers were each taken after 341 or 342 ms, which is
// their length: the processor plays at the right rate; the owner had not listened for it): four seconds instead of one, at
// -20 dBFS instead of -30 (SurfaceTone.h), and `during` is called in the middle of it, for the amplifiers' state while sound runs.
// The playing graph: the device that is the speaker block's interface and the stream that reads from this driver's buffer. Up:
// both opened and set, the buffer made known, both prepared and started, device first. Down: stopped and closed stream first, the
// buffer forgotten; only what was reached is undone. Every answer is logged under `label`; `slow` puts each line on the disk before
// the next step (the tone, where time does not matter).
constexpr uint32_t kGraphPort = 0x2001, kLowBytes = 64 * 1024;
// 2026-12-29: the video firmware is loaded now (SurfaceVideo.cpp) and fills its region to the last page but one, so the buffer lies at the end of
// the region in front of it, which the memory map keeps for the firmware of the AV1 encoder (glymur.dtsi av1_encoder_mem, 0x92200000 + 0x700000);
// nothing here loads that. If that place does not take it, the old one is used, and the video unit then stays off.
constexpr uint64_t kLowPlaces[2] = {0x92200000ull + 0x700000ull - 0x10000ull, 0x92900000ull + 0xc00000ull - 0x10000ull};
uint64_t gLowAt = kLowPlaces[0];
Window gLow;                                                // stays open: the processor may have been told of it
uint8_t gPacket[GPR_MAX_PACKET];
bool gTonePlayed;                                           // the whole tone went through: the path is known to work in this boot
bool gGraphQuiet;                                           // only what fails is logged (the sound device starts and stops often)
struct Graph { bool device, stream, mapped, started; uint32_t handle; };
bool graphStep(const char *label, const char *what, uint32_t length, uint32_t expected, ArAnswer *a)
{
    if (!length) { IOLog("Surface audio: %s: %s: no request made\n", label, what); return false; }
    if (!request(gPacket, length, expected, a)) { IOLog("Surface audio: %s: %s: no answer\n", label, what); return false; }
    const bool done = a->opcode == expected && !a->status;
    if (!done || !gGraphQuiet) IOLog("Surface audio: %s: %s: answer %x, status %d\n", label, what, a->opcode, static_cast<int32_t>(a->status));
    return done;
}
bool graphUp(Graph *graph, const char *label, bool slow, ArAnswer *a, uint32_t *token, uint64_t at, uint32_t bytes)
{
    const ArFormat format = {48000, 16, 2};
    auto step = [&](const char *what, uint32_t length, uint32_t expected) {
        const bool done = graphStep(label, what, length, expected, a);
        if (slow) onDisk();
        return done;
    };
    *graph = {};
    if (!(graph->device = step("device opened", surfaceTone::openDevice(gPacket, sizeof gPacket, kGraphPort, ++*token), GPR_OP_BASIC_RESULT))) return false;
    if (!step("device set", surfaceTone::configDevice(gPacket, sizeof gPacket, kGraphPort, ++*token, &format), GPR_OP_BASIC_RESULT)) return false;
    if (!(graph->stream = step("stream opened", ar_open_playback_stream(gPacket, sizeof gPacket, kGraphPort, ++*token), GPR_OP_BASIC_RESULT))) return false;
    if (!step("stream set", ar_config_playback_stream(gPacket, sizeof gPacket, kGraphPort, ++*token, &format), GPR_OP_BASIC_RESULT)) return false;
    if (!step("stream's input set", ar_config_playback_shmem(gPacket, sizeof gPacket, kGraphPort, ++*token, &format), GPR_OP_BASIC_RESULT)) return false;
    if (!(graph->mapped = step("buffer made known", ar_map(gPacket, sizeof gPacket, kGraphPort, ++*token, at | 1ull << 32, bytes), AR_OP_MEM_MAP_DONE))) return false;
    graph->handle = a->handle;
    if (!step("device prepared", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_PREPARE, AR_SG_SPEAKER), GPR_OP_BASIC_RESULT)) return false;
    if (!step("stream prepared", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_PREPARE, AR_SG_PLAY), GPR_OP_BASIC_RESULT)) return false;
    graph->started = true;                                  // from here on a stop is owed
    if (!graphStep(label, "device started", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_START, AR_SG_SPEAKER), GPR_OP_BASIC_RESULT, a)) return false;
    return graphStep(label, "stream started", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_START, AR_SG_PLAY), GPR_OP_BASIC_RESULT, a);
}
void graphDown(Graph *graph, const char *label, ArAnswer *a, uint32_t *token)
{
    if (graph->started) {
        (void)graphStep(label, "stream stopped", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_STOP, AR_SG_PLAY), GPR_OP_BASIC_RESULT, a);
        (void)graphStep(label, "device stopped", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_STOP, AR_SG_SPEAKER), GPR_OP_BASIC_RESULT, a);
    }
    if (graph->stream) (void)graphStep(label, "stream closed", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_CLOSE, AR_SG_PLAY), GPR_OP_BASIC_RESULT, a);
    if (graph->device) (void)graphStep(label, "device closed", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_CLOSE, AR_SG_SPEAKER), GPR_OP_BASIC_RESULT, a);
    if (graph->mapped) (void)graphStep(label, "buffer forgotten", ar_unmap(gPacket, sizeof gPacket, kGraphPort, ++*token, graph->handle), GPR_OP_BASIC_RESULT, a);
    *graph = {};
}

void tone(ArAnswer *a, uint32_t *token, unsigned level, void (*during)(void *), void *context)
{
    constexpr uint32_t kBytes = kLowBytes;
    constexpr uint32_t kAddress = 0x10000000;               // the translated way: what the processor is told; the unit turns it into the buffer's place
    uint64_t at = 0;
    int16_t *samples = nullptr;
    entries();
    onDisk();
    if (level == 7) {
        IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) | static_cast<IOOptionBits>(kIOMapWriteCombineCache) | static_cast<IOOptionBits>(kIOMemoryMapperNone), kBytes, 16384);
        IOByteCount run = 0;
        const uint64_t real = memory && memory->prepare() == kIOReturnSuccess ? memory->getPhysicalSegment(0, &run, kIOMemoryMapperNone) : 0;
        const int context7 = real && run >= kBytes ? translate(real, kBytes, kAddress) : -1;
        if (context7 >= 0) before("the first stream sent to the context", static_cast<uint64_t>(context7));
        const bool first = context7 >= 0 && letThrough(0x1001, 0x80, context7);
        if (first) before("the second stream sent to the context", static_cast<uint64_t>(context7));
        const bool second = first && letThrough(0x1061, 0x20, context7);
        IOLog("Surface audio: tone: buffer %s (%u bytes in one piece, %s 4 GiB), context %d, stream entries %u %u\n", real ? "there" : "not there", static_cast<unsigned>(run),
              real >> 32 ? "above" : "below", context7, unsigned(first), unsigned(second));
        onDisk();
        if (!first || !second) return;                      // the buffer stays: the unit may have been told of it
        at = kAddress;
        samples = static_cast<int16_t *>(memory->getBytesNoCopy());
    } else {
        bool there = false, fit = false;
        for (const uint64_t place : kLowPlaces) {
            bool kernels = false;
            for (uint64_t page = place; page < place + kBytes; page += 4096) kernels = kernels || pmap_valid_page(static_cast<ppnum_t>(page >> 12));
            if (kernels) continue;
            gLow.close();
            gLowAt = place;
            there = gLow.open(place, kBytes, kIOMapWriteCombineCache);
            fit = there && usable(gLow, kBytes);
            if (fit) break;
        }
        const bool first = fit && letThrough(0x1001, 0x80), second = first && letThrough(0x1061, 0x20);
        IOLog("Surface audio: tone: buffer in memory kept for a firmware that is not loaded, at %llx: opened %u, every page reads and writes %u; stream entries %u %u\n", gLowAt, unsigned(there),
              unsigned(fit), unsigned(first), unsigned(second));
        onDisk();
        if (!first || !second) return;
        at = gLowAt;
        samples = const_cast<int16_t *>(reinterpret_cast<volatile int16_t *>(gLow.at));
        bzero(samples, kBytes);
    }
    uint32_t phase = 0;
    Graph graph = {};
    if (graphUp(&graph, "tone", true, a, token, at, kBytes)) {
        unsigned n = 0;
        for (; n < 12; ++n) {                               // twelve buffers of 16384 frames: four seconds
            surfaceTone::fill(samples, kBytes / 4, &phase);
            if (level >= 9) bzero(samples, kBytes);         // level 9 (round 82, for every day): the same four seconds through the same graph, silent
            publish();
            const uint64_t began = milliseconds();
            if (!request(gPacket, ar_write(gPacket, sizeof gPacket, kGraphPort, ++*token, at | 1ull << 32, graph.handle, kBytes), AR_OP_WRITE_DONE, a) || a->opcode != AR_OP_WRITE_DONE || a->status) {
                IOLog("Surface audio: tone: buffer %u not played: answer %x, status %d\n", n + 1, a->opcode, static_cast<int32_t>(a->status));
                break;
            }
            if (n < 3 || n == 11) IOLog("Surface audio: tone: buffer %u taken after %llu ms\n", n + 1, milliseconds() - began);
            if (n == 5 && during) during(context);
        }
        gTonePlayed = n == 12 && level != 7;
        IOSleep(400);                                       // the last buffer plays out
    }
    onDisk();
    faults("after the tone");
    translated("after the tone");
    graphDown(&graph, "tone", a, token);
    if (stateBits() & kFatal) crashReason();
}

// ---- the sound device for macOS (surface-audio=8, round 78; written before the tone was confirmed audible) ------------------------------------
// macOS gets a sound device from UniXNU-sheng's plug-in for the audio server (hal/ShengAudioPlugIn.c, built unchanged into the
// bundle by tools/build-sound-device.py) and that project's kernel service for it (ShengAudioService.cpp, built unchanged with this
// driver). The service hands the plug-in three pieces of memory this driver owns: a control page, a ring the plug-in writes the
// mixed sound into, and a ring for a microphone (there is none yet: it stays silent and is never marked ready). Volume and mute
// are the plug-in's (it scales what it writes). SurfaceSound.h says how the ring is read.
//
// What this driver does with it: while the audio server plays, the playing graph of the tone is up and a period of 10 ms goes to
// the audio processor each time one is due, into one of eight buffers at the start of the same memory the tone used. The speaker
// path (link, streams, speaker block) stays up from the tone on; the amplifiers' output stages are on only while sound plays.
// Every start is the tone's whole proven sequence (open to start) and every stop its whole way back: nothing is assumed about what
// the audio processor allows in between. A stop waits until what the plug-in had written has been handed over (0.6 s at most), or
// the end of every sound would be cut by the lead the plug-in writes ahead with.
//
// Round 82, after the first boot with sound (boot 59 of 2026-12-23: the tone and macOS's sounds were heard; the owner: noise before
// and after each sound, and after a while nothing until the Sound pane was left and opened again). The log: 22 starts and stops in
// a minute, each start 210 ms long (the amplifiers' output stages alone 190), none failed, none dry.
// - After the audio server's stop the graph and the amplifiers stay up for half a minute, silence going to the processor
//   (surface-audio-linger=<seconds>, 0 to 600; 0: down at once, as before). A sound that follows within it starts at once, with no
//   switching to hear. A sleep takes everything down at once; so does the tone asked for by sysctl.
// - The audio server's start waits until sound really runs (0.8 s at most). It used to return at once, and what the server wrote
//   in the 210 ms of a start was neither played nor cleared: the beginning of every sound was missing.
// - A stop switches the amplifiers' output stages off first and takes the graph down after, so what the graph does as it closes is
//   not heard.
// - Starts and stops beyond the third get a line each (to the fortieth), and the minute's line says more of the plug-in's side, for
//   the silence the owner met: nothing in the log of boot 59 explains it.
struct Speakers { surface_swr_io *link; uint8_t *counters; const surface_swr_port *streams; unsigned amplifiers; };
struct Sound {
    IOBufferMemoryDescriptor *control, *out, *in;
    ShengAudioControl *c;
    int16_t *ring, *inRing;
    volatile uint32_t want;                                 // ShengAudioOutputRunning: the audio server plays
    volatile uint32_t sleeping;                             // the system's sleep is announced (surface_audio_sleep): nothing plays until it is over
    volatile bool running;
    Graph graph;
    uint64_t sent, stopAsked;                               // the sample time after the last period handed over; when the stop was asked (ms)
    uint32_t token[surfaceSound::kSlots];                   // the request each buffer is out with; 0: free
    uint32_t starts, failures, done, refused, leftOut, dry, busy, requests;
    uint32_t linger, kept, unready;                         // ms the graph stays up after a stop; sounds that found it up; starts the audio server did not wait out
    uint32_t ceiling;                                       // the loudest macOS may play, Q15 (SurfaceSound.h)
};
Sound *gSound;
bool playing() { return gSound && gSound->running; }
bool micAnswer(const GprPacket &p);

bool soundAnswer(const uint8_t *bytes, uint32_t length)
{
    Sound *s = gSound;
    GprPacket p;
    if (!s || gpr_decode(bytes, length, &p) != GprOk || !p.token) return false;
    for (unsigned i = 0; i < surfaceSound::kSlots; ++i) {
        if (s->token[i] != p.token) continue;
        s->token[i] = 0;
        uint32_t status = 1;                                // anything but "played" for this request is a refusal
        if (p.opcode == AR_OP_WRITE_DONE && p.payload_bytes >= 16) memcpy(&status, p.payload + 12, 4);
        if (status) ++s->refused; else ++s->done;
        return true;
    }
    return micAnswer(p);
}

Sound *soundSetup()
{
    constexpr size_t kPage = 4096;
    auto pages = [](size_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); };
    const size_t outBytes = pages(size_t(SHENG_AUDIO_RING_FRAMES) * SHENG_AUDIO_OUT_CHANNELS * 2), inBytes = pages(size_t(SHENG_AUDIO_RING_FRAMES) * SHENG_AUDIO_IN_CHANNELS * 2);
    const IOOptionBits shared = static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
    Sound *s = static_cast<Sound *>(IOMallocZero(sizeof(Sound)));
    if (!s) return nullptr;
    s->control = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, kPage, kPage);
    s->out = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, outBytes, kPage);
    s->in = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, inBytes, kPage);
    if (!s->control || !s->out || !s->in) return nullptr;   // what was made stays: nothing else has seen it
    s->c = static_cast<ShengAudioControl *>(s->control->getBytesNoCopy());
    s->ring = static_cast<int16_t *>(s->out->getBytesNoCopy());
    s->inRing = static_cast<int16_t *>(s->in->getBytesNoCopy());
    bzero(s->c, kPage);
    bzero(s->ring, outBytes);
    bzero(s->in->getBytesNoCopy(), inBytes);
    // How far ahead of its time the plug-in writes a frame. UniXNU-sheng uses 300 ms on macOS (the audio server's cycles come late);
    // surface-audio-lead=<ms> changes it, between 80 and 600.
    // Round 82: 30 ms. The audio server of boot 59 never saw the 300 (see SurfaceSound.h): it used the plug-in's three periods, and
    // that is what was heard. Now both say the same, whenever the plug-in connects.
    unsigned leadMs = 30;
    PE_parse_boot_argn("surface-audio-lead", &leadMs, sizeof(leadMs));
    if (leadMs < 30) leadMs = 30;
    if (leadMs > 600) leadMs = 600;
    unsigned lingerS = 30;
    PE_parse_boot_argn("surface-audio-linger", &lingerS, sizeof(lingerS));
    s->linger = (lingerS > 600 ? 600 : lingerS) * 1000;
    unsigned most = surfaceSound::kCeilingPercent;
    PE_parse_boot_argn("surface-audio-max", &most, sizeof(most));
    s->ceiling = surfaceSound::ceilingQ15(most);
    mach_timebase_info_data_t base = {};
    clock_timebase_info(&base);
    ShengAudioControl *c = s->c;
    c->rate = SHENG_AUDIO_RATE; c->out_channels = SHENG_AUDIO_OUT_CHANNELS; c->in_channels = SHENG_AUDIO_IN_CHANNELS;
    c->period_frames = surfaceSound::kPeriod; c->ring_frames = SHENG_AUDIO_RING_FRAMES;
    c->lead_frames = leadMs * (SHENG_AUDIO_RATE / 1000);
    c->in_lead_frames = surfaceSound::kPeriod;                // what the plug-in says before it has this page, so that the audio server hears one number (SurfaceSound.h)
    c->zero_period_frames = SHENG_AUDIO_RING_FRAMES;       // as it ran in boot 59 (UniXNU-sheng's choice on macOS for a lead above 4096 frames)
    c->ticks_per_frame_q32 = surfaceSound::ticksPerFrameQ32(base.numer, base.denom);
    const uint64_t anchored = mach_absolute_time();
    c->out_anchor_host = anchored;
    c->in_anchor_host = anchored;
    c->volume_gain_q24 = 1u << 24;
    ShengAudioDiag *notes = reinterpret_cast<ShengAudioDiag *>(reinterpret_cast<uint8_t *>(c) + SHENG_AUDIO_DIAG_OFFSET);
    notes->behind_min = 0x7fffffff;                          // no read of the input ring yet (the microphones, below)
    c->version = SHENG_AUDIO_VERSION;
    c->magic = SHENG_AUDIO_MAGIC;                           // last: the page is complete
    return c->ticks_per_frame_q32 ? s : nullptr;
}
bool soundPublish()
{
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (handle) native_audio_service_static_init();
    const bool ready = handle && OSMetaClass::postModLoad(handle) == kOSReturnSuccess;
    if (ready) sheng_audio_service_start();
    return ready && native_audio_service[0] == 1;
}

void amplifiers(const Speakers *r, int on, bool say)
{
    for (unsigned i = 0; i < r->amplifiers; ++i) {
        surface_wsa_stage out = {};
        const int stage = surface_wsa_output(r->link, r->counters, r->streams[i].device, on, on ? 50 : 0, &out);
        if (say || stage) IOLog("Surface audio: sound: amplifier %u output %s: %d, switch %02x state %02x status %02x errors %02x\n", r->streams[i].device, on ? "on" : "off", stage,
                                out.switch_word, out.state, out.status, out.errors);
    }
}
// One buffer to the audio processor, not waited for: its answer frees the buffer (soundAnswer).
bool soundSend(Sound *s, uint32_t *token, unsigned slot)
{
    const uint32_t length = ar_write(gPacket, sizeof gPacket, kGraphPort, ++*token, (gLowAt + slot * surfaceSound::kSlotBytes) | 1ull << 32, s->graph.handle, surfaceSound::kPeriodBytes);
    if (!length || qcom_glink_send(&g->link, g->packets, gPacket, length) != QcomGlinkOk) return false;
    s->token[slot] = *token;
    return true;
}
int16_t *soundBuffer(unsigned slot) { return const_cast<int16_t *>(reinterpret_cast<volatile int16_t *>(gLow.at + slot * surfaceSound::kSlotBytes)); }

// ---- the microphones (round 84) -------------------------------------------------------------------------------------------------------
// Two digital microphones on the audio block's microphone part (surface_va.h), heard through the audio processor: a device that
// reads that part's interface and a stream that fills this driver's buffers (UniXNU-sheng's requests; SurfaceTone.h for the
// interface), four buffers of a period each in the low memory behind the eight sound plays from, under the mapping sound made.
// What comes back goes into the plug-in's input ring (SurfaceSound.h for where).
// When: the plug-in asks for the microphone at every start of sound, whether anybody records or not, so that request is not what
// is followed. While somebody records, the audio server reads the input ring every cycle, and the plug-in notes each read in its
// page of counts (reads that found nothing, and how far behind now it read); those notes are watched: reads that go on for a
// tenth of a second start the microphones, three seconds without one stop them. kern.surface_mic (surface_audio_ctl.c) changes
// that: 0 never, 1 so (the start), 2 whenever sound plays. Only while sound's graph is up (the audio server starts both together),
// and down before it. Three failed starts in a boot and it is left alone. Nothing of what is heard is logged: counts, and the
// largest sample of each microphone.
extern "C" int surface_rail_on(const char *name, unsigned millivolt);
constexpr uint64_t kMicPins = 0x07760000ull + 6ull * 0x1000ull;     // the audio block's pins 6 (their clock) and 7 (their data)
constexpr uint32_t kMicPinBits = 0x3ffu;                    // function 1 (bits 5:2), the current (8:6: 2 mA more a step, from 2), the clock driven (9), a pull (1:0)
// Round 86: the owner hears a hiss in what is recorded, and build bd6694d's log shows it: no gap, no period lost, a floor of about 500
// of 32768. What this driver chooses itself are the pins and the microphones' clock; 0 is how rounds 84 and 85 had them. The
// Zenbook A16's Windows driver (snapdragon-hackintosh's record) drives the clock pin with 4 mA and pulls the data down.
// kern.surface_mic_setting chooses one; kern.surface_sound_check=2 measures them all in one go. Measured on the machine (build e08db67): the hiss is
// theirs, 299 and 202 in setting 1, 274 and 189 in setting 3, the least of the five, which is the start since round 87.
struct MicSetting { uint8_t strength, pull, divider; const char *name; };
constexpr MicSetting kMicSettings[] = {{3, 0, 2, "8 mA, no pull, 2.4 MHz"}, {1, 1, 2, "4 mA, data pulled down, 2.4 MHz"}, {1, 1, 0, "4 mA, data pulled down, 4.8 MHz"},
                                       {1, 1, 1, "4 mA, data pulled down, 3.2 MHz"}, {0, 1, 2, "2 mA, data pulled down, 2.4 MHz"}};
constexpr unsigned kMicSettingCount = sizeof kMicSettings / sizeof kMicSettings[0];
constexpr uint32_t kMicQuietFrames = 3840;                  // the first 80 ms of a start are silence: the filters settle (the first period reached full scale)
constexpr int32_t kUnread = 0x7fffffff;
struct Mic {
    bool up, device, stream, started, path, pinned, fresh, railAsked, told;
    uint8_t slot[surfaceSound::kCapSlots];                  // 0 free, 1 out with the processor, 2 filled
    uint32_t token[surfaceSound::kCapSlots], bytes[surfaceSound::kCapSlots], order[surfaceSound::kCapSlots];
    uint32_t asked;
    uint64_t next;                                          // the sample time after the last frame stored
    uint32_t starts, failures, periods, refused, moved, shorts, busy, empty;
    int32_t peak[2];
    uint64_t began, lastPeriod, lastRead, readSince, idle, retry;
    uint32_t misses, reads;
    int32_t behindLeast, behindMost;
    uint32_t pinWas[4];
    int rail, gain;
    uint32_t hush;                                          // frames still to be silenced
    surfaceSound::Denoise *clean;                           // takes the hiss out; made at the first start, kept
};
Mic gMic;
Window gMicBlock, gMicPinWindow;
volatile int32_t gMicMode = 1, gMicGain = 24, gMicSetting = 3, gMicQuiet = 1;
ShengAudioDiag *soundNotes(Sound *s) { return reinterpret_cast<ShengAudioDiag *>(reinterpret_cast<uint8_t *>(s->c) + SHENG_AUDIO_DIAG_OFFSET); }
uint32_t micRead(void *, uint32_t at) { return gMicBlock.read(at); }
void micWrite(void *, uint32_t at, uint32_t v) { gMicBlock.write(at, v); }
void micNap(void *, uint32_t ms) { IOSleep(ms); }
const surface_va_io kMicBlock = {nullptr, micRead, micWrite, micNap};
void soundFeed(Sound *s, uint32_t *token);
void checkNote(const int16_t *both, uint32_t frames);         // the check of the start, below: the largest sample of a period

// The answer to a buffer that was out: filled, or refused. Every other "buffer filled" is one of a stop's, which nobody waits for.
bool micAnswer(const GprPacket &p)
{
    Mic &m = gMic;
    for (unsigned i = 0; i < surfaceSound::kCapSlots; ++i) {
        if (m.slot[i] != 1 || m.token[i] != p.token) continue;
        uint32_t status = 1, bytes = 0;
        if (p.opcode == AR_OP_READ_DONE && p.payload_bytes >= 20) { memcpy(&status, p.payload, 4); memcpy(&bytes, p.payload + 16, 4); }
        m.token[i] = 0;
        if (status || bytes > surfaceSound::kCapBytes) { m.slot[i] = 0; ++m.refused; }
        else { m.slot[i] = 2; m.bytes[i] = bytes; }
        return true;
    }
    return p.opcode == AR_OP_READ_DONE;
}
// One empty buffer to the processor, not waited for: its answer marks it filled (soundAnswer).
bool micAsk(Sound *s, uint32_t *token, unsigned i)
{
    using namespace surfaceSound;
    const uint32_t length = ar_read(gPacket, sizeof gPacket, kGraphPort, ++*token, (gLowAt + (kSlots + i) * kSlotBytes) | 1ull << 32, s->graph.handle, kCapBytes);
    if (!length || qcom_glink_send(&g->link, g->packets, gPacket, length) != QcomGlinkOk) return false;
    gMic.token[i] = *token;
    gMic.slot[i] = 1;
    gMic.order[i] = ++gMic.asked;
    return true;
}
bool micStep(Sound *s, uint32_t *token, const char *what, uint32_t length, uint32_t expected, ArAnswer *a)
{
    const bool done = graphStep("microphones", what, length, expected, a);
    if (s->running) soundFeed(s, token);                    // sound goes on meanwhile
    return done;
}
void micDown(Sound *s, ArAnswer *a, uint32_t *token, const char *why)
{
    Mic &m = gMic;
    const bool say = m.starts <= 3 || m.failures;
    __atomic_and_fetch(&s->c->state, ~static_cast<uint32_t>(ShengAudioInputRunning | ShengAudioInputReady), __ATOMIC_ACQ_REL);
    gGraphQuiet = !say;
    // The buffers still out come back while these are answered, and are dropped (their slots stay marked until the end).
    if (m.started) {
        (void)micStep(s, token, "stream stopped", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_STOP, AR_SG_CAPTURE), GPR_OP_BASIC_RESULT, a);
        (void)micStep(s, token, "device stopped", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_STOP, AR_SG_MIC), GPR_OP_BASIC_RESULT, a);
    }
    if (m.stream) (void)micStep(s, token, "stream closed", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_CLOSE, AR_SG_CAPTURE), GPR_OP_BASIC_RESULT, a);
    if (m.device) (void)micStep(s, token, "device closed", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_CLOSE, AR_SG_MIC), GPR_OP_BASIC_RESULT, a);
    gGraphQuiet = false;
    surface_va_words now = {};
    int off = 0;
    if (m.path) off = surface_va_off(&kMicBlock, &now);
    if (m.pinned) for (unsigned i = 0; i < 2; ++i) {         // the pins as they were
        gMicPinWindow.write(i * 0x1000 + 4, m.pinWas[2 * i + 1] & 2u);
        gMicPinWindow.write(i * 0x1000, m.pinWas[2 * i]);
    }
    if (say || off) IOLog("Surface audio: microphones: stop %u (%s): %u periods stored, %u placed afresh, %u short, %u empty, %u refused, link busy %u; largest samples %d %d; part off %d (%x %x %x)\n", m.starts,
                          why, m.periods, m.moved, m.shorts, m.empty, m.refused, m.busy, m.peak[0], m.peak[1], off, now.pair, now.path[0], now.path[1]);
    gMicBlock.close();
    gMicPinWindow.close();
    m.up = m.device = m.stream = m.started = m.path = m.pinned = false;
    memset(m.slot, 0, sizeof m.slot);
    memset(m.token, 0, sizeof m.token);
    m.idle = 0;
    m.lastRead = m.readSince = 0;                           // whoever still reads has to be seen reading again
}
bool micStart(Sound *s, ArAnswer *a, uint32_t *token)
{
    using namespace surfaceSound;
    Mic &m = gMic;
    const bool say = m.starts < 3;
    const uint64_t began = milliseconds();
    const ArFormat format = {48000, 16, kCapChannels};
    const MicSetting &set = kMicSettings[static_cast<uint32_t>(__atomic_load_n(&gMicSetting, __ATOMIC_ACQUIRE)) % kMicSettingCount];
    ++m.starts;
    m.hush = kMicQuietFrames;
    if (!m.clean && (m.clean = static_cast<Denoise *>(IOMallocZero(sizeof(Denoise)))) != nullptr) m.clean->prepare();
    if (m.clean) m.clean->reset();
    if (!m.railAsked) { m.railAsked = true; m.rail = surface_rail_on("L1B_E0", 1800); }     // their supply; stays on
    surface_va_words now = {};
    int path = -9;
    bool ok = gMicBlock.open(kFrameBlock, 0x1000) && gMicPinWindow.open(kMicPins, 0x2000);
    if (ok) {
        for (unsigned i = 0; i < 2; ++i) { m.pinWas[2 * i] = gMicPinWindow.read(i * 0x1000); m.pinWas[2 * i + 1] = gMicPinWindow.read(i * 0x1000 + 4); }
        gMicPinWindow.write(4, 2);
        gMicPinWindow.write(0, (m.pinWas[0] & ~kMicPinBits) | 1u << 9 | static_cast<uint32_t>(set.strength) << 6 | 1u << 2);
        gMicPinWindow.write(0x1000, (m.pinWas[2] & ~kMicPinBits) | static_cast<uint32_t>(set.strength) << 6 | 1u << 2 | set.pull);
        m.pinned = true;
        m.gain = __atomic_load_n(&gMicGain, __ATOMIC_ACQUIRE);
        path = surface_va_on(&kMicBlock, m.gain, set.divider, &now);
        m.path = path == 0;
        ok = m.path;
        if (s->running) soundFeed(s, token);
    }
    if (say || !ok) IOLog("Surface audio: microphones: start %u: supply %d, pins %x/%x %x/%x now %x %x, part %d at %d dB (clock %x, their clock %x, inputs %x %x, paths %x %x)\n", m.starts, m.rail,
                          m.pinWas[0], m.pinWas[1], m.pinWas[2], m.pinWas[3], m.pinned ? gMicPinWindow.read(0) : 0, m.pinned ? gMicPinWindow.read(0x1000) : 0, path, m.gain, now.clock, now.pair,
                          now.mux[0], now.mux[1], now.path[0], now.path[1]);
    gGraphQuiet = !say;
    ok = ok && (m.device = micStep(s, token, "device opened", ar_open_mic_device(gPacket, sizeof gPacket, kGraphPort, ++*token), GPR_OP_BASIC_RESULT, a));
    ok = ok && micStep(s, token, "device set", surfaceTone::configMic(gPacket, sizeof gPacket, kGraphPort, ++*token, &format), GPR_OP_BASIC_RESULT, a);
    ok = ok && (m.stream = micStep(s, token, "stream opened", ar_open_capture_stream(gPacket, sizeof gPacket, kGraphPort, ++*token), GPR_OP_BASIC_RESULT, a));
    ok = ok && micStep(s, token, "stream set", ar_config_capture_stream(gPacket, sizeof gPacket, kGraphPort, ++*token, &format), GPR_OP_BASIC_RESULT, a);
    ok = ok && micStep(s, token, "device prepared", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_PREPARE, AR_SG_MIC), GPR_OP_BASIC_RESULT, a);
    ok = ok && micStep(s, token, "stream prepared", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_PREPARE, AR_SG_CAPTURE), GPR_OP_BASIC_RESULT, a);
    if (ok) {
        m.started = true;                                   // from here on a stop is owed
        ok = micStep(s, token, "device started", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_START, AR_SG_MIC), GPR_OP_BASIC_RESULT, a);
        ok = ok && micStep(s, token, "stream started", ar_graph_command(gPacket, sizeof gPacket, kGraphPort, ++*token, AR_OP_GRAPH_START, AR_SG_CAPTURE), GPR_OP_BASIC_RESULT, a);
    }
    gGraphQuiet = false;
    m.asked = 0;
    for (unsigned i = 0; ok && i < kCapSlots; ++i) ok = micAsk(s, token, i);
    if (!ok) {
        ++m.failures;
        IOLog("Surface audio: microphones: start %u failed after %llu ms; %u failures so far%s\n", m.starts, milliseconds() - began, m.failures, m.failures >= 3 ? ": left alone from now on" : "");
        micDown(s, a, token, "the start failed");
        m.retry = milliseconds() + 2000;
        return false;
    }
    m.up = true;
    m.fresh = true;
    m.told = false;
    m.periods = m.moved = m.shorts = m.empty = m.refused = m.busy = 0;
    m.peak[0] = m.peak[1] = 0;
    m.reads = 0;
    m.behindLeast = m.behindMost = 0;
    m.began = m.lastPeriod = milliseconds();
    __atomic_or_fetch(&s->c->state, ShengAudioInputRunning | ShengAudioInputReady, __ATOMIC_ACQ_REL);
    if (say) IOLog("Surface audio: microphones: start %u: listening after %llu ms\n", m.starts, m.began - began);
    return true;
}
// What came back, into the input ring in the order it was asked for; then every free buffer out again.
void micTake(Sound *s, uint32_t *token)
{
    using namespace surfaceSound;
    Mic &m = gMic;
    uint32_t frames = 0, filled = 0;
    for (unsigned i = 0; i < kCapSlots; ++i) if (m.slot[i] == 2) { ++filled; frames += m.bytes[i] / (kCapChannels * 2); }
    if (frames) {
        const uint64_t now = framesAt(mach_absolute_time(), s->c->out_anchor_host, s->c->ticks_per_frame_q32);
        const Place q = capturePlace(m.next, now, s->c->in_lead_frames, frames, m.fresh);
        if (q.moved && !m.fresh) ++m.moved;
        m.fresh = false;
        m.next = q.at;
    }
    for (uint32_t n = 0; n < filled; ++n) {
        unsigned first = kCapSlots;
        for (unsigned i = 0; i < kCapSlots; ++i) if (m.slot[i] == 2 && (first == kCapSlots || static_cast<int32_t>(m.order[i] - m.order[first]) < 0)) first = i;
        const uint32_t count = m.bytes[first] / (kCapChannels * 2);
        if (count) checkNote(soundBuffer(kSlots + first), count);
        if (m.hush) {
            const uint32_t quiet = count < m.hush ? count : m.hush;
            bzero(soundBuffer(kSlots + first), quiet * kCapChannels * 2);
            m.hush -= quiet;
        }
        captureStore(s->inRing, SHENG_AUDIO_RING_FRAMES, m.next, soundBuffer(kSlots + first), count, m.peak, !m.hush && __atomic_load_n(&gMicQuiet, __ATOMIC_RELAXED) ? m.clean : nullptr);
        m.next += count;
        if (!count) ++m.empty;
        else { ++m.periods; if (count != kPeriod) ++m.shorts; m.lastPeriod = milliseconds(); }
        m.slot[first] = 0;
    }
    if (frames) {
        __atomic_store_n(&s->c->in_written, m.next, __ATOMIC_RELEASE);
        s->c->in_frames = s->c->in_frames + frames;
    }
    for (unsigned i = 0; i < kCapSlots; ++i) if (!m.slot[i] && !micAsk(s, token, i)) { ++m.busy; break; }
}
// Every turn of the driver's thread while sound's graph may be up.
void micFollow(Sound *s, ArAnswer *a, uint32_t *token, bool resting)
{
    Mic &m = gMic;
    ShengAudioDiag *d = soundNotes(s);
    const uint64_t ms = milliseconds();
    bool read = d->in_misses != m.misses;                   // a read that found nothing: the plug-in counts it
    m.misses = d->in_misses;
    const int32_t least = d->behind_min, most = d->behind_max;
    if (least != kUnread) {                                 // a read since these were last taken: the plug-in notes how far behind now
        if (!m.reads || least < m.behindLeast) m.behindLeast = least;
        if (!m.reads || most > m.behindMost) m.behindMost = most;
        ++m.reads;
        d->behind_min = kUnread;
        d->behind_max = 0;
        read = true;
    }
    if (read) {
        if (!m.lastRead || ms - m.lastRead > 500) m.readSince = ms;
        m.lastRead = ms;
    }
    const int32_t mode = __atomic_load_n(&gMicMode, __ATOMIC_ACQUIRE);
    const bool reading = m.lastRead && ms - m.lastRead < 1000 && m.lastRead - m.readSince >= 100;
    const bool wanted = s->running && !resting && (mode == 2 ? !s->stopAsked : mode == 1 && reading);
    if (wanted) m.idle = 0;
    else if (!m.idle) m.idle = ms;
    if (!m.up) {
        if (wanted && m.failures < 3 && ms >= m.retry) (void)micStart(s, a, token);
        return;
    }
    micTake(s, token);
    const int32_t gain = __atomic_load_n(&gMicGain, __ATOMIC_ACQUIRE);
    if (gain != m.gain) { surface_va_gain(&kMicBlock, gain); m.gain = gain; IOLog("Surface audio: microphones: gain now %d dB\n", gain); }
    if (!m.told && ms - m.began >= 2000) {
        m.told = true;
        if (m.starts <= 3) IOLog("Surface audio: microphones: after 2 s: %u periods stored, %u placed afresh, %u short, %u empty, %u refused; largest samples %d %d; read %u times, %d to %d frames behind now, "
                                 "%u reads found nothing\n", m.periods, m.moved, m.shorts, m.empty, m.refused, m.peak[0], m.peak[1], m.reads, m.behindLeast, m.behindMost, m.misses);
    }
    // Round 85: against the time now, not the one read before the buffers were taken. Boot 66 (2026-12-24): a period stored a
    // millisecond after that reading lay in its future, the difference wrapped around ("nothing for 18446744073709551615 ms"),
    // and three good starts (13, 6 and 6 periods stored, both microphones heard) were counted as failures within 130 ms each.
    const uint64_t silent = milliseconds() - m.lastPeriod;
    if (silent > 1000 || m.refused > 8) {                   // nothing comes: down, and counted as a failed start
        ++m.failures;
        IOLog("Surface audio: microphones: nothing for %llu ms (%u refused): down; %u failures so far\n", silent, m.refused, m.failures);
        micDown(s, a, token, "nothing came");
        m.retry = ms + 2000;
    } else if (m.idle && ms - m.idle >= 3000) micDown(s, a, token, mode == 0 ? "switched off" : "nobody reads");
}


// ---- the start of sound, heard by the microphones (round 85) ---------------------------------------------------------------------------
// The first sound after the path starts still has a noise before it (boots 62 to 66), with the amplifiers switched on before the
// graph (round 82) and after it (round 83). The owner cannot say more than that, and now the machine can listen itself:
// sudo sysctl kern.surface_sound_check=1 runs the start step by step with the microphones on and logs the largest sample of every
// 10 ms: 0.3 s of the graph playing silence with the amplifiers off, each amplifier's output stage on with a quarter second
// after it, 150 ms of the test tone as a measure, then each stage off again. Only while nothing plays. What is logged is one number
// for each 10 ms and the places of the steps: not sound.
constexpr unsigned kCheckPeriods = 240;
struct Check { bool on; uint32_t count, marks, mark[8]; uint16_t peak[kCheckPeriods]; };
Check gCheck;
struct Hiss { bool on; surfaceSound::Octaves of[2]; } gHiss;    // the microphones compared, below
volatile uint32_t gCheckAsked;
void checkNote(const int16_t *both, uint32_t frames)
{
    if (gHiss.on) for (uint32_t i = 0; i < 2 * frames; ++i) gHiss.of[i & 1].add(both[i]);
    if (!gCheck.on || gCheck.count >= kCheckPeriods) return;
    int32_t most = 0;
    for (uint32_t i = 0; i < 2 * frames; ++i) { const int32_t v = both[i] < 0 ? -static_cast<int32_t>(both[i]) : both[i]; if (v > most) most = v; }
    gCheck.peak[gCheck.count++] = static_cast<uint16_t>(most > 65535 ? 65535 : most);
}
void checkRun(Sound *s, uint32_t *token, unsigned ms)
{
    for (const uint64_t end = milliseconds() + ms; milliseconds() < end && turn();) {
        soundFeed(s, token);
        if (gMic.up) micTake(s, token);
        IOSleep(2);
    }
    if (gCheck.marks < 8) gCheck.mark[gCheck.marks++] = gCheck.count;
}
bool soundStart(Sound *s, ArAnswer *a, uint32_t *token, const Speakers *r, bool stages);
void soundStop(Sound *s, ArAnswer *a, uint32_t *token, const Speakers *r);
void soundCheck(Sound *s, ArAnswer *a, uint32_t *token, const Speakers *r)
{
    using namespace surfaceSound;
    gCheck = {};
    if (!soundStart(s, a, token, r, false)) { IOLog("Surface audio: sound check: sound's graph did not start\n"); return; }
    if (!micStart(s, a, token)) { IOLog("Surface audio: sound check: the microphones did not start\n"); soundStop(s, a, token, r); return; }
    gCheck.on = true;
    checkRun(s, token, 300);                                // mark 0: the first stage comes on
    for (unsigned i = 0; i < r->amplifiers && i < 2; ++i) {
        surface_wsa_stage out = {};
        (void)surface_wsa_output(r->link, r->counters, r->streams[i].device, 1, 0, &out);
        checkRun(s, token, 250);                            // marks 1 and 2
    }
    const uint64_t from = s->sent + 4 * kPeriod;            // the tone, as the audio server would write it: ahead of what is handed over
    uint32_t phase = 0;
    for (uint64_t t = from; t < from + 7200; t += 48) {
        int16_t wave[2 * 48];
        surfaceTone::fill(wave, 48, &phase);
        for (unsigned i = 0; i < 48; ++i) { s->ring[2 * ((t + i) % SHENG_AUDIO_RING_FRAMES)] = wave[2 * i]; s->ring[2 * ((t + i) % SHENG_AUDIO_RING_FRAMES) + 1] = wave[2 * i + 1]; }
    }
    checkRun(s, token, 450);                                // mark 3: the tone is over, the stages go off
    for (unsigned i = r->amplifiers < 2 ? r->amplifiers : 2; i-- > 0;) {
        surface_wsa_stage out = {};
        (void)surface_wsa_output(r->link, r->counters, r->streams[i].device, 0, 0, &out);
        checkRun(s, token, 200);                            // marks 4 and 5
    }
    gCheck.on = false;
    micDown(s, a, token, "the check is over");
    soundStop(s, a, token, r);
    const Check &c = gCheck;
    IOLog("Surface audio: sound check: %u periods of 10 ms. Silence with the stages off to %u; first stage on, to %u; second on, to %u; tone at %u%% of full scale, to %u; "
          "second off, to %u; first off, to %u. The largest sample of each period follows\n", c.count, c.mark[0], c.mark[1], c.mark[2], (s->ceiling * 10 + 16384) / 32768, c.mark[3], c.mark[4], c.mark[5]);
    for (unsigned at = 0; at < c.count; at += 20) {
        char line[160];
        int used = 0;
        for (unsigned i = at; i < at + 20 && i < c.count && used < static_cast<int>(sizeof line) - 8; ++i) used += snprintf(line + used, sizeof line - static_cast<size_t>(used), " %u", c.peak[i]);
        IOLog("Surface audio: sound check: %3u:%s\n", at, line);
    }
}
// kern.surface_sound_check=2 (round 86): the microphones in each setting for half a second, in a quiet room, with the amplifiers off. For
// each microphone: how loud what it gives is, whole and by octave. Loudness only, nothing of the sound.
void micCompare(Sound *s, ArAnswer *a, uint32_t *token, const Speakers *r)
{
    const int32_t before = __atomic_load_n(&gMicSetting, __ATOMIC_ACQUIRE);
    const uint32_t failures = gMic.failures;
    gCheck = {};
    if (!soundStart(s, a, token, r, false)) { IOLog("Surface audio: microphones compared: sound's graph did not start\n"); return; }
    for (unsigned n = 0; n < kMicSettingCount; ++n) {
        __atomic_store_n(&gMicSetting, static_cast<int32_t>(n), __ATOMIC_RELEASE);
        if (!micStart(s, a, token)) { IOLog("Surface audio: microphones compared: setting %u did not start\n", n); break; }
        checkRun(s, token, 250);
        gHiss = {};
        gHiss.on = true;
        checkRun(s, token, 500);
        gHiss.on = false;
        micDown(s, a, token, "compared");
        for (unsigned i = 0; i < 2; ++i) {
            const surfaceSound::Octaves &o = gHiss.of[i];
            IOLog("Surface audio: microphones compared: setting %u (%s), microphone %u: %u samples, level %u; from 12 kHz down by octaves %u %u %u %u %u %u %u, below 190 Hz %u\n", n, kMicSettings[n].name, i,
                  o.samples, o.whole(), o.level(0), o.level(1), o.level(2), o.level(3), o.level(4), o.level(5), o.level(6), o.level(7));
        }
    }
    __atomic_store_n(&gMicSetting, before, __ATOMIC_RELEASE);
    gMic.failures = failures;                               // a setting that does not work says nothing about the usual one
    soundStop(s, a, token, r);
}

bool soundStart(Sound *s, ArAnswer *a, uint32_t *token, const Speakers *r, bool stages = true)
{
    using namespace surfaceSound;
    const bool say = s->starts < 3;                         // the first three in full; later ones only where they fail
    const uint64_t began = milliseconds();
    ++s->starts;
    gGraphQuiet = !say;
    bzero(soundBuffer(0), kSlots * kSlotBytes);
    publish();
    const bool up = graphUp(&s->graph, "sound", false, a, token, gLowAt, kLowBytes);
    bool sent = up;
    for (unsigned i = 0; sent && i < kDepth; ++i) sent = soundSend(s, token, i);    // silence first
    // Round 83: the amplifiers' output stages come on now, into a graph that already plays silence; until round 82 they came on first
    // and the graph started behind them, which the owner still heard before the first sound of a start (boots 62 and 64). They take
    // 190 ms, longer than the silence just sent lasts, so the same again goes into the other four buffers: what the processor
    // holds while sound runs.
    if (sent && stages) amplifiers(r, 1, say);             // not for the check, which switches them on itself, one by one
    for (unsigned i = kDepth; sent && i < 2 * kDepth && i < kSlots; ++i) sent = soundSend(s, token, i);
    if (!sent) {
        ++s->failures;
        IOLog("Surface audio: sound: start %u failed (graph %u, after %llu ms); %u failures so far\n", s->starts, unsigned(up), milliseconds() - began, s->failures);
        graphDown(&s->graph, "sound", a, token);
        memset(s->token, 0, sizeof s->token);
        amplifiers(r, 0, say);
        gGraphQuiet = false;
        return false;
    }
    gGraphQuiet = false;
    s->sent = firstPeriod(framesAt(mach_absolute_time(), s->c->out_anchor_host, s->c->ticks_per_frame_q32));
    __atomic_store_n(&s->c->out_consumed, s->sent, __ATOMIC_RELEASE);       // the plug-in writes nothing before this
    s->running = true;
    s->stopAsked = 0;
    __atomic_or_fetch(&s->c->state, ShengAudioOutputRunning | ShengAudioOutputReady, __ATOMIC_ACQ_REL);
    if (say) IOLog("Surface audio: sound: start %u: playing after %llu ms, from sample time %llu\n", s->starts, milliseconds() - began, s->sent);
    else if (s->starts <= 40) IOLog("Surface audio: sound: start %u after %llu ms\n", s->starts, milliseconds() - began);
    return true;
}
void soundStop(Sound *s, ArAnswer *a, uint32_t *token, const Speakers *r)
{
    const bool say = s->starts <= 3;
    if (gMic.up) micDown(s, a, token, "sound stops");       // first: its buffers lie in the memory sound's graph made known
    s->running = false;
    s->stopAsked = 0;
    __atomic_and_fetch(&s->c->state, ~static_cast<uint32_t>(ShengAudioOutputRunning | ShengAudioOutputReady), __ATOMIC_ACQ_REL);
    amplifiers(r, 0, say);                                  // first, since round 82: the graph closes unheard
    gGraphQuiet = !say;
    graphDown(&s->graph, "sound", a, token);
    gGraphQuiet = false;
    memset(s->token, 0, sizeof s->token);
    s->c->periods_done = s->done;
    bzero(s->ring, size_t(SHENG_AUDIO_RING_FRAMES) * SHENG_AUDIO_OUT_CHANNELS * 2);     // what was written and not played must not sound a turn of the ring later
    if (say || s->starts <= 40) IOLog("Surface audio: sound: stop %u: %u periods played, %u refused, %u left out, ran dry %u times; %u sounds found it up, %u frames came late\n", s->starts, s->done,
                                      s->refused, s->leftOut, s->dry, s->kept, s->c->late_drops);
}
void soundFeed(Sound *s, uint32_t *token)
{
    using namespace surfaceSound;
    uint32_t room = 0;
    for (unsigned i = 0; i < kSlots; ++i) room += !s->token[i];
    const Plan p = plan(s->sent, framesAt(mach_absolute_time(), s->c->out_anchor_host, s->c->ticks_per_frame_q32), room);
    if (p.skipped) {                                        // their time has passed: cleared in the ring, not played
        if (p.skipped >= SHENG_AUDIO_RING_FRAMES / kPeriod) bzero(s->ring, size_t(SHENG_AUDIO_RING_FRAMES) * SHENG_AUDIO_OUT_CHANNELS * 2);
        else for (uint64_t t = s->sent; t < p.from; t += kPeriod) {
            const uint32_t at = static_cast<uint32_t>(t % SHENG_AUDIO_RING_FRAMES), first = SHENG_AUDIO_RING_FRAMES - at < kPeriod ? SHENG_AUDIO_RING_FRAMES - at : kPeriod;
            bzero(s->ring + kChannels * at, first * kChannels * 2);
            bzero(s->ring, (kPeriod - first) * kChannels * 2);
        }
        s->leftOut += p.skipped;
        s->sent = p.from;
        s->c->play_resyncs = s->c->play_resyncs + 1;
    }
    if (p.count && room == kSlots) { ++s->dry; s->c->out_late = s->c->out_late + 1; }   // the processor had nothing left to play
    unsigned slot = 0;
    for (uint32_t n = 0; n < p.count; ++n) {
        while (slot < kSlots && s->token[slot]) ++slot;
        if (slot == kSlots) break;
        take(s->ring, SHENG_AUDIO_RING_FRAMES, s->sent, soundBuffer(slot));
        quieter(soundBuffer(slot), s->ceiling);
        publish();
        if (!soundSend(s, token, slot)) ++s->busy;          // no room on the link: this period is lost
        else s->c->periods_sent = s->c->periods_sent + 1;
        s->sent += kPeriod;
    }
    __atomic_store_n(&s->c->out_consumed, s->sent, __ATOMIC_RELEASE);
    s->c->out_frames = s->sent;
    s->c->periods_done = s->done;
}

// The test tone once more, asked for while the system runs (sysctl kern.surface_tone=<percent of full scale, 1 to 30>; the tone at the
// start is 10): four seconds through the same graph and buffer, without the waits for the disk. Only while macOS plays nothing.
volatile uint32_t gToneAsked;
void toneAgain(ArAnswer *a, uint32_t *token, const Speakers *r, uint32_t percent)
{
    int16_t *samples = soundBuffer(0);
    uint32_t phase = 0;
    unsigned n = 0;
    Graph graph = {};
    amplifiers(r, 1, true);
    bzero(samples, kLowBytes);
    publish();
    if (graphUp(&graph, "tone again", false, a, token, gLowAt, kLowBytes)) {
        for (; n < 12; ++n) {
            surfaceTone::fill(samples, kLowBytes / 4, &phase);
            for (uint32_t i = 0; i < kLowBytes / 2; ++i) samples[i] = static_cast<int16_t>(samples[i] * static_cast<int32_t>(percent) / 10);
            publish();
            if (!request(gPacket, ar_write(gPacket, sizeof gPacket, kGraphPort, ++*token, gLowAt | 1ull << 32, graph.handle, kLowBytes), AR_OP_WRITE_DONE, a) || a->opcode != AR_OP_WRITE_DONE || a->status) break;
        }
        IOSleep(400);
    }
    graphDown(&graph, "tone again", a, token);
    amplifiers(r, 0, true);
    IOLog("Surface audio: tone again at %u%% of full scale: %u of 12 buffers played\n", percent, n);
}

// The driver's thread from here on: the link is turned as before, and the audio server's starts and stops are followed. Returns
// when the processor has ended or the link is broken.
void serve(ArAnswer *a, uint32_t *token, const Speakers *r)
{
    Sound *s = soundSetup();
    if (!s) { IOLog("Surface audio: sound: no memory for the device\n"); return; }
    gSound = s;
    gMic = {};
    unsigned micMode = 1, micGain = 24;
    PE_parse_boot_argn("surface-mic", &micMode, sizeof(micMode));
    PE_parse_boot_argn("surface-mic-gain", &micGain, sizeof(micGain));
    gMicMode = micMode > 2 ? 1 : static_cast<int32_t>(micMode);
    gMicGain = micGain > SURFACE_VA_GAIN_MOST ? SURFACE_VA_GAIN_MOST : static_cast<int32_t>(micGain);
    const bool published = soundPublish();
    IOLog("Surface audio: sound: device for macOS %s (service state %d): ring of %u frames, %u ms ahead, period %u frames, %llu ticks a frame, loudest %u%% of full scale\n", published ? "published" : "NOT published",
          native_audio_service[0], s->c->ring_frames, s->c->lead_frames / (SHENG_AUDIO_RATE / 1000), s->c->period_frames, s->c->ticks_per_frame_q32 >> 32, (s->ceiling * 100 + 16384) / 32768);
    onDisk();
    if (!published) return;
    uint64_t told = milliseconds();
    while (turn()) {
        const bool resting = __atomic_load_n(&s->sleeping, __ATOMIC_ACQUIRE) != 0;
        const bool want = !resting && (__atomic_load_n(&s->want, __ATOMIC_ACQUIRE) & ShengAudioOutputRunning);
        if (want && s->stopAsked) { s->stopAsked = 0; ++s->kept; }       // a sound within the time the graph stays up: nothing to start
        if (want && !s->running && s->failures < 5) (void)soundStart(s, a, token, r);     // after five failed starts it is left alone
        else if (!want && s->running) {
            if (!s->stopAsked) s->stopAsked = milliseconds();
            const uint64_t since = milliseconds() - s->stopAsked;
            const bool handed = s->sent >= s->c->out_written || since > 600;
            if (resting || (handed && since >= s->linger)) soundStop(s, a, token, r);     // for a sleep: at once
        }
        if (s->running) soundFeed(s, token);
        micFollow(s, a, token, resting);
        if (const uint32_t asked = __atomic_exchange_n(&gToneAsked, 0u, __ATOMIC_ACQ_REL)) {
            if (!want && !resting) {
                if (s->running) soundStop(s, a, token, r);  // only staying up after a sound: down, the tone has its own graph
                toneAgain(a, token, r, asked);
            } else IOLog("Surface audio: tone again: not now, sound is playing or the system goes to sleep\n");
        }
        if (const uint32_t asked = __atomic_exchange_n(&gCheckAsked, 0u, __ATOMIC_ACQ_REL)) {
            if (!want && !resting && gMic.failures < 3) {
                if (s->running) soundStop(s, a, token, r);  // only staying up after a sound
                if (asked == 2) micCompare(s, a, token, r);
                else soundCheck(s, a, token, r);
            } else IOLog("Surface audio: sound check: not now: sound is playing, the system goes to sleep, or the microphones are left alone\n");
        }
        if (milliseconds() - told > 60000) {
            told = milliseconds();
            const ShengAudioDiag *d = reinterpret_cast<const ShengAudioDiag *>(reinterpret_cast<const uint8_t *>(s->c) + SHENG_AUDIO_DIAG_OFFSET);
            IOLog("Surface audio: sound: state=%x processor=%x, asked %u, starts %u (%u failed), periods played %u refused %u left out %u, dry %u, link busy %u\n", s->c->state, g->bits,
                  s->requests, s->starts, s->failures, s->done, s->refused, s->leftOut, s->dry, s->busy);
            IOLog("Surface audio: sound: plug-in: loaded %u, opens %d, maps %d, writes %u of %u frames, volume %u/1000 set %u times, peak %u, ahead %d..%d frames, late %u, clock %u (%d)\n",
                  d->loads, native_audio_service[1], native_audio_service[5], d->writes, d->io_frames, d->volume_milli, d->volume_sets, d->mix_peak, d->ahead_min, d->ahead_max,
                  s->c->late_drops, d->host_clock, d->host_clock_result);
            IOLog("Surface audio: sound: stays up %u s, found up %u times, starts not waited out %u; plug-in: time between writes <15 ms %u, <25 %u, <40 %u, <80 %u, <160 %u, more %u; skipped %u times (%u frames), "
                  "overlapping %u; its thread: priority %d (lowest %d), time constraint %d\n", s->linger / 1000, s->kept, s->unready, d->interval[0], d->interval[1], d->interval[2], d->interval[3],
                  d->interval[4], d->interval[5], d->gaps, d->gap_frames, d->overlaps, d->io_pri, d->io_pri_min, d->io_tc);
            if (gMic.starts || gMic.lastRead) IOLog("Surface audio: microphones: mode %d, on %u, starts %u (%u failed), periods %u, placed afresh %u, refused %u; largest samples %d %d; reads found nothing %u\n",
                                                    gMicMode, unsigned(gMic.up), gMic.starts, gMic.failures, gMic.periods, gMic.moved, gMic.refused, gMic.peak[0], gMic.peak[1], gMic.misses);
        }
        IOSleep(s->running ? 2 : 20);
    }
    s->running = false;
    gMic.up = false;                                        // the processor is gone: nothing to take down
    __atomic_and_fetch(&s->c->state, ~static_cast<uint32_t>(ShengAudioOutputRunning | ShengAudioOutputReady | ShengAudioInputRunning | ShengAudioInputReady), __ATOMIC_ACQ_REL);
}

void speakerBus(unsigned level, ArAnswer *answer, uint32_t *token)
{
    constexpr uint64_t kPin204 = 0x0f100000ull + 204ull * 0x1000ull, kBusPins = 0x07760000ull + 10ull * 0x1000ull;
    constexpr uint32_t kSecond = 0x1000, kBusPinBits = 3u << 11 | 0x3ffu, kChip = 0x3401, kVariant = 0x3880;
    Window pin, block, link, bus;
    const int high = surface_rail_on("L15B_E0", 1800), io = surface_rail_on("L18B_E0", 1200);
    if (!pin.open(kPin204, 0x2000) || !block.open(kSpeakerBlock, 0x1000) || !link.open(kSpeakerLink, 0x6000) || !bus.open(kBusPins, 0x2000)) {
        IOLog("Surface audio: speaker bus: supplies %d/%d, a register window did not open\n", high, io);
        pin.close(); block.close(); link.close(); bus.close();
        return;
    }
    // Level 6: the frame-sync generator. The audio block's parts keep step by a frame signal that its microphone part ("VA macro",
    // 0x07660000) makes and sends to the others; Linux switches it on before the speaker part runs (the speaker part's "fsgen" clock:
    // lpass-va-macro.c fsgen_gate_enable and va_clk_rsc_fs_gen_request: that part's clock from the processor, its master clock, its
    // frame counter cleared and started, the signal sent to all). Put back with the rest.
    Window frames;
    uint32_t framesWas[3] = {}, framesClock = ~0u;
    bool framesOn = false;
    if (level >= 6) {
        static uint8_t ask[GPR_MAX_PACKET];
        if (request(ask, ar_prm_clock(ask, sizeof ask, 0x2001, ++*token, AR_CLK_TX_CORE_MCLK, 19200000), AR_OP_PRM_REQUEST_DONE, answer)) framesClock = answer->status;
        if (!framesClock && frames.open(kFrameBlock, 0x1000) && (framesWas[0] = frames.look(0)) != 0xffffffffu) {   // the first read with a fault caught
            framesWas[1] = frames.read(4); framesWas[2] = frames.read(0x80);
            frames.write(0, framesWas[0] | 1u);
            frames.write(4, framesWas[1] | 3u);
            frames.write(4, (framesWas[1] | 1u) & ~2u);
            frames.write(0x80, framesWas[2] | 2u);
            framesOn = true;
        }
        IOLog("Surface audio: frame signal: clock %d, was %x %x %x, now %x %x %x\n", static_cast<int32_t>(framesClock), framesWas[0], framesWas[1], framesWas[2],
              framesOn ? frames.read(0) : 0, framesOn ? frames.read(4) : 0, framesOn ? frames.read(0x80) : 0);
    }
    const uint32_t pinWas = pin.read(0), levelWas = pin.read(4), secondWas = pin.read(kSecond), secondLevelWas = pin.read(kSecond + 4);
    const uint32_t clockWas = block.read(0), countWas = block.read(4), linkWas = block.read(8), clockPinWas = bus.read(0), dataPinWas = bus.read(kSecond);
    bus.write(0, (clockPinWas & ~kBusPinBits) | 1u << 11 | 2u << 2);            // the link's clock: no pull
    bus.write(kSecond, (dataPinWas & ~kBusPinBits) | 1u << 11 | 2u << 2 | 2u);  // the link's data: a keeper
    pin.write(0, (pinWas & ~0x23fu) | 0x200u);              // a plain output, no pull
    pin.write(4, 2);                                        // high: out of reset
    pin.write(kSecond, (secondWas & ~0x23fu) | 0x200u);
    pin.write(kSecond + 4, 2);
    IOLog("Surface audio: speaker bus: its pins %x %x now %x %x, control lines %x/%x %x/%x\n", clockPinWas, dataPinWas, bus.read(0), bus.read(kSecond), pinWas, levelWas,
          secondWas, secondLevelWas);
    onDisk();
    IOSleep(20);
    block.write(0, clockWas | 1u);
    block.write(4, countWas | 1u);
    block.write(8, 2u);
    block.write(8, 3u);
    IODelay(100);
    block.write(8, 1u);
    IOSleep(5);
    static const surface_swr_io wires = {nullptr, [](void *w, uint32_t at) { return static_cast<Window *>(w)->read(at); },
                                         [](void *w, uint32_t at, uint32_t v) { static_cast<Window *>(w)->write(at, v); }, [](void *, uint32_t ms) { IOSleep(ms); }};
    surface_swr_io here = wires;
    here.ctx = &link;
    surface_swr_found found = {};
    onDisk();
    const int r = surface_swr_look(&here, &found);
    IOLog("Surface audio: speaker bus: supplies %d/%d, reset pin %x/%x, block clocks %x %x %x now %x %x %x; link %d: version=%x frames=%u devices=%x (%u attached after %u ms)\n",
          high, io, pinWas, levelWas, clockWas, countWas, linkWas, block.read(0), block.read(4), block.read(8), r, found.version, found.frames, found.status,
          found.attached, found.waited_ms);
    IOLog("Surface audio: speaker bus: who answers: %08x:%08x %08x:%08x %08x:%08x %08x:%08x (the old place said %x)\n", found.id1[0], found.id2[0], found.id1[1], found.id2[1],
          found.id1[2], found.id2[2], found.id1[3], found.id2[3], found.old_state);
    uint8_t command = 0, written = 0;
    for (unsigned n = 1; r == SURFACE_SWR_OK && n < 12; ++n) {
        const uint32_t state = found.status >> (2 * n) & 3u;
        if (state != 1 && state != 2) continue;
        uint8_t got[6] = {};
        int failed = 0;
        for (unsigned i = 0; i < 6; ++i) failed += surface_swr_read(&here, &command, n, i < 5 ? kChip + i : kVariant, &got[i]) != 0;
        IOLog("Surface audio: speaker bus: amplifier %u (state %u): chip %02x %02x %02x %02x, bus %02x, kind %02x; %d of 6 not read\n", n, state, got[0], got[1], got[2], got[3],
              got[4], got[5], failed);
        if (level < 5 || failed) continue;
        surface_wsa_report told = {};
        uint8_t counters[2] = {command, written};
        const int set = surface_wsa_setup(&here, counters, n, &told);
        command = counters[0];
        written = counters[1];
        IOLog("Surface audio: amplifier %u set up: %d, kind %x, %u settings, %u read back otherwise (first %x: %02x for %02x), %u not read; output switch %02x, state %02x\n", n, set,
              told.kind, told.settings, told.differ, told.first_differ, told.first_value, told.first_wanted, told.unread, told.output, told.state);
    }
    // Round 73: the speaker block's own path, from its two input channels to the link, switched on for both speakers as Linux does for
    // a playback (surface_wsa_macro.c), every word read back, and put back. Nothing comes in on the input channels yet (the audio
    // processor's part is not started), so the path carries silence; the amplifiers' output stages are off.
    if (level >= 5 && r == SURFACE_SWR_OK) {
        static const surface_macro_io words = {nullptr, [](void *w, uint32_t at) { return static_cast<Window *>(w)->read(at); },
                                               [](void *w, uint32_t at, uint32_t v) { static_cast<Window *>(w)->write(at, v); }};
        surface_macro_io blockWords = words;
        blockWords.ctx = &block;
        static surface_macro_state path;
        surface_macro_speakers_on(&blockWords, &path);
        IOLog("Surface audio: speaker path: %u words, %u read back otherwise (first %x: %x for %x); inputs were %x %x; paths %x %x, volumes %x %x\n", path.changes, path.differ,
              path.first_differ, path.first_value, path.first_wanted, path.input_was[0], path.input_was[1], path.path[0], path.path[1], path.volume[0], path.volume[1]);
        IOSleep(20);
        IOLog("Surface audio: speaker path: 20 ms on: paths %x %x, link devices %x\n", block.read(0x400), block.read(0x480), link.read(0x1090));
        // The link's data ports and the amplifiers' output stages, for a fifth of a second of silence. The left amplifier is the one
        // whose identity ends in 0 (the device tree's speaker@0,0, on the master's port 1), the right one ends in 1 (port 4); the
        // places in the frame are glymur.dtsi's for those ports. With the path above carrying silence, an amplifier that gets the
        // link's clock and data keeps its output stage on and its watchdog quiet; one that does not switches it off and says so.
        surface_swr_port streams[2] = {};
        unsigned amplifiers = 0;
        for (unsigned n = 1; n < 4 && amplifiers < 2; ++n) {
            const uint32_t state = found.status >> (2 * n) & 3u, right = found.id1[n] & 0xfu;
            if ((state != 1 && state != 2) || (found.id1[n] >> 16) != 0x0217 || right > 1) continue;
            streams[amplifiers++] = {static_cast<uint8_t>(n), 1, static_cast<uint8_t>(right ? 4 : 1), static_cast<uint8_t>(right ? 2 : 1), 0xff, 7, 0, 1};
        }
        surface_swr_ports_report ports = {};
        uint8_t counters[2] = {command, written};
        const int on = amplifiers ? surface_swr_streams(&here, counters, streams, amplifiers, 1, &ports) : -1;
        IOLog("Surface audio: speaker link: %u streams on: %d, bank %u to %u, master %x %x, channels %x %x, %u not read\n", amplifiers, on, ports.bank_before, ports.bank_after,
              ports.master_word[0], ports.master_word[1], ports.device_channels[0], ports.device_channels[1], ports.unread);
        for (unsigned i = 0; i < amplifiers && on == 0; ++i) {
            surface_wsa_stage out = {};
            const int stage = surface_wsa_output(&here, counters, streams[i].device, 1, level >= 6 ? 50 : 200, &out);
            IOLog("Surface audio: amplifier %u output on: %d, switch %02x state %02x status %02x errors %02x interrupts %02x %02x watchdog %02x, %u not read\n", streams[i].device,
                  stage, out.switch_word, out.state, out.status, out.errors, out.interrupts[0], out.interrupts[1], out.watchdog, out.unread);
        }
        if (level >= 6 && amplifiers && on == 0) {
            onDisk();
            Speakers running = {&here, counters, streams, amplifiers};
            tone(answer, token, level, [](void *c) {
                const Speakers *r = static_cast<const Speakers *>(c);
                for (unsigned i = 0; i < r->amplifiers; ++i) {
                    surface_wsa_stage out = {};
                    const int stage = surface_wsa_output(r->link, r->counters, r->streams[i].device, 1, 0, &out);
                    IOLog("Surface audio: amplifier %u while the tone plays: %d, switch %02x state %02x status %02x errors %02x interrupts %02x %02x watchdog %02x\n",
                          r->streams[i].device, stage, out.switch_word, out.state, out.status, out.errors, out.interrupts[0], out.interrupts[1], out.watchdog);
                }
            }, &running);
            for (unsigned i = 0; i < amplifiers; ++i) {     // what the amplifiers say after a second of sound
                surface_wsa_stage out = {};
                const int stage = surface_wsa_output(&here, counters, streams[i].device, 1, 0, &out);
                IOLog("Surface audio: amplifier %u after the tone: %d, switch %02x state %02x status %02x errors %02x interrupts %02x %02x\n", streams[i].device, stage,
                      out.switch_word, out.state, out.status, out.errors, out.interrupts[0], out.interrupts[1]);
            }
        }
        for (unsigned i = 0; i < amplifiers && on == 0; ++i) {
            surface_wsa_stage out = {};
            const int stage = surface_wsa_output(&here, counters, streams[i].device, 0, 0, &out);
            IOLog("Surface audio: amplifier %u output off: %d, switch %02x state %02x\n", streams[i].device, stage, out.switch_word, out.state);
        }
        // surface-audio=8: with the path still up, the sound device for macOS. Only after a tone that played to its end in this boot.
        if (level >= 8 && amplifiers && on == 0) {
            if (gTonePlayed) {
                const Speakers speakers = {&here, counters, streams, amplifiers};
                serve(answer, token, &speakers);
            } else IOLog("Surface audio: sound: no device for macOS: the tone did not play to its end\n");
        }
        if (amplifiers) {
            const int off = surface_swr_streams(&here, counters, streams, amplifiers, 0, &ports);
            IOLog("Surface audio: speaker link: streams off: %d, bank %u, master %x %x\n", off, ports.bank_after, ports.master_word[0], ports.master_word[1]);
        }
        surface_macro_put_back(&blockWords, &path);
    }
    if (r != SURFACE_SWR_OLD) surface_swr_stop(&here);
    block.write(8, linkWas);
    block.write(4, countWas);
    block.write(0, clockWas);
    pin.write(kSecond + 4, secondLevelWas);
    pin.write(kSecond, secondWas);
    pin.write(4, levelWas);
    pin.write(0, pinWas);
    bus.write(kSecond, dataPinWas);
    bus.write(0, clockPinWas);
    if (framesOn) { frames.write(0x80, framesWas[2]); frames.write(4, framesWas[1]); frames.write(0, framesWas[0]); }
    frames.close();
    pin.close(); block.close(); link.close(); bus.close();
}

// With the framework there: which of the parts a speaker path needs it has, and the speaker block's clocks and identity. No sound.
void ask(unsigned level)
{
    uint8_t packet[512];
    ArAnswer *a = static_cast<ArAnswer *>(IOMallocZero(sizeof(ArAnswer)));
    if (!a) return;
    static const struct { uint32_t id; const char *name; } parts[] = {{0x07001000, "write"}, {0x07001005, "decode"}, {0x07001003, "convert"}, {0x07001015, "resample"},
        {0x07001023, "speaker output"}, {0x07001024, "microphone input"}, {0x07001002, "gain"}, {0x070010e2, "speaker protection"}, {0x070010e3, "its sensing"}};
    uint32_t token = 0x5300;
    // Not asked any more unless surface-audioparts=1: the first of these questions ended the processor on this machine. Boot 34 of
    // 2026-12-22, the first in which it came up (state 2 after 320 ms, framework ready): all nine went unanswered and its own record
    // reads 'EX:audio_process:0x2:AMDB:...:PC=0x0', a jump to nothing in the module database's thread. Linux never asks this; it goes
    // straight to the requests below.
    unsigned wanted = 0;
    PE_parse_boot_argn("surface-audioparts", &wanted, sizeof(wanted));
    if (wanted == 1) for (const auto &p : parts) {
        ArModuleVersion v = {};
        const bool got = request(packet, ar_amdb_module_version(packet, sizeof(packet), 0x2001, ++token, p.id), AR_OP_GET_CFG_DONE, a);
        const int r = got ? ar_amdb_version_result(a, p.id, &v) : -9;
        IOLog("Surface audio: part %x %s: %d (%u.%u)\n", p.id, p.name, r, v.major, v.minor);
    }
    int32_t given[3] = {-1, -1, -1};
    onDisk();
    if (request(packet, ar_prm_vote(packet, sizeof(packet), 0x2001, ++token, AR_HW_MACRO, 1), AR_OP_PRM_REQUEST_DONE, a)) given[0] = static_cast<int32_t>(a->status);
    if (request(packet, ar_prm_vote(packet, sizeof(packet), 0x2001, ++token, AR_HW_DCODEC, 1), AR_OP_PRM_REQUEST_DONE, a)) given[1] = static_cast<int32_t>(a->status);
    if (request(packet, ar_prm_clock(packet, sizeof(packet), 0x2001, ++token, 0x314, 19200000), AR_OP_PRM_REQUEST_DONE, a)) given[2] = static_cast<int32_t>(a->status);
    IOLog("Surface audio: speaker block: macro=%d codec=%d clock=%d\n", given[0], given[1], given[2]);
    if (!given[0] && !given[1] && !given[2]) {              // only with all three on: a block without a clock is not touched
        onDisk();
        Window block, link;
        if (block.open(kSpeakerBlock, 0x1000, kIOMapInhibitCache | kIOMapReadOnly))
            IOLog("Surface audio: speaker block: %x %x %x %x\n", block.look(0), block.look(4), block.look(8), block.look(0x80));
        if (link.open(kSpeakerLink, 0x1000, kIOMapInhibitCache | kIOMapReadOnly))
            IOLog("Surface audio: speaker link: version=%x parameters=%x status=%x\n", link.look(0), link.look(0x100), link.look(4));
        block.close();
        link.close();
        if (level >= 4) speakerBus(level, a, &token);
    }
    IOFree(a, sizeof(ArAnswer));
}

void audioThread(void *, wait_result_t)
{
    const unsigned level = surfaceSwitch("audio", 0);
    IOSleep(35000);                                         // after the desktop, and after the other drivers' first steps
    g = static_cast<Audio *>(IOMallocZero(sizeof(Audio)));
    const int r = g ? start(level) : -39;
    gState = r;
    IOLog("Surface audio: %s (%d)\n", r > 0 ? "the processor answers" : r ? "stopped" : "looked", r);
    if (r > 0) {
        ask(level);
        uint64_t told = milliseconds();
        uint32_t messages = 0;
        while (turn()) {                                    // it goes on asking where services are
            if (milliseconds() - told > 60000) {
                told = milliseconds();
                IOLog("Surface audio: state=%x messages=%u/%u services=%u\n", g->bits, g->link.rx_messages, g->link.tx_messages, g->names.remote_count);
            }
            IOSleep(messages == g->link.rx_messages ? 20 : 1);
            messages = g->link.rx_messages;
        }
        gState = -90;
        crashReason();
        IOLog("Surface audio: ended: state=%x link broken=%u\n", g->bits, unsigned(g->link.broken));
    }
    thread_terminate(current_thread());
}
}  // namespace

// What UniXNU-sheng's service asks of the driver behind it: the three pieces of memory (retained for the caller) and the requests.
extern "C" IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t type)
{
    Sound *s = gSound;
    IOBufferMemoryDescriptor *m = !s ? nullptr : type == ShengAudioMemoryControl ? s->control : type == ShengAudioMemoryOutput ? s->out : type == ShengAudioMemoryInput ? s->in : nullptr;
    if (m) m->retain();
    return m;
}
extern "C" int sheng_audio_request(uint32_t selector)
{
    Sound *s = gSound;
    if (!s) return -1;
    s->requests = s->requests + 1;
    if (selector == ShengAudioStartOutput) {
        __atomic_or_fetch(&s->want, ShengAudioOutputRunning, __ATOMIC_ACQ_REL);
#ifndef SURFACE_AUDIO_TEST                                  // the test has one thread: the driver's turn comes after this returns
        // Until sound runs (round 82), so that the audio server writes nothing this driver does not take: 0.8 s at most.
        for (unsigned n = 0; n < 160 && !s->running && !__atomic_load_n(&s->sleeping, __ATOMIC_ACQUIRE) && s->failures < 5; ++n) IOSleep(5);
        if (!s->running) s->unready = s->unready + 1;
#endif
    } else if (selector == ShengAudioStopOutput) __atomic_and_fetch(&s->want, ~static_cast<uint32_t>(ShengAudioOutputRunning), __ATOMIC_ACQ_REL);
    else if (selector != ShengAudioStartInput && selector != ShengAudioStopInput) return -1;   // the microphone: accepted, nothing to do yet
    return 0;
}

// The system's sleep (SurfaceSleep.cpp, round 79): when it is announced, what plays is stopped the whole way (graph down, the
// amplifiers' output stages off) on the driver's thread, and this waits up to 1.2 s for that; nothing is started until the system is
// awake again, when the audio server's wish, if it still has one, is taken up as a new start. Without the sound device: nothing.
// Where the sound buffer lies, 0 before it is made. The video unit's driver asks before it loads its firmware beside it.
extern "C" uint64_t surface_audio_buffer(void) { return gLow.at ? gLowAt : 0; }

extern "C" void surface_audio_sleep(int sleeping)
{
    if (g && g->served) {                                   // the sensors first: their values would wake the processor over and over
        __atomic_store_n(&gSensorRest, sleeping ? 1 : 0, __ATOMIC_RELEASE);
        for (unsigned n = 0; sleeping && n < 80 && !g->served->streams.resting(); ++n) IOSleep(10);
    }
    Sound *s = gSound;
    if (!s) return;
    __atomic_store_n(&s->sleeping, sleeping ? 1u : 0u, __ATOMIC_RELEASE);
    const bool was = s->running;
    for (unsigned n = 0; sleeping && n < 120 && s->running; ++n) IOSleep(10);
    if (was || !sleeping) IOLog("Surface audio: sound: %s; playing %u\n", sleeping ? "stopped for the system's sleep" : "the system is awake again", unsigned(s->running));
}

// While the system runs (surface_audio_ctl.c: sysctl kern.surface_sound_max and kern.surface_tone, changing needs root). The loudest
// macOS may play, as a percent of full scale: below 0 reads it, 5 to 100 sets it, from the next period on; -1 without the sound
// device. And the test tone once more, at 1 to 30 percent of full scale: 0 asked for (it plays within a moment, or a line says why not).
extern "C" int surface_sound_ceiling(int percent)
{
    Sound *s = gSound;
    if (!s) return -1;
    if (percent >= 0) {
        s->ceiling = surfaceSound::ceilingQ15(static_cast<uint32_t>(percent));
        IOLog("Surface audio: sound: loudest now %u%% of full scale\n", (s->ceiling * 100 + 16384) / 32768);
    }
    return static_cast<int>((s->ceiling * 100 + 16384) / 32768);
}
// The microphones (surface_audio_ctl.c: kern.surface_mic and kern.surface_mic_gain). Below 0 reads; -1 without the sound device.
extern "C" int surface_mic_mode(int mode)
{
    if (!gSound) return -1;
    if (mode >= 0 && mode <= 2) { __atomic_store_n(&gMicMode, mode, __ATOMIC_RELEASE); IOLog("Surface audio: microphones: mode now %d\n", mode); }
    return __atomic_load_n(&gMicMode, __ATOMIC_ACQUIRE);
}
extern "C" int surface_mic_gain(int gain)
{
    if (!gSound) return -1;
    if (gain >= 0 && gain <= SURFACE_VA_GAIN_MOST) __atomic_store_n(&gMicGain, gain, __ATOMIC_RELEASE);
    return __atomic_load_n(&gMicGain, __ATOMIC_ACQUIRE);
}
extern "C" int surface_mic_quiet(int on)
{
    if (!gSound) return -1;
    if (on == 0 || on == 1) { __atomic_store_n(&gMicQuiet, on, __ATOMIC_RELAXED); IOLog("Surface audio: microphones: hiss %s\n", on ? "taken out" : "left alone"); }
    return __atomic_load_n(&gMicQuiet, __ATOMIC_RELAXED);
}
extern "C" int surface_mic_setting(int setting)
{
    if (!gSound) return -1;
    if (setting >= 0 && setting < static_cast<int>(kMicSettingCount)) {      // from the next start of the microphones
        __atomic_store_n(&gMicSetting, setting, __ATOMIC_RELEASE);
        IOLog("Surface audio: microphones: setting now %d (%s)\n", setting, kMicSettings[setting].name);
    }
    return __atomic_load_n(&gMicSetting, __ATOMIC_ACQUIRE);
}
extern "C" int surface_sound_check(int which)
{
    if (!gSound || native_audio_service[0] != 1 || which < 1 || which > 2) return -1;
    __atomic_store_n(&gCheckAsked, static_cast<uint32_t>(which), __ATOMIC_RELEASE);
    return 0;
}
extern "C" int surface_tone_ask(int percent)
{
    if (!gSound || native_audio_service[0] != 1 || percent < 1 || percent > 30) return -1;
    __atomic_store_n(&gToneAsked, static_cast<uint32_t>(percent), __ATOMIC_RELEASE);
    return 0;
}

extern "C" void surface_audio_probe(void)
{
    if (!surfaceSwitch("audio", 0)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(audioThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}

// Which side of the tablet is up (surface_backlight_ctl.c, kern.surface_side): surfaceSensors::Side, -1 without the sensors. Asking keeps the
// motion sensor on for five seconds more. The keyboard cover plays no part (the owner, 2026-12-29: go by the sensor). Locked or switched off, the
// side is not known (0) and the sensor rests: the picture stays as it is, and turns to the side that is up then when the lock is taken off.
extern "C" int surface_side_get(void)
{
    const int side = __atomic_load_n(&gSide, __ATOMIC_ACQUIRE);
    if (side < 0) return -1;
    if (gTurnLock || !gAutoTurn) return surfaceSensors::Unknown;
    gSideAsked = milliseconds();
    return gAutoTurn == 2 && (side == surfaceSensors::LeftUp || side == surfaceSensors::RightUp) ? surfaceSensors::LeftUp + surfaceSensors::RightUp - side : side;
}
extern "C" int surface_autoturn_mode(int mode)
{
    if (mode >= 0 && mode <= 2) gAutoTurn = mode;
    return gAutoTurn;
}
// 0 or 1: off, on; anything else only asks. -1 in a start without the sensors (surface-sens=0): the menu bar app then shows no such switch.
extern "C" int surface_turn_lock(int lock)
{
    if (!surfaceSwitch("sens", 1)) return -1;
    if (lock == 0 || lock == 1) gTurnLock = lock;
    return gTurnLock;
}
