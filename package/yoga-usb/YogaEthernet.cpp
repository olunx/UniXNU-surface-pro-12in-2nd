// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS: minimal IOEthernetController (en0) of IONetworkingFamily, gated by ethernet=1.
// IOTimeSyncFamily derives its TimeSync clock identifier from the MAC address of an
// IOEthernetInterface or IO80211Interface; without one, clocksyncd never gets a clock
// and WindowServer (QuartzCore's TimeSync clock) stalls indefinitely.
// Adapted from UniXNU-sheng ShengEthernet.cpp (controller-only, no Wi-Fi radio).
// Surface: a second instance is the 5G modem's interface (surface_cellular.h). Its frames go through a queue to the modem's thread and come back
// as Snapdragon-Hackintosh's X1EEthernet.cpp hands them in on the same system.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <net/kpi_interface.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kpi_mbuf.h>
#include <string.h>
#include "SurfaceSwitch.h"
#include "surface_cellular.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#define __PRIVATE_SPI__
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#pragma clang diagnostic pop

static_assert(sizeof(IOEthernetController) == YOGA_ETHERNET_CONTROLLER_SIZE,
              "IOEthernetController size matches the 26C5035r collection");

extern kmod_info_t g_kernel_kmod_info;
extern "C" void yoga_ethernet_static_init(void) __asm__("__GLOBAL__sub_I_YogaEthernet.cpp");
extern "C" volatile int yoga_ethernet_state = 0;
extern "C" void sheng_ethernet_probe(void);

namespace {

bool deriveBoardMac(uint8_t m[6])
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    uint64_t seed = 0;
    if (id && id->getLength() >= sizeof seed) memcpy(&seed, id->getBytesNoCopy(), sizeof seed);
    OSSafeReleaseNULL(chosen);
    if (!seed) return false;
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned i = 0; i < 8; ++i) h = (h ^ ((seed >> (8 * i)) & 0xff)) * 0x100000001b3ull;
    for (unsigned i = 0; i < 6; ++i) m[i] = static_cast<uint8_t>(h >> (8 * i));
    m[0] = static_cast<uint8_t>((m[0] & 0xfe) | 0x02);
    return true;
}

}  // namespace

class YogaEthernet : public IOEthernetController {
    OSDeclareDefaultStructors(YogaEthernet)
    IOEthernetInterface *interface = nullptr;
    const IONetworkMedium *medium = nullptr;
    uint8_t address[6] = {};
    bool enabled = false;
public:
    bool cellular = false, connected = false, marked = false;
    static IOReturn gatedLink(OSObject *owner, void *up, void *, void *, void *);
    static int queue(mbuf_t packet);
    void give(const uint8_t header[14], const uint8_t *packet, uint32_t bytes);
    void flush() { if (interface) interface->flushInputQueue(); }
    // Also tells the system, once the interface has its name, that data on it costs money (IFEF_EXPENSIVE, 0x4000 in net/if_private.h): in
    // boot 17 of 2026-12-22 macOS took the modem's interface for a wired network and fetched up to 1.1 GB in nine minutes by itself.
    // What the system holds back on such a network is its own business. surface-cellcost=0: not marked.
    int unit()
    {
        ifnet_t ifp = interface ? interface->getIfnet() : nullptr;
        if (!ifp) return -1;
        if (cellular && !marked && surfaceSwitch("cellcost", 1) == 1) {
            const errno_t r = ifnet_set_eflags(ifp, 0x00004000u, 0x00004000u);
            marked = true;
            IOLog("Surface 5G: the interface is marked as costing money (%d), flags %x\n", r, ifnet_eflags(ifp));
        }
        return static_cast<int>(ifnet_unit(ifp));
    }
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    // Avoid waiting for IOBSD while attached to IOResources (prevents boot deadlock).
    UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }
    IOReturn getHardwareAddress(IOEthernetAddress *out) override {
        if (!out) return kIOReturnBadArgument;
        memcpy(out->bytes, address, sizeof address);
        return kIOReturnSuccess;
    }
    IOReturn enable(IONetworkInterface *) override {
        enabled = true;
        if (cellular && !connected) { setLinkStatus(kIONetworkLinkValid, nullptr); return kIOReturnSuccess; }
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, 1000ULL * 1000 * 1000);
        return kIOReturnSuccess;
    }
    IOReturn disable(IONetworkInterface *) override {
        enabled = false;
        setLinkStatus(kIONetworkLinkValid, nullptr);
        return kIOReturnSuccess;
    }
    UInt32 outputPacket(mbuf_t packet, void *) override {
        if (cellular && packet) return static_cast<UInt32>(queue(packet));
        freePacket(packet);
        return ENOBUFS;
    }
    IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
};

OSDefineMetaClassAndStructors(YogaEthernet, IOEthernetController)

static YogaEthernet *volatile gController = nullptr;

