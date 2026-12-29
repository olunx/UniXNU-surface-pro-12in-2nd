// SPDX-License-Identifier: BSD-2-Clause-Patent
// The cameras for macOS: a service the camera extension (package/camera) opens for pictures. Off unless the switch `camera` is
// given (surface-on=...,camera:1); without it nothing is published and macOS has no camera, as before. Written 2026-12-27, not
// run on the machine.
//
// The shape is that of the OPPO Pad Mini port's camera service (GuangYiDing/OPPO-Pad-Mini-macOS-Release,
// board/opd2515/package/Opd2515CameraService.cpp and Opd2515CameraUse.h, BSD-2-Clause-Patent), which runs under the same macOS:
// a read-only mapping of the pictures' memory and a few calls with numbers alone. The pictures themselves come from this
// port's own camera code (SurfaceCamera.cpp).
//
// Who may open it. macOS asks the person before a program gets pictures, and CoreMediaIO keeps to the answer; this service
// does not know the answer, so it serves the camera extension behind CoreMediaIO and nobody else. A program counts as that when
// it holds com.apple.private.cmio.extension.configuration, which macOS lets no program claim that is neither Apple's nor in
// the owner's trust record, and names this client class among its user-client exceptions. Being root is no such right. One
// client at a time; when it goes, by a call or by dying, the stream stops and the sensor and its light go off.
//
// Calls (scalars alone):
//   0  what there is         -> ABI (1), cameras the board's wiring is known for (bit 0 front, bit 1 rear), bytes of the mapping
//   1  start {camera}        -> width, height, bytes a row, bytes a picture (ten-bit raw, four pixels in five bytes)
//   2  stop
//   3  wait {last, ms}       -> number, offset in the mapping, time in ns; kIOReturnTimeout when none came
//   4  count {eight numbers} the client's own count of its work on the running stream, for the log at the stream's end (2026-12-28):
//                            pictures handed on, not handed on, and microseconds: copies, colour, longest colour, handing on,
//                            longest handing on, longest between two handed on
//   5  colour {eight numbers} what the last picture's colour was made from, for the log too
//   6  light {thousandths of a picture's time, gain in sixteenths} for the sensor from the next picture on (2026-12-28: until then one
//                            fixed exposure, and every picture dark and grey in a room; build bbe8316, boot 46)
// Memory type 0: the pictures' memory, read-only.
#include "SurfaceSwitch.h"
#include "surface_camera.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSString.h>
#include <sys/proc.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
void surface_camera_service_static_init(void) __asm__("__GLOBAL__sub_I_SurfaceCameraService.cpp");
void surface_camera_stream_ready(void);
int surface_camera_stream_start(unsigned which, uint32_t out[4]);
void surface_camera_stream_stop(void);
int surface_camera_stream_wait(uint64_t last, uint32_t ms, uint64_t out[3]);
void surface_camera_stream_told(const uint64_t said[8]);
void surface_camera_stream_seen(const uint64_t seen[8]);
int surface_camera_stream_light(uint32_t permille, uint32_t gain16);
unsigned surface_camera_known(void);
void surface_camera_service_probe(void);
}

namespace {
constexpr char kRightExtension[] = "com.apple.private.cmio.extension.configuration";
constexpr char kRightClasses[] = "com.apple.security.exception.iokit-user-client-class";
constexpr char kClientClass[] = "SurfaceCameraClient";
uint32_t gOpen;                                             // one client

bool mayOpen(task_t task)
{
    OSObject *extension = IOUserClient::copyClientEntitlement(task, kRightExtension);
    OSObject *classes = IOUserClient::copyClientEntitlement(task, kRightClasses);
    const OSArray *list = OSDynamicCast(OSArray, classes);
    bool named = false;
    for (unsigned i = 0; list && !named && i < list->getCount(); ++i) {
        const OSString *entry = OSDynamicCast(OSString, list->getObject(i));
        named = entry && entry->isEqualTo(kClientClass);
    }
    const bool yes = extension == kOSBooleanTrue && named;
    OSSafeReleaseNULL(extension);
    OSSafeReleaseNULL(classes);
    return yes;
}
}  // namespace

