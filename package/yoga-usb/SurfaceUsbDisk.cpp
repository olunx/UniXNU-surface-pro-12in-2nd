// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB sticks and disks in the USB-C port that does not carry the system disk, as ordinary external disks of the system: Finder shows,
// mounts and ejects them. usb_storage.c talks to the device; everything it does runs on the port's thread (SurfaceUsbInput.cpp), so a
// request is put in a list here and carried out there, a piece at a time, between two looks at mice and keyboards.
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "usb_storage.h"
#include "SurfaceInner.h"
#pragma clang diagnostic ignored "-Wformat-security"
// The words of the log lines stay out of the kernel's constant text, which is short of room (SurfaceAudio.cpp tells why).
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] __attribute__((section("__DATA,__data"))) = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)

extern kmod_info_t g_kernel_kmod_info;
extern "C" void surface_usb_disk_static_init(void) __asm__("__GLOBAL__sub_I_SurfaceUsbDisk.cpp");

class SurfaceUsbDisk : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(SurfaceUsbDisk)
    char vendorName[9], productName[17], revisionName[5];
    UInt64 blocks;
    UInt32 blockSize;
    bool removable, locked;
public:
    usb_storage *storage;                                   // gLock; nullptr: the stick is gone
    volatile bool ejected;
    bool shown;

    bool describe(usb_storage *s)
    {
        storage = s;
        memcpy(vendorName, s->vendor, sizeof(vendorName));
        memcpy(productName, s->product, sizeof(productName));
        memcpy(revisionName, s->revision, sizeof(revisionName));
        blocks = s->blocks;
        blockSize = s->block;
        removable = s->removable;
        locked = s->protected_;
        OSDictionary *protocol = OSDictionary::withCapacity(2);
        OSString *usb = OSString::withCString(kIOPropertyPhysicalInterconnectTypeUSB);
        OSString *external = OSString::withCString(kIOPropertyExternalKey);
        const bool ok = protocol && usb && external && protocol->setObject(kIOPropertyPhysicalInterconnectTypeKey, usb) &&
            protocol->setObject(kIOPropertyPhysicalInterconnectLocationKey, external) &&
            setProperty(kIOPropertyProtocolCharacteristicsKey, protocol);
        OSSafeReleaseNULL(external);
        OSSafeReleaseNULL(usb);
        OSSafeReleaseNULL(protocol);
        return ok;
    }
    IOReturn doEjectMedia() override;
    IOReturn doFormatMedia(UInt64) override { return kIOReturnUnsupported; }
    UInt32 doGetFormatCapacities(UInt64 *, UInt32) const override { return 0; }
    char *getVendorString() override { return vendorName; }
    char *getProductString() override { return productName; }
    char *getRevisionString() override { return revisionName; }
    char *getAdditionalDeviceInfoString() override { return const_cast<char *>(""); }
    IOReturn reportBlockSize(UInt64 *value) override { *value = blockSize; return kIOReturnSuccess; }
    IOReturn reportEjectability(bool *value) override { *value = true; return kIOReturnSuccess; }
    IOReturn reportMaxValidBlock(UInt64 *value) override { *value = blocks - 1; return kIOReturnSuccess; }
    IOReturn reportMediaState(bool *present, bool *changed) override
    {
        *present = !ejected;
        if (changed) *changed = false;
        return kIOReturnSuccess;
    }
    IOReturn reportRemovability(bool *value) override { *value = removable; return kIOReturnSuccess; }
    IOReturn reportWriteProtection(bool *value) override { *value = locked; return kIOReturnSuccess; }
    IOReturn doSynchronize(UInt64, UInt64, IOOptionBits) override;
    IOReturn doAsyncReadWrite(IOMemoryDescriptor *, UInt64, UInt64, IOStorageAttributes *, IOStorageCompletion *) override;
};
OSDefineMetaClassAndStructors(SurfaceUsbDisk, IOBlockStorageDevice)