bool YogaEthernet::start(IOService *provider)
{
    if (!deriveBoardMac(address)) return false;
    if (cellular) address[5] ^= 0x5a;
    if (!IOEthernetController::start(provider)) return false;
    OSDictionary *media = OSDictionary::withCapacity(1);
    IONetworkMedium *auto1g = IONetworkMedium::medium(IOMediumType(kIOMediumEthernetAuto), 1000ULL * 1000 * 1000);
    bool ok = media && auto1g && IONetworkMedium::addMedium(media, auto1g) && publishMediumDictionary(media);
    medium = ok ? IONetworkMedium::getMediumWithType(getMediumDictionary(), auto1g->getType()) : nullptr;
    OSSafeReleaseNULL(auto1g);
    OSSafeReleaseNULL(media);
    if (!ok || !medium || !setSelectedMedium(medium)) return false;
    // The modem's interface was not built-in until round 45, to keep it from being taken for the machine's first interface. In boot 15 of
    // 2026-12-22 the modem connected and this interface was published, but the system gave it no name (no en1; out=0 for minutes),
    // while the built-in one of this same class was named within seconds in every boot. The modem is soldered to the board: built-in is
    // also what it is. surface-cellbuiltin=0: as before.
    setProperty("IOBuiltin", !cellular || surfaceSwitch("cellbuiltin", 1) == 1);
    // Which kind of network this instance is, for the status tool in the menu bar (ErhaiStatus, hardware.network_kind_property): the two
    // instances are of one class, and macOS takes both for wired networks. Read by that tool alone.
    setProperty("surface-link", cellular ? "cellular" : "wifi");
    if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&interface), true)) return false;
    return true;
}

void YogaEthernet::stop(IOService *provider)
{
    if (interface) { detachInterface(interface); OSSafeReleaseNULL(interface); }
    IOEthernetController::stop(provider);
}

namespace {

void worker(void *, wait_result_t)
{
    const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IONetworkingFamily");
    if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) {
        yoga_ethernet_state = -1;
        IOLog("Yoga Ethernet: not started (-1, load=%x)\n", unsigned(loaded));
        thread_terminate(current_thread());
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        yoga_ethernet_state = -2;
        IOLog("Yoga Ethernet: not started (-2)\n");
        thread_terminate(current_thread());
    }
    yoga_ethernet_static_init();
    if (OSMetaClass::postModLoad(handle)) {
        yoga_ethernet_state = -3;
        IOLog("Yoga Ethernet: not started (-3)\n");
        thread_terminate(current_thread());
    }
    if (surfaceSwitch("wifi") == 4) {
        // en0 is the Wi-Fi interface then, a class of UniXNU-sheng's (ShengEthernet.cpp); this one is for the modem alone.
        yoga_ethernet_state = 1;
        sheng_ethernet_probe();
        IOLog("Yoga Ethernet: en0 is left to Wi-Fi\n");
        thread_terminate(current_thread());
    }
    YogaEthernet *controller = OSTypeAlloc(YogaEthernet);
    IOService *parent = IOService::getResourceService();
    bool attached = false;
    if (!controller || !controller->init(nullptr) || !parent) yoga_ethernet_state = -4;
    else if (!(attached = controller->attach(parent))) yoga_ethernet_state = -5;
    else if (!controller->start(parent)) yoga_ethernet_state = -6;
    else {
        controller->registerService();
        controller->retain();
        gController = controller;
        yoga_ethernet_state = 1;
        IOLog("Yoga Ethernet: en0 IOEthernetController registered\n");
    }
    if (yoga_ethernet_state != 1) {
        if (attached) controller->detach(parent);
        IOLog("Yoga Ethernet: not started (%d)\n", yoga_ethernet_state);
    }
    OSSafeReleaseNULL(controller);
    thread_terminate(current_thread());
}

}  // namespace

static YogaEthernet *volatile gCellular = nullptr;
static IOLock *gQueueLock;
static mbuf_t gQueueHead, gQueueTail;
static uint32_t gQueued;

IOReturn YogaEthernet::gatedLink(OSObject *owner, void *up, void *, void *, void *)
{
    auto *self = static_cast<YogaEthernet *>(owner);
    self->connected = up != nullptr;
    if (self->connected && self->enabled) self->setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, self->medium, 1000ULL * 1000 * 1000);
    else self->setLinkStatus(kIONetworkLinkValid, nullptr);
    return kIOReturnSuccess;
}

int YogaEthernet::queue(mbuf_t packet)
{
    IOLockLock(gQueueLock);
    const bool room = gQueued < 512 && gCellular && gCellular->connected;
    if (room) {
        mbuf_setnextpkt(packet, nullptr);
        if (gQueueTail) mbuf_setnextpkt(gQueueTail, packet);
        else gQueueHead = packet;
        gQueueTail = packet;
        if (!gQueued++) IOLockWakeup(gQueueLock, &gQueued, true);
    }
    IOLockUnlock(gQueueLock);
    if (room) return 0;
    mbuf_freem(packet);
    return ENOBUFS;
}