class SurfaceCameraClient final : public IOUserClient {
    OSDeclareDefaultStructors(SurfaceCameraClient)
    bool mine_ = false, streaming_ = false;

    void let()
    {
        if (streaming_) surface_camera_stream_stop();
        streaming_ = false;
        if (mine_) __atomic_store_n(&gOpen, 0u, __ATOMIC_RELEASE);
        mine_ = false;
    }

public:
    bool initWithTask(task_t task, void *security, UInt32 type) override
    {
        if (!mayOpen(task)) {
            static uint32_t refused;
            if (__atomic_fetch_add(&refused, 1u, __ATOMIC_RELAXED) < 8) {
                char name[32] = {};
                proc_selfname(name, sizeof(name));
                IOLog("Surface camera: %s[%d] may not open the cameras: only the camera extension may\n", name, proc_selfpid());
            }
            return false;
        }
        uint32_t none = 0;
        if (!__atomic_compare_exchange_n(&gOpen, &none, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return false;
        mine_ = true;
        if (!IOUserClient::initWithTask(task, security, type)) {
            let();
            return false;
        }
        // A wait must not hold up a stop or the client's end.
        setProperty("IOUserClientDefaultLocking", kOSBooleanFalse);
        return true;
    }

    void stop(IOService *provider) override
    {
        let();
        IOUserClient::stop(provider);
    }

    void free() override
    {
        let();
        IOUserClient::free();
    }

    IOReturn clientClose() override
    {
        let();
        if (getProvider()) terminate();
        return kIOReturnSuccess;
    }

    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override
    {
        if (!memory || !options || type != 0) return kIOReturnBadArgument;
        // The memory the camera code maps the same way (SurfaceCamera.cpp): ordinary memory a device writes, not device registers.
        IODeviceMemory *pictures = IODeviceMemory::withRange(CAM_MEMORY, CAM_MEMORY_BYTES);
        if (!pictures) return kIOReturnNoMemory;
        *memory = pictures;
        *options = kIOMapReadOnly | kIOMapWriteCombineCache;
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) override
    {
        if (!a || a->structureInputSize || a->structureOutputSize || a->structureInputDescriptor || a->structureOutputDescriptor) return kIOReturnBadArgument;
        const uint64_t *in = a->scalarInput;
        uint64_t *out = a->scalarOutput;
        if (selector == 0 && a->scalarInputCount == 0 && a->scalarOutputCount == 3) {
            out[0] = 1;
            out[1] = surface_camera_known();
            out[2] = CAM_MEMORY_BYTES;
            return kIOReturnSuccess;
        }
        if (selector == 1 && a->scalarInputCount == 1 && a->scalarOutputCount == 4) {
            if (in[0] >= CAM_COUNT || streaming_) return kIOReturnBadArgument;
            uint32_t shape[4] = {};
            const int r = surface_camera_stream_start(static_cast<unsigned>(in[0]), shape);
            if (r) return r == 1 ? kIOReturnBusy : kIOReturnNotReady;
            streaming_ = true;
            for (unsigned i = 0; i < 4; ++i) out[i] = shape[i];
            return kIOReturnSuccess;
        }
        if (selector == 2 && a->scalarInputCount == 0 && a->scalarOutputCount == 0) {
            if (streaming_) surface_camera_stream_stop();
            streaming_ = false;
            return kIOReturnSuccess;
        }
        if (selector == 3 && a->scalarInputCount == 2 && a->scalarOutputCount == 3) {
            if (!streaming_) return kIOReturnNotOpen;
            const int r = surface_camera_stream_wait(in[0], in[1] > 1000 ? 1000u : static_cast<uint32_t>(in[1]), out);
            return r == 0 ? kIOReturnSuccess : r == 1 ? kIOReturnTimeout : kIOReturnOffline;
        }
        if (selector == 4 && a->scalarInputCount == 8 && a->scalarOutputCount == 0) {
            if (!streaming_) return kIOReturnNotOpen;
            surface_camera_stream_told(in);
            return kIOReturnSuccess;
        }
        if (selector == 5 && a->scalarInputCount == 8 && a->scalarOutputCount == 0) {
            if (!streaming_) return kIOReturnNotOpen;
            surface_camera_stream_seen(in);
            return kIOReturnSuccess;
        }
        if (selector == 6 && a->scalarInputCount == 2 && a->scalarOutputCount == 0) {
            if (!streaming_) return kIOReturnNotOpen;
            if (in[0] > 1000 || in[1] > 1000) return kIOReturnBadArgument;
            return surface_camera_stream_light(static_cast<uint32_t>(in[0]), static_cast<uint32_t>(in[1])) ? kIOReturnBadArgument : kIOReturnSuccess;
        }
        return kIOReturnBadArgument;
    }
};
OSDefineMetaClassAndStructors(SurfaceCameraClient, IOUserClient)

class SurfaceCamera final : public IOService {
    OSDeclareDefaultStructors(SurfaceCamera)

    IOReturn connect(task_t task, void *security, UInt32 type, IOUserClient **out)
    {
        if (!out) return kIOReturnBadArgument;
        *out = nullptr;
        if (!task || isInactive()) return kIOReturnNotReady;
        SurfaceCameraClient *client = OSTypeAlloc(SurfaceCameraClient);
        if (!client) return kIOReturnNoMemory;
        if (!client->initWithTask(task, security, type)) {
            client->release();
            return kIOReturnNotPermitted;
        }
        if (!client->attach(this) || !client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        *out = client;
        return kIOReturnSuccess;
    }

public:
    IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *, IOUserClient **out) override { return connect(task, security, type, out); }
    IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override { return connect(task, security, type, out); }
};
OSDefineMetaClassAndStructors(SurfaceCamera, IOService)

// With the port's other drivers, when the display has started (YogaDisplay.cpp), and not where the system disk starts: that is
// before the kernel's device layer is up, and registering a class there stopped the start (boot 31 of 2026-12-27, key 3, build
// c0c3b2d: a kernel data abort at address 0 a second and a half in, right after "Surface power: handler installed"; the same
// moment's own report has no service iterator yet). Nothing of the cameras is touched here.
//
// And in a thread of its own, ten seconds on, as the backlight and the battery register theirs: called straight from the display's
// start it stopped the start again (boot 34 of 2026-12-27, build 0404359: no line of this file's, and from then on neither
// "Surface backlight: published" nor "Surface battery: published", which come from threads that register classes; the starting
// thread never went on to the disk). Registering a class takes the class loader's lock and then asks the kext list; on the starting
// thread, while the display's own driver is being matched, that waited for ever and held the lock the others needed. Nothing needs
// this service before somebody has logged in.
namespace {
void publish(void *, wait_result_t)
{
    IOSleep(10000);
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (handle) surface_camera_service_static_init();
    const bool ready = handle && OSMetaClass::postModLoad(handle) == kOSReturnSuccess;
    SurfaceCamera *service = ready ? OSTypeAlloc(SurfaceCamera) : nullptr;
    if (!service || !service->init() || !service->attach(IOService::getPlatform())) {
        IOLog("Surface camera: no service for macOS (class=%u)\n", unsigned(ready));
        thread_terminate(current_thread());
    }
    surface_camera_stream_ready();
    service->setName("SurfaceCamera");
    service->registerService();
    IOLog("Surface camera: service for macOS's camera extension published (cameras known: %x)\n", surface_camera_known());
    thread_terminate(current_thread());
}
}  // namespace

void surface_camera_service_probe(void)
{
    static uint32_t once;
    if (surfaceSwitch("camera", 1) != 1u || __atomic_exchange_n(&once, 1u, __ATOMIC_ACQ_REL)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(publish, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else IOLog("Surface camera: no thread for the service: no cameras for macOS in this start\n");
}