namespace {

struct Request {
    Request *next;
    SurfaceUsbDisk *disk;                                   // held
    IOMemoryDescriptor *memory;                             // held; nullptr: write the stick's cache out
    UInt64 block, count, done;
    IOStorageCompletion completion;                         // or, without memory, a waiting thread
    volatile IOReturn *result;
};
constexpr unsigned kRequests = 64, kDisks = 4, kPieces = 8;
constexpr uint64_t kShowAfter = 60;                         // seconds after the start: the system looks for its own volumes first

IOLock *gLock;
Request gRequest[kRequests], *gFree, *gFirst, **gLast = &gFirst;
SurfaceUsbDisk *gDisk[kDisks];
uint8_t *gPiece;                                            // ordinary memory between the request's and the controller's
uint32_t gSeen, gErrors;
bool gFailed;

bool prepare()
{
    if (gPiece) return true;
    if (gFailed) return false;
    gFailed = true;
    unsigned wanted = 1;                                    // surface-usb-disk=0: mice and keyboards only
    if (PE_parse_boot_argn("surface-usb-disk", &wanted, sizeof(wanted)) && !wanted) return false;
    gLock = IOLockAlloc();
    uint8_t *piece = static_cast<uint8_t *>(IOMallocData(USB_STORAGE_BYTES));
    if (!gLock || !piece) return false;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return false;
    surface_usb_disk_static_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return false;
    for (Request &r : gRequest) { r.next = gFree; gFree = &r; }
    gPiece = piece;
    gFailed = false;
    return true;
}

// The controller's memory is uncached: aligned eight-byte loads and stores only.
void fromStick(const uint8_t *from, uint32_t bytes)
{
    for (uint32_t at = 0; at < bytes; at += 8)
        *reinterpret_cast<uint64_t *>(gPiece + at) = *reinterpret_cast<const volatile uint64_t *>(from + at);
}
void toStick(uint8_t *to, uint32_t bytes)
{
    for (uint32_t at = 0; at < bytes; at += 8)
        *reinterpret_cast<volatile uint64_t *>(to + at) = *reinterpret_cast<const uint64_t *>(gPiece + at);
}

// gLock held. Waits for a free entry; the port's thread, which frees them, never asks for one.
Request *take(SurfaceUsbDisk *disk)
{
    while (disk->storage && !gFree) IOLockSleep(gLock, &gFree, THREAD_UNINT);
    if (!disk->storage) return nullptr;
    Request *r = gFree;
    gFree = r->next;
    *r = {};
    disk->retain();
    r->disk = disk;
    return r;
}
void put(Request *r)
{
    *gLast = r;
    gLast = &r->next;
    IOLockWakeup(gLock, &gFirst, true);
}

void finish(Request *r, IOReturn result)
{
    const Request kept = *r;
    IOLockLock(gLock);
    r->next = gFree;
    gFree = r;
    IOLockWakeup(gLock, &gFree, false);
    if (kept.result) {
        *kept.result = result;
        IOLockWakeup(gLock, const_cast<IOReturn *>(kept.result), false);
    }
    if (result) ++gErrors;
    IOLockUnlock(gLock);
    if (kept.memory) {
        IOStorageCompletion completion = kept.completion;
        kept.memory->release();
        completion.action(completion.target, completion.parameter, result, kept.done);
    }
    kept.disk->release();
}

// One piece of a request. True: it is finished, with *result.
bool step(Request *r, usb_storage *s, IOReturn *result)
{
    int moved;
    if (!r->memory) {
        moved = usb_storage_sync(s);
    } else {
        const bool reading = r->memory->getDirection() == kIODirectionIn;
        const UInt64 left = r->count - r->done / s->block, most = USB_STORAGE_BYTES / s->block;
        const uint32_t count = static_cast<uint32_t>(left < most ? left : most), bytes = count * s->block;
        if (!reading) {
            if (r->memory->readBytes(r->done, gPiece, bytes) != bytes) { *result = kIOReturnVMError; return true; }
            toStick(s->buffer, bytes);
        }
        moved = usb_storage_move(s, r->block + r->done / s->block, count, reading);
        if (!moved && reading) {
            fromStick(s->buffer, bytes);
            if (r->memory->writeBytes(r->done, gPiece, bytes) != bytes) { *result = kIOReturnVMError; return true; }
        }
        if (!moved) {
            r->done += bytes;
            if (left > count) return false;
        }
    }
    if (moved < 0) s->broken = 1;                           // usb_hid.c starts the device anew
    *result = moved ? kIOReturnIOError : kIOReturnSuccess;
    return true;
}

}  // namespace