void YogaEthernet::give(const uint8_t header[14], const uint8_t *packet, uint32_t bytes)
{
    mbuf_t m = interface ? allocatePacket(bytes + 16) : nullptr;    // two bytes first, so that the IP header sits at a multiple of four
    if (!m) return;
    if (mbuf_next(m) || mbuf_maxlen(m) < bytes + 16) { freePacket(m); return; }
    auto *data = static_cast<uint8_t *>(mbuf_datastart(m)) + 2;
    memcpy(data, header, 14);
    memcpy(data + 14, packet, bytes);
    if (mbuf_setdata(m, data, bytes + 14)) { freePacket(m); return; }
    mbuf_pkthdr_setlen(m, bytes + 14);
    interface->inputPacket(m, bytes + 14, IONetworkInterface::kInputOptionQueuePacket);
    if (ifnet_t ifp = interface->getIfnet()) ifnet_stat_increment_in(ifp, 1, bytes + 14, 0);
}

extern "C" int surface_cellular_attach(uint8_t mac[6])
{
    if (gCellular) return 0;
    if (yoga_ethernet_state != 1) return -1;                        // the class is registered when the first interface is there
    if (!gQueueLock) gQueueLock = IOLockAlloc();
    YogaEthernet *controller = OSTypeAlloc(YogaEthernet);
    IOService *parent = IOService::getResourceService();
    int failed = -2;
    if (gQueueLock && controller && parent && controller->init(nullptr)) {
        controller->cellular = true;
        failed = -3;
        if (controller->attach(parent)) {
            failed = -4;
            if (controller->start(parent)) {
                IOEthernetAddress own = {};
                (void)controller->getHardwareAddress(&own);
                memcpy(mac, own.bytes, 6);
                controller->registerService();
                gCellular = controller;                             // keeps the reference
                return 0;
            }
            controller->detach(parent);
        }
    }
    OSSafeReleaseNULL(controller);
    return failed;
}

// The number in the name the system gave the modem's interface (1 for en1), -1 while it has none, -2 without an interface.
extern "C" int surface_cellular_unit(void)
{
    YogaEthernet *c = gCellular;
    return c ? c->unit() : -2;
}

extern "C" void surface_cellular_link(int up)
{
    YogaEthernet *c = gCellular;
    if (c && c->getCommandGate()) c->getCommandGate()->runAction(YogaEthernet::gatedLink, up ? reinterpret_cast<void *>(1) : nullptr);
}

extern "C" uint32_t surface_cellular_take(uint8_t *frame, uint32_t room)
{
    if (!gCellular) return 0;
    for (;;) {
        IOLockLock(gQueueLock);
        mbuf_t m = gQueueHead;
        if (m) {
            gQueueHead = mbuf_nextpkt(m);
            if (!gQueueHead) gQueueTail = nullptr;
            --gQueued;
            mbuf_setnextpkt(m, nullptr);
        }
        IOLockUnlock(gQueueLock);
        if (!m) return 0;
        const size_t length = mbuf_pkthdr_len(m);
        const bool fits = length && length <= room && !mbuf_copydata(m, 0, length, frame);
        mbuf_freem(m);
        if (fits) return static_cast<uint32_t>(length);
    }
}

extern "C" void surface_cellular_sleep(uint32_t us)
{
    if (!gCellular) { IOSleep(us < 1000 ? 1 : us / 1000); return; }
    AbsoluteTime until;
    clock_interval_to_deadline(us, kMicrosecondScale, reinterpret_cast<uint64_t *>(&until));
    IOLockLock(gQueueLock);
    if (!gQueued) (void)IOLockSleepDeadline(gQueueLock, &gQueued, until, THREAD_UNINT);
    IOLockUnlock(gQueueLock);
}

// Ends a surface_cellular_sleep that is under way (the modem's thread is wanted for something else: the system's sleep).
extern "C" void surface_cellular_wake(void)
{
    if (!gCellular || !gQueueLock) return;
    IOLockLock(gQueueLock);
    IOLockWakeup(gQueueLock, &gQueued, false);
    IOLockUnlock(gQueueLock);
}

extern "C" void surface_cellular_give(const uint8_t header[14], const uint8_t *packet, uint32_t bytes) { if (YogaEthernet *c = gCellular) c->give(header, packet, bytes); }
extern "C" void surface_cellular_flush(void) { if (YogaEthernet *c = gCellular) c->flush(); }

extern "C" void yoga_ethernet_probe(void)
{
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("ethernet", &enabled, sizeof enabled) || enabled != 1) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else yoga_ethernet_state = -7;
}