IOReturn SurfaceUsbDisk::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, IOStorageAttributes *,
                                          IOStorageCompletion *completion)
{
    if (!buffer || !completion || !completion->action || !count || block >= blocks || count > blocks - block ||
        buffer->getLength() < count * blockSize || (buffer->getDirection() != kIODirectionIn && buffer->getDirection() != kIODirectionOut))
        return kIOReturnBadArgument;
    if (locked && buffer->getDirection() == kIODirectionOut) return kIOReturnNotWritable;
    if (ejected) return kIOReturnNoMedia;
    IOLockLock(gLock);
    Request *r = take(this);
    if (r) {
        buffer->retain();
        r->memory = buffer;
        r->block = block;
        r->count = count;
        r->completion = *completion;
        put(r);
    }
    IOLockUnlock(gLock);
    return r ? kIOReturnSuccess : kIOReturnNotAttached;
}

IOReturn SurfaceUsbDisk::doSynchronize(UInt64, UInt64, IOOptionBits)
{
    if (locked || ejected) return kIOReturnSuccess;
    volatile IOReturn result = kIOReturnBusy;
    IOLockLock(gLock);
    Request *r = take(this);
    if (r) {
        r->result = &result;
        put(r);
        while (result == kIOReturnBusy) IOLockSleep(gLock, const_cast<IOReturn *>(&result), THREAD_UNINT);
    }
    IOLockUnlock(gLock);
    return r ? result : kIOReturnNotAttached;
}

IOReturn SurfaceUsbDisk::doEjectMedia()
{
    const IOReturn result = doSynchronize(0, 0, 0);
    if (!result) ejected = true;
    IOLog("Surface USB disk: ejected, result=%x\n", unsigned(result));
    return result;
}

// The logs of a system on the internal disk go to the USB system disk without the file systems (SurfaceInstall.cpp): the same list, one
// request at a time, each waited for.
static_assert(kSurfaceSticks == kDisks, "a place for each disk");
void *surface_stick_hold(unsigned place, uint64_t *blocks, uint32_t *blockSize)
{
    if (!gPiece || place >= kDisks) return nullptr;
    IOLockLock(gLock);
    SurfaceUsbDisk *disk = gDisk[place];
    if (disk && (!disk->storage || disk->ejected || disk->storage->protected_)) disk = nullptr;
    if (disk) {
        *blocks = disk->storage->blocks;
        *blockSize = disk->storage->block;
        disk->retain();
    }
    IOLockUnlock(gLock);
    return disk;
}
bool surface_stick_move(void *stick, uint64_t block, uint32_t count, uint8_t *bytes, bool reading)
{
    struct Wait { volatile IOReturn result; uint64_t moved; } wait = {kIOReturnBusy, 0};
    SurfaceUsbDisk *disk = static_cast<SurfaceUsbDisk *>(stick);
    UInt64 size = 0;
    disk->reportBlockSize(&size);
    const uint64_t length = count * size;
    if (!length || length > USB_STORAGE_BYTES) return false;
    IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddress(bytes, length, reading ? kIODirectionIn : kIODirectionOut);
    if (!memory) return false;
    IOStorageCompletion done = {};
    done.target = &wait;
    done.action = [](void *target, void *, IOReturn result, UInt64 moved) {
        Wait *w = static_cast<Wait *>(target);
        IOLockLock(gLock);
        w->moved = moved;
        w->result = result;
        IOLockWakeup(gLock, w, false);
        IOLockUnlock(gLock);
    };
    bool ok = memory->prepare() == kIOReturnSuccess;
    if (ok) {
        ok = disk->doAsyncReadWrite(memory, block, count, nullptr, &done) == kIOReturnSuccess;
        if (ok) {
            IOLockLock(gLock);
            while (wait.result == kIOReturnBusy) IOLockSleep(gLock, &wait, THREAD_UNINT);
            IOLockUnlock(gLock);
            ok = wait.result == kIOReturnSuccess && wait.moved == length;
        }
        memory->complete();
    }
    memory->release();
    return ok;
}
bool surface_stick_sync(void *stick)
{
    SurfaceUsbDisk *disk = static_cast<SurfaceUsbDisk *>(stick);
    return !disk->ejected && disk->doSynchronize(0, 0, 0) == kIOReturnSuccess;
}
void surface_stick_drop(void *stick) { static_cast<SurfaceUsbDisk *>(stick)->release(); }

extern "C" int surface_usb_apple_due(void);               // SurfaceUsbInput.cpp

extern "C" void *usb_storage_attach(usb_storage *s, uint32_t vendor, uint32_t product)
{
    // A port that goes to macOS's own driver in a moment: a stick mounted here now would be taken from under the system then.
    if (surface_usb_apple_due()) {
        IOLog("Surface USB disk: %04x:%04x is left for macOS's own driver, which gets the port in a moment\n", vendor, product);
        return nullptr;
    }
    if (!prepare()) {
        IOLog("Surface USB disk: class not registered, or switched off\n");
        return nullptr;
    }
    unsigned slot = 0;
    while (slot < kDisks && gDisk[slot]) ++slot;
    SurfaceUsbDisk *disk = slot < kDisks ? new SurfaceUsbDisk : nullptr;
    IOService *platform = IOService::getPlatform();
    bool attached = false, started = false;
    if (disk && disk->init(nullptr) && disk->describe(s)) {
        attached = disk->attach(platform);
        started = attached && disk->start(platform);
    }
    // The stick's own number (serial) is neither read nor logged.
    IOLog("Surface USB disk: %04x:%04x, %llu MiB in blocks of %u, write protected=%u: attached=%u started=%u\n", vendor, product,
          static_cast<unsigned long long>(s->blocks * s->block >> 20), s->block, s->protected_, unsigned(attached), unsigned(started));
    if (!started) {
        if (attached) disk->detach(platform);
        OSSafeReleaseNULL(disk);
        return nullptr;
    }
    ++gSeen;
    gDisk[slot] = disk;                                     // shown by surface_usb_disk_serve
    return disk;
}

extern "C" void usb_storage_detach(void *client)
{
    auto *disk = static_cast<SurfaceUsbDisk *>(client);
    IOLog("Surface USB disk: gone, %llu KiB read, %llu written, %u refused\n", static_cast<unsigned long long>(disk->storage->moved[0] >> 10),
          static_cast<unsigned long long>(disk->storage->moved[1] >> 10), disk->storage->refused);
    IOLockLock(gLock);
    disk->storage = nullptr;
    for (SurfaceUsbDisk *&d : gDisk) if (d == disk) d = nullptr;
    IOLockWakeup(gLock, &gFree, false);                     // threads waiting in take() for this disk give up
    IOLockUnlock(gLock);
    disk->terminate();                                      // does not wait; what is still in the list ends with an error
    disk->release();
}

// On the port's thread, after each look at the port: a few pieces of the first request. True: there is more to do.
extern "C" bool surface_usb_disk_serve(void)
{
    if (!gPiece) return false;
    clock_sec_t up = 0;
    clock_nsec_t rest = 0;
    clock_get_system_nanotime(&up, &rest);
    for (SurfaceUsbDisk *d : gDisk)
        if (d && !d->shown && uint64_t(up) >= kShowAfter) {
            d->shown = true;
            d->registerService();
        }
    for (unsigned n = 0; n < kPieces; ++n) {
        IOLockLock(gLock);
        Request *r = gFirst;
        usb_storage *s = r ? r->disk->storage : nullptr;
        IOLockUnlock(gLock);
        if (!r) return false;
        IOReturn result = kIOReturnNotAttached;
        if (s && !s->broken && !step(r, s, &result)) continue;
        IOLockLock(gLock);
        gFirst = r->next;
        if (!gFirst) gLast = &gFirst;
        IOLockUnlock(gLock);
        finish(r, result);
        if (s && s->broken) return true;
    }
    return true;
}

// The port's thread rests, until a request comes or the time is over.
extern "C" void surface_usb_disk_wait(uint32_t milliseconds)
{
    if (!gPiece) {
        IOSleep(milliseconds);
        return;
    }
    AbsoluteTime until;
    clock_interval_to_deadline(milliseconds, kMillisecondScale, &until);
    IOLockLock(gLock);
    if (!gFirst) IOLockSleepDeadline(gLock, &gFirst, until, THREAD_UNINT);
    IOLockUnlock(gLock);
}

extern "C" void surface_usb_disk_report(void)
{
    if (gSeen) IOLog("Surface USB disk: %u seen, %u requests failed\n", gSeen, gErrors);
}
