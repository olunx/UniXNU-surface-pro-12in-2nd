// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Surface Pro 12-inch's cameras as cameras of macOS: a CoreMediaIO camera extension. Written 2026-12-27 without a Mac to
// compile it on and without the machine; tools/build-camera.py builds it and leaves it out when it does not compile.
//
// How macOS comes to use it is the OPPO Pad Mini port's way (GuangYiDing/OPPO-Pad-Mini-macOS-Release, tools/tablet/OPDCamera,
// BSD-2-Clause-Patent), which runs under the same macOS 27.3: the bundle is not activated as a system extension; a job of the
// logged-in user names it to CoreMediaIO's register assistant (the job's LaunchEvents), and its rights are those of its own
// signature, which the owner's trust record makes valid. The classes below are the ones CoreMediaIO's public interface asks
// of every camera extension (provider, device, stream). No program of Apple's is changed.
//
// The pictures come from this port's kernel (package/yoga-usb/SurfaceCameraService.cpp): ten-bit raw as the sensor sends it,
// in memory the kernel maps here read-only. One picture is copied out at once (the kernel's writer comes round to its place
// again), made colour by the port's own conversion (package/yoga-usb/surface_colour.c, the same code the kernel's test uses)
// and handed to CoreMediaIO as BGRA. Nothing of a picture is written anywhere or logged; the log has counts alone. The sensor
// is on, and its light with it, only while a program has the stream started.
//
// 2026-12-28, after its first run on the machine (build e534c46, boot 43): QuickTime Player showed and recorded the front camera,
// in jerks, and Photo Booth ended by itself as it listed the cameras (an exception out of -[NSString hasSuffix:], whose
// argument was nothing). Two things follow here. Every camera now has a legacy device name, as the OPPO Pad Mini port's have
// (its OPDCameraExtension.mm gives one; this file gave none), and the cameras can be described to macOS in a second way, as any
// added camera is and not as built into the machine (kern.surface_camera_way=1, read once as this program starts; the
// start-up job sets it when Photo Booth has ended by itself with the first way, tools/build-wifi-log.py). And this program
// counts where a picture's time goes (the copy, the colour, the handing on, the longest time between two) and gives the
// kernel the numbers before it stops a stream; the kernel's log has them at the stream's end.
//
// Later that day, after its second run (build aa133c7, boot 44): 271 of 334 pictures reached QuickTime Player, and the count
// said where the time goes: a picture's copy out of the kernel's memory took 36 ms, its colour 5 ms. That memory is mapped
// without the processor's cache (the camera's hardware writes it), and one core reads such memory at about 70 MB a second; a
// picture every 33 ms cannot be kept up with so. The copy is now made by six threads at once, a sixth of the picture each
// (the six cores read independently of each other), as the colour already was by four. The owner also saw wrong colours all
// along. The sensor's window was not set as Linux sets it (surface_camera.c has that now); to find out by eye if it is still
// wrong, the pattern can be given by hand (kern.surface_camera_pattern, read as a stream starts), and the kernel's log gets
// what the last picture's colour was made from (the four places' means, the weights, the pattern). And the second way of
// describing the cameras did not keep Photo Booth from ending by itself: it stays, by hand only.
//
// The same evening, before that build was made: Photo Booth still has no known cause here, and it runs with the cameras of
// the OnePlus Pad 2 Pro port (yzddmr6/onepluspad-2pro-macos, userland/camera-extension, BSD-2-Clause-Patent, on the same
// macOS). Its extension tells macOS four things this one told differently, and this one now tells them the same way: a
// camera's legacy name is its identifier's own text (this file had names of its own, and none before that); a camera says
// that it is not suspended; a stream says its longest frame duration as well as the one in use; and only the front camera
// is described as built in, the rear one as another kind of camera (that port's note: the front one then stays the default,
// the rear one can be chosen everywhere). Its maker's name is not taken over: that port calls itself Apple there, so that
// macOS counts the cameras as Apple's own built-in ones; this one keeps its own name.
#import <CoreMedia/CoreMedia.h>
#import <CoreMediaIO/CoreMediaIO.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/audio/IOAudioTypes.h>
#import <os/log.h>

#include <atomic>
#include <cstring>
#include <mach/mach.h>
#include <mutex>
#include <sys/sysctl.h>
#include <thread>
#include <vector>

extern "C" {
#include "surface_colour.h"
}

//
// 2026-12-28, after build bbe8316 on the machine (boot 46): every picture reached QuickTime Player (1089 of 1089, 15 ms of work each,
// 67 ms the longest between two), the recording is right, and the live picture still goes in jerks; all of it is greyish; Photo
// Booth still ends by itself. What is changed:
//   the time of a picture is when the sensor finished it, by the kernel's clock, no longer when this program was done with it: the
//     work takes a different time for each, so pictures 33 ms apart were labelled 25 to 40 ms apart, and a live view shows a picture
//     at the time its label says, while a recording keeps them all;
//   the pictures are what macOS works with itself, two planes of BT.709 (420v), 1280x720 first and 1920x1080 as the second choice,
//     and say so; they were BGRA of 1920x1080 without a word on their colours, and macOS made 1280x720 420v of each (the GPU's own
//     list of surfaces in the log);
//   the first picture and lost ones are announced as breaks, and each picture's temporary objects go with it.
// All four are as the OnePlus Pad 2 Pro port's extension does it (named above), whose live picture is smooth. That one of them
// is what makes the jerks is likely and not shown.
//   The colours: surface_colour.c. The exposure follows the light, by the kernel's call 6.
//   kern.surface_camera_way=2: no cameras at all, for one question: does Photo Booth stay open then?
//
// 2026-12-28, after build e40043d on the machine (boot 47): the live picture is smooth and its colours are right; a recording stopped as it began
// and QuickTime Player gave an error, and 153 of 485 pictures were not handed on, five seconds' worth, the time the recording was
// tried for. No more than eight pictures could be under way: programs that show a picture give it back at once, but the
// processor's video encoder keeps several to compare, and now that the pictures are of the kind it takes as they are, it keeps these very ones. It
// waited for the ninth, and none came until it gave one back. Now 48 may be under way (the OnePlus Pad 2 Pro port has 24).
//   The owner found the picture the wrong way round. It is as the sensor sees it, as others see one, and QuickTime Player shows it so on a Mac
//   too, where people ask for the same; Photo Booth and video calls turn their own preview round themselves. So nothing is turned here
//   (writing would read backwards in every recording); kern.surface_camera_mirror=1 turns the front camera's picture for who wants it.
//   Photo Booth ends with no cameras listed too: it is not the cameras (patches/adreno-metal/0003-core-image-kernels.patch).
//
// 2026-12-29, after build 9086de5 on the machine (boot 50): Photo Booth shows the rear camera live and of the front one the first picture only, for as
// long as it runs, and again after changing over and back. This program handed on every picture of both (1268 of 1268), QuickTime Player shows the
// front one live, and the two are made by the same code here; macOS is told two things about the front one that it is not told about the
// rear one: that it is built in (its transport), and that it is the one to begin with. So now both are the same kind of camera, the rear one's,
// and the front one is still the one to begin with; kern.surface_camera_way=3 has the front one built in, as before. More memory
// at the start, so that a program sees a surface again later. The Metal plug-in has the other half (patches/adreno-metal/0005).
static os_log_t gLog;

namespace {
constexpr uint32_t kRawWidth = 1920, kRawHeight = 1080;     // cut from the middle of the sensor's picture
struct Shape { uint32_t width, height; int thirds; };
// What is offered of it: three pixels made two, or as it is; the whole width, or the middle 1440 or 1620 of it. The two of 4:3 since 2026-12-29:
// with 16:9 alone Photo Booth, whose view is 3:2, drew the picture at the top of its view with a white band under it and said in the log
// that a transform of its own "contains NAN values" (build 4ee52ed, the owner's photo). The OnePlus Pad 2 Pro port, where Photo Booth is
// reported right, offers 1280x720 with 1280x960 and 640x480 (userland/camera-extension/ErhaiCameraExtension.m, 4c19514f).
// Build 1621796 on the machine: with the two of 4:3 offered Photo Booth still took 1920x1080 (the largest) and the band stayed. So that
// it can be tried without the largest: kern.surface_camera_wide=0 leaves 1920x1080 out (the largest was 1440x1080 then). The
// shapes are fixed when this program starts, so it ends itself, when no camera runs, once that setting differs from the one it started
// with; macOS starts it again for the next program that wants a camera.
// Build 9366261 on the machine: with 1920x1080 left out Photo Booth took 1440x1080 ("surface-pictures: the last of format 10,
// 1440x1080"), its log still spoke of the transform, and the band stayed. Its view is 3:2, and so is this machine's screen: the two of
// 3:2 (the middle 1620 of the width) are the last, so that with kern.surface_camera_wide=0 the largest one is 1620x1080 and Photo Booth
// has nothing to cut or to fit.
constexpr Shape kShapes[] = {{1280, 720, 1}, {1920, 1080, 0}, {960, 720, 1}, {1440, 1080, 0}, {1080, 720, 1}, {1620, 1080, 0}};
constexpr size_t kShapeCount = sizeof(kShapes) / sizeof(kShapes[0]);
std::atomic<int> gRunning{0};                               // streams that run
int wideNow()
{
    int read = 1;
    size_t size = sizeof(read);
    return sysctlbyname("kern.surface_camera_wide", &read, &size, nullptr, 0) != 0 || read != 0;
}
const int gWide = wideNow();                                // as this program found it
bool offered(size_t n) { return gWide || kShapes[n].width != 1920; }
constexpr int kBuffers = 24;                                // pictures' memory made at the start (as the OnePlus Pad 2 Pro port has it: 33 MB)
constexpr int kMostBuffers = 48;                            // at most so many pictures under way to programs: 66 MB of 1280x720
constexpr uint16_t kNoLight = 64;                           // of 1023: this machine's dark pictures (the kernel's colour line shows it)
constexpr size_t kSlices = 4;
constexpr size_t kCopies = 6;                               // threads copying a picture: one for each core

int mirror();                                               // below: 1 with kern.surface_camera_mirror
surface_colour_pattern pattern();                           // below: the port's own reading, or one given by hand

// The kernel's service (SurfaceCameraService.cpp): calls with numbers alone, and the pictures' memory.
class Kernel {
    io_connect_t connection_ = IO_OBJECT_NULL;
    const uint8_t *memory_ = nullptr;
    size_t bytes_ = 0;

public:
    bool open()
    {
        if (connection_ != IO_OBJECT_NULL) return true;
        io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("SurfaceCamera"));
        if (service == IO_OBJECT_NULL) return false;
        kern_return_t r = IOServiceOpen(service, mach_task_self(), 0, &connection_);
        IOObjectRelease(service);
        if (r != KERN_SUCCESS) {
            connection_ = IO_OBJECT_NULL;
            return false;
        }
        mach_vm_address_t at = 0;
        mach_vm_size_t size = 0;
        r = IOConnectMapMemory64(connection_, 0, mach_task_self(), &at, &size, kIOMapAnywhere | kIOMapReadOnly);
        if (r != KERN_SUCCESS || !at) {
            IOServiceClose(connection_);
            connection_ = IO_OBJECT_NULL;
            return false;
        }
        memory_ = reinterpret_cast<const uint8_t *>(static_cast<uintptr_t>(at));
        bytes_ = static_cast<size_t>(size);
        return true;
    }

    // Bit 0: the front camera is there, bit 1: the rear one. 0 without the service (the kernel's switch is off).
    uint32_t cameras()
    {
        uint64_t out[3] = {};
        uint32_t count = 3;
        if (!open() || IOConnectCallScalarMethod(connection_, 0, nullptr, 0, out, &count) != KERN_SUCCESS || out[0] != 1) return 0;
        return static_cast<uint32_t>(out[1]) & 3u;
    }

    bool start(uint32_t which, surface_colour_raw *shape, uint32_t *pictureBytes)
    {
        const uint64_t in[1] = { which };
        uint64_t out[4] = {};
        uint32_t count = 4;
        if (!open() || IOConnectCallScalarMethod(connection_, 1, in, 1, out, &count) != KERN_SUCCESS) return false;
        shape->bytes = nullptr;
        shape->width = static_cast<uint32_t>(out[0]);
        shape->height = static_cast<uint32_t>(out[1]);
        shape->stride = static_cast<uint32_t>(out[2]);
        shape->pattern = pattern();                         // both sensors green red / blue green, unless given by hand
        *pictureBytes = static_cast<uint32_t>(out[3]);
        const bool fits = shape->width >= kRawWidth && shape->height >= kRawHeight && *pictureBytes && *pictureBytes <= bytes_ &&
            static_cast<uint64_t>(shape->stride) * shape->height <= *pictureBytes;
        if (!fits) stop();
        return fits;
    }

    void stop()
    {
        if (connection_ != IO_OBJECT_NULL) IOConnectCallScalarMethod(connection_, 2, nullptr, 0, nullptr, nullptr);
    }

    // How long the sensor is to gather light, in thousandths of a picture's time, and its gain in sixteenths (call 6; an older kernel has none).
    void light(uint32_t permille, uint32_t gain16)
    {
        const uint64_t in[2] = { permille, gain16 };
        if (connection_ != IO_OBJECT_NULL) IOConnectCallScalarMethod(connection_, 6, in, 2, nullptr, nullptr);
    }

    // 0: a picture, copied to `to` (the copy took *copyNs), finished by the sensor at *at; 1: none yet; -1: the stream has ended.
    int next(uint64_t *last, uint32_t pictureBytes, uint8_t *to, uint64_t *copyNs, uint64_t *at)
    {
        const uint64_t in[2] = { *last, 200 };
        uint64_t out[3] = {};
        uint32_t count = 3;
        const kern_return_t r = IOConnectCallScalarMethod(connection_, 3, in, 2, out, &count);
        if (r == kIOReturnTimeout) return 1;
        if (r != KERN_SUCCESS) return -1;
        *last = out[0];
        *at = out[2];                                       // ns of the clock CLOCK_UPTIME_RAW and the host time clock count by
        if (out[1] > bytes_ || pictureBytes > bytes_ - out[1]) return 1;
        const uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        const uint8_t *picture = memory_ + out[1];
        // Whole cache lines to each thread; the last takes what is left.
        dispatch_apply(kCopies, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^(size_t part) {
            const size_t begin = (static_cast<size_t>(pictureBytes) * part / kCopies) & ~static_cast<size_t>(63);
            const size_t end = part + 1 == kCopies ? pictureBytes : (static_cast<size_t>(pictureBytes) * (part + 1) / kCopies) & ~static_cast<size_t>(63);
            memcpy(to + begin, picture + begin, end - begin);
        });
        *copyNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from;
        return 0;
    }

    // This program's own count of its work on the stream, for the kernel's log (the service's call 4): numbers alone.
    void tell(const uint64_t said[8])
    {
        if (connection_ != IO_OBJECT_NULL) IOConnectCallScalarMethod(connection_, 4, said, 8, nullptr, nullptr);
    }

    // And what the last picture's colour was made from (call 5): the four places' means, the three weights, the pattern.
    void show(const uint64_t seen[8])
    {
        if (connection_ != IO_OBJECT_NULL) IOConnectCallScalarMethod(connection_, 5, seen, 8, nullptr, nullptr);
    }
};

Kernel gKernel;
std::atomic<bool> gTaken{false};                            // one stream at a time: the kernel has one receiver

// How the cameras are described to macOS: 0 as cameras of another kind, 1 as added ones, 2 not at all: there are none, 3 the front one as built in
// (kern.surface_camera_way, read once; a kernel without the value means 0).
int way()
{
    static int value = -1;
    if (value < 0) {
        int read = 0;
        size_t size = sizeof(read);
        value = sysctlbyname("kern.surface_camera_way", &read, &size, nullptr, 0) == 0 && read >= 1 && read <= 3 ? read : 0;
    }
    return value;
}

// Left and right change places (kern.surface_camera_mirror; read with every picture).
int mirror()
{
    int read = 0;
    size_t size = sizeof(read);
    return sysctlbyname("kern.surface_camera_mirror", &read, &size, nullptr, 0) == 0 && read == 1;
}

// The rear camera's picture (kern.surface_camera_rear; read with every picture): half a turn unless something else is asked for, 0 to 3.
int rear()
{
    int read = 0;
    size_t size = sizeof(read);
    return sysctlbyname("kern.surface_camera_rear", &read, &size, nullptr, 0) == 0 && read >= 0 && read <= 3 ? read : 3;
}

// Which colour the sensor's first pixel sees: the port's own reading (green red / blue green, with the window Linux sets), or one
// given by hand for finding out by eye (kern.surface_camera_pattern 1 to 4). Read as a stream starts.
surface_colour_pattern pattern()
{
    int read = 0;
    size_t size = sizeof(read);
    if (sysctlbyname("kern.surface_camera_pattern", &read, &size, nullptr, 0) != 0 || read < 1 || read > 4) return SURFACE_COLOUR_GRBG;
    return static_cast<surface_colour_pattern>(read - 1);
}
}  // namespace

@interface SurfaceCameraStream : NSObject <CMIOExtensionStreamSource>
@property (nonatomic, strong) CMIOExtensionStream *stream;
- (instancetype)initWithCamera:(uint32_t)which name:(NSString *)name streamID:(NSUUID *)streamID;
@end

@implementation SurfaceCameraStream {
    uint32_t _which;
    NSArray<CMIOExtensionStreamFormat *> *_formats;         // as many as there are shapes, or none
    CMVideoFormatDescriptionRef _descriptions[kShapeCount];
    CVPixelBufferPoolRef _pools[kShapeCount];
    uint32_t _shapeOf[kShapeCount];                         // which shape each offered format is
    uint32_t _offered;                                      // how many formats are offered
    std::atomic<uint32_t> _chosen;                          // the format programs asked for, of those offered
    std::thread _worker;
    std::atomic<bool> _running, _over;                      // started; and its thread has ended by itself
    std::mutex _control;
    uint64_t _said[8];                                      // the worker's count of its work, read when it has ended
    uint64_t _seen[8];                                      // and what the last picture's colour was made from
}

- (instancetype)initWithCamera:(uint32_t)which name:(NSString *)name streamID:(NSUUID *)streamID {
    self = [super init];
    if (!self) return nil;
    _which = which;
    _running = false;
    _over = false;
    _chosen = 0;
    NSMutableArray<CMIOExtensionStreamFormat *> *formats = [NSMutableArray array];
    NSDictionary *colours = @{
        (id)kCMFormatDescriptionExtension_ColorPrimaries : (id)kCMFormatDescriptionColorPrimaries_ITU_R_709_2,
        (id)kCMFormatDescriptionExtension_TransferFunction : (id)kCMFormatDescriptionTransferFunction_ITU_R_709_2,
        (id)kCMFormatDescriptionExtension_YCbCrMatrix : (id)kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2,
    };
    _offered = 0;
    uint32_t wanted = 0;
    for (size_t n = 0; n < kShapeCount; ++n) {
        const Shape &shape = kShapes[n];
        _descriptions[n] = nullptr;
        _pools[n] = nullptr;
        _shapeOf[n] = 0;
        if (!offered(n)) continue;
        ++wanted;
        CMVideoFormatDescriptionCreate(kCFAllocatorDefault, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, static_cast<int32_t>(shape.width), static_cast<int32_t>(shape.height),
                                       (__bridge CFDictionaryRef)colours, &_descriptions[n]);
        NSDictionary *buffers = @{
            (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
            (id)kCVPixelBufferWidthKey : @(shape.width),
            (id)kCVPixelBufferHeightKey : @(shape.height),
            (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
            (id)kCVPixelBufferMetalCompatibilityKey : @YES,
        };
        NSDictionary *pool = @{ (id)kCVPixelBufferPoolMinimumBufferCountKey : @(kBuffers) };
        CVPixelBufferPoolCreate(kCFAllocatorDefault, (__bridge CFDictionaryRef)pool, (__bridge CFDictionaryRef)buffers, &_pools[n]);
        if (!_descriptions[n]) continue;
        _shapeOf[_offered++] = static_cast<uint32_t>(n);
        [formats addObject:[[CMIOExtensionStreamFormat alloc] initWithFormatDescription:_descriptions[n]
                                                                       maxFrameDuration:CMTimeMake(1, 30)
                                                                       minFrameDuration:CMTimeMake(1, 30)
                                                                    validFrameDurations:nil]];
    }
    _formats = wanted && formats.count == wanted ? [formats copy] : @[];
    if (!_formats.count) _offered = 0;
    _stream = [[CMIOExtensionStream alloc] initWithLocalizedName:name
                                                        streamID:streamID
                                                       direction:CMIOExtensionStreamDirectionSource
                                                       clockType:CMIOExtensionStreamClockTypeHostTime
                                                          source:self];
    return self;
}

- (void)dealloc {
    [self halt];
    for (size_t n = 0; n < kShapeCount; ++n) {
        if (_pools[n]) CVPixelBufferPoolRelease(_pools[n]);
        if (_descriptions[n]) CFRelease(_descriptions[n]);
    }
}

- (NSArray<CMIOExtensionStreamFormat *> *)formats {
    return _formats;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObjects:CMIOExtensionPropertyStreamActiveFormatIndex, CMIOExtensionPropertyStreamFrameDuration, CMIOExtensionPropertyStreamMaxFrameDuration, nil];
}

- (CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties error:(NSError **)outError {
    CMIOExtensionStreamProperties *answer = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyStreamActiveFormatIndex]) answer.activeFormatIndex = @(_chosen.load());
    if ([properties containsObject:CMIOExtensionPropertyStreamFrameDuration]) {
        answer.frameDuration = CFBridgingRelease(CMTimeCopyAsDictionary(CMTimeMake(1, 30), kCFAllocatorDefault));
    }
    if ([properties containsObject:CMIOExtensionPropertyStreamMaxFrameDuration]) {
        answer.maxFrameDuration = CFBridgingRelease(CMTimeCopyAsDictionary(CMTimeMake(1, 30), kCFAllocatorDefault));
    }
    return answer;
}

- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)streamProperties error:(NSError **)outError {
    NSNumber *index = streamProperties.activeFormatIndex;
    if (index && index.unsignedIntegerValue < _offered && index.unsignedIntegerValue != _chosen.load()) {
        _chosen = index.unsignedIntValue;                   // from the next picture on, in a running stream too
        [_stream notifyPropertiesChanged:@{ CMIOExtensionPropertyStreamActiveFormatIndex : [CMIOExtensionPropertyState propertyStateWithValue:@(_chosen.load())] }];
    }
    return YES;
}

- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client {
    return YES;                                             // CoreMediaIO has asked the person before it comes here
}

// One picture as macOS gets it: made, labelled with the time the sensor finished it, and handed on. NO: it was not.
- (BOOL)hand:(const surface_colour_raw *)rawShape weights:(const surface_colour *)weights at:(uint64_t)at flags:(CMIOExtensionStreamDiscontinuityFlags)flags madeAt:(uint64_t *)madeAt {
    const uint32_t chosen = _shapeOf[_chosen.load() < kShapeCount ? _chosen.load() : 0];        // the shape, from here on
    const Shape shape = kShapes[chosen];
    const uint32_t across = shape.thirds ? shape.width / 2 * 3 : shape.width, down = shape.thirds ? shape.height / 2 * 3 : shape.height;     // of the sensor's picture
    const uint32_t left = ((rawShape->width - across) / 2) & ~1u, top = ((rawShape->height - down) / 2) & ~1u;
    CVPixelBufferRef buffer = nullptr;
    NSDictionary *most = @{ (id)kCVPixelBufferPoolAllocationThresholdKey : @(kMostBuffers) };        // a program that holds on to pictures loses new ones, no memory
    if (!_pools[chosen] || CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(kCFAllocatorDefault, _pools[chosen], (__bridge CFDictionaryRef)most, &buffer) != kCVReturnSuccess || !buffer) return NO;
    BOOL handed = NO;
    CVBufferSetAttachment(buffer, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(buffer, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(buffer, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    if (CVPixelBufferLockBaseAddress(buffer, 0) == kCVReturnSuccess) {
        uint8_t *light = static_cast<uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(buffer, 0)), *tint = static_cast<uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(buffer, 1));
        const uint32_t lightStride = static_cast<uint32_t>(CVPixelBufferGetBytesPerRowOfPlane(buffer, 0)), tintStride = static_cast<uint32_t>(CVPixelBufferGetBytesPerRowOfPlane(buffer, 1));
        const int turned = _which == 0 ? mirror() : rear();     // the rear camera's picture came upside down (the owner, build 8d4626a)
        // Bands of rows at once; each begins on an even row, as the conversion asks.
        dispatch_apply(kSlices, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^(size_t slice) {
            const uint32_t from = static_cast<uint32_t>(slice * shape.height / kSlices) & ~1u;
            const uint32_t to = slice + 1 == kSlices ? shape.height : static_cast<uint32_t>((slice + 1) * shape.height / kSlices) & ~1u;
            surface_colour_420(weights, rawShape, left, top, shape.width, shape.height, shape.thirds, turned, from, to, light, lightStride, tint, tintStride);
        });
        CVPixelBufferUnlockBaseAddress(buffer, 0);
        *madeAt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        CMSampleTimingInfo timing = {};
        timing.duration = CMTimeMake(1, 30);
        timing.presentationTimeStamp = CMTimeMake(static_cast<int64_t>(at), 1000000000);
        timing.decodeTimeStamp = kCMTimeInvalid;
        CMSampleBufferRef sample = nullptr;
        if (_descriptions[chosen] && CMSampleBufferCreateForImageBuffer(kCFAllocatorDefault, buffer, true, nullptr, nullptr, _descriptions[chosen], &timing, &sample) == noErr && sample) {
            [_stream sendSampleBuffer:sample discontinuity:flags hostTimeInNanoseconds:at];
            CFRelease(sample);
            handed = YES;
        }
    }
    CVPixelBufferRelease(buffer);
    return handed;
}

// One picture after the other until told to stop or the kernel's stream ends.
- (void)runWithShape:(surface_colour_raw)shape bytes:(uint32_t)pictureBytes {
    std::vector<uint8_t> raw(pictureBytes);
    shape.bytes = raw.data();
    surface_colour colour;
    surface_colour_begin(&colour, kNoLight);
    surface_colour_rich(&colour);
    surface_exposure light;
    surface_exposure_begin(&light);
    gKernel.light(light.permille, light.gain16);
    uint32_t lastMean[4] = {};
    uint64_t last = 0, sent = 0, lost = 0, copyNs = 0, copies = 0, colours = 0, longestColour = 0, sends = 0, longestSend = 0, before = 0, longestGap = 0, labelled = 0;
    CMIOExtensionStreamDiscontinuityFlags flags = CMIOExtensionStreamDiscontinuityFlagTime;     // the first picture
    while (_running.load()) {
        @autoreleasepool {
            const uint64_t had = last;
            uint64_t at = 0;
            const int got = gKernel.next(&last, pictureBytes, raw.data(), &copyNs, &at);
            if (got < 0) break;
            if (got > 0) continue;
            if (had && last > had + 1) flags |= CMIOExtensionStreamDiscontinuityFlagSampleDropped;
            copies += copyNs;
            const uint64_t colourFrom = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            uint32_t mean[4] = {};
            surface_colour_sites(&shape, 8, mean);
            surface_colour_balance(&colour, shape.pattern, mean);
            if (surface_exposure_next(&light, mean, kNoLight)) gKernel.light(light.permille, light.gain16);
            colour.lift = static_cast<uint16_t>(light.lift);
            memcpy(lastMean, mean, sizeof(lastMean));
            // Never at or before the one before, and never later than now.
            if (!at || at > colourFrom) at = colourFrom;
            if (at <= labelled) at = labelled + 1000;
            uint64_t made = 0;
            if (![self hand:&shape weights:&colour at:at flags:flags madeAt:&made]) {
                ++lost;
                flags |= CMIOExtensionStreamDiscontinuityFlagSampleDropped;
                continue;
            }
            labelled = at;
            flags = CMIOExtensionStreamDiscontinuityFlagNone;
            const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            ++sent;
            colours += made - colourFrom;
            if (made - colourFrom > longestColour) longestColour = made - colourFrom;
            sends += now - made;
            if (now - made > longestSend) longestSend = now - made;
            if (before && now - before > longestGap) longestGap = now - before;
            before = now;
        }
    }
    memset(raw.data(), 0, raw.size());                      // the copy of the last picture does not stay in memory
    os_log(gLog, "camera %u: stream over after %llu pictures", _which, sent);
    // Microseconds; the kernel divides the sums by the pictures handed on.
    const uint64_t said[8] = { sent, lost, copies / 1000, colours / 1000, longestColour / 1000, sends / 1000, longestSend / 1000, longestGap / 1000 };
    memcpy(_said, said, sizeof(_said));
    const uint64_t seen[8] = { lastMean[0], lastMean[1], lastMean[2], lastMean[3], colour.gain[0], colour.gain[1], colour.gain[2], static_cast<uint64_t>(shape.pattern) };
    memcpy(_seen, seen, sizeof(_seen));
    _over = true;
}

// With _control held. Ends the thread, has the kernel switch the sensor off, and gives the receiver back.
- (void)haltLocked {
    if (!_running.exchange(false)) return;
    --gRunning;
    if (_worker.joinable()) _worker.join();
    gKernel.tell(_said);                                    // before the stop: the kernel logs it with the stream's end
    gKernel.show(_seen);
    gKernel.stop();
    gTaken = false;
}

- (void)halt {
    std::lock_guard<std::mutex> lock(_control);
    [self haltLocked];
}

- (BOOL)startStreamAndReturnError:(NSError **)outError {
    std::lock_guard<std::mutex> lock(_control);
    if (_running.load() && !_over.load()) return YES;
    [self haltLocked];                                      // a stream the kernel ended (no pictures for five seconds) is begun again
    surface_colour_raw shape = {};
    uint32_t pictureBytes = 0;
    // The other camera's stream, if it runs, has the kernel's one receiver: this start is refused, as a camera in use is.
    if (gTaken.exchange(true)) {
        if (outError) *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:kCMIOHardwareNotRunningError userInfo:nil];
        return NO;
    }
    if (!gKernel.start(_which, &shape, &pictureBytes)) {
        gTaken = false;
        os_log_error(gLog, "camera %u: the kernel did not start a stream", _which);
        if (outError) *outError = [NSError errorWithDomain:NSOSStatusErrorDomain code:kCMIOHardwareNotRunningError userInfo:nil];
        return NO;
    }
    os_log(gLog, "camera %u: stream of %ux%u raw, shown as %ux%u", _which, shape.width, shape.height, kShapes[_shapeOf[_chosen.load() < kShapeCount ? _chosen.load() : 0]].width, kShapes[_shapeOf[_chosen.load() < kShapeCount ? _chosen.load() : 0]].height);
    _over = false;
    _running = true;
    ++gRunning;
    memset(_said, 0, sizeof(_said));
    memset(_seen, 0, sizeof(_seen));
    SurfaceCameraStream *me = self;
    _worker = std::thread([me, shape, pictureBytes]() {
        @autoreleasepool {
            [me runWithShape:shape bytes:pictureBytes];
        }
    });
    return YES;
}

- (BOOL)stopStreamAndReturnError:(NSError **)outError {
    [self halt];
    return YES;
}
@end

@interface SurfaceCameraDevice : NSObject <CMIOExtensionDeviceSource>
@property (nonatomic, strong) CMIOExtensionDevice *device;
@property (nonatomic, strong) SurfaceCameraStream *source;
@property (nonatomic, copy) NSString *model;
@property (nonatomic) BOOL first;
- (instancetype)initWithCamera:(uint32_t)which name:(NSString *)name model:(NSString *)model deviceID:(NSString *)deviceID streamID:(NSString *)streamID first:(BOOL)first;
@end

@implementation SurfaceCameraDevice
- (instancetype)initWithCamera:(uint32_t)which name:(NSString *)name model:(NSString *)model deviceID:(NSString *)deviceID streamID:(NSString *)streamID first:(BOOL)first {
    self = [super init];
    if (!self) return nil;
    _model = [model copy];
    _first = first;
    NSUUID *identifier = [[NSUUID alloc] initWithUUIDString:deviceID];
    _device = [[CMIOExtensionDevice alloc] initWithLocalizedName:name deviceID:identifier legacyDeviceID:identifier.UUIDString source:self];
    _source = [[SurfaceCameraStream alloc] initWithCamera:which name:[name stringByAppendingString:@" Stream"] streamID:[[NSUUID alloc] initWithUUIDString:streamID]];
    NSError *error = nil;
    if (![_device addStream:_source.stream error:&error]) os_log_error(gLog, "camera %u: no stream: %{public}@", which, error);
    return self;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObjects:CMIOExtensionPropertyDeviceModel, CMIOExtensionPropertyDeviceTransportType, CMIOExtensionPropertyDeviceIsSuspended, CMIOExtensionPropertyDeviceCanBeDefaultInputDevice, nil];
}

- (CMIOExtensionDeviceProperties *)devicePropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties error:(NSError **)outError {
    CMIOExtensionDeviceProperties *answer = [CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyDeviceModel]) answer.model = _model;
    if ([properties containsObject:CMIOExtensionPropertyDeviceTransportType]) answer.transportType = @(way() == 1 ? kIOAudioDeviceTransportTypeVirtual : _first && way() == 3 ? kIOAudioDeviceTransportTypeBuiltIn : kIOAudioDeviceTransportTypeOther);
    if ([properties containsObject:CMIOExtensionPropertyDeviceIsSuspended]) answer.suspended = @NO;
    if ([properties containsObject:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice]) {
        [answer setPropertyState:[CMIOExtensionPropertyState propertyStateWithValue:@(_first)] forProperty:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice];
    }
    return answer;
}

- (BOOL)setDeviceProperties:(CMIOExtensionDeviceProperties *)deviceProperties error:(NSError **)outError {
    return YES;
}
@end

@interface SurfaceCameraProvider : NSObject <CMIOExtensionProviderSource>
@property (nonatomic, strong) CMIOExtensionProvider *provider;
@property (nonatomic, strong) NSMutableArray<SurfaceCameraDevice *> *devices;
- (instancetype)initWithClientQueue:(dispatch_queue_t)queue;
@end

@implementation SurfaceCameraProvider
- (instancetype)initWithClientQueue:(dispatch_queue_t)queue {
    self = [super init];
    if (!self) return nil;
    _provider = [[CMIOExtensionProvider alloc] initWithSource:self clientQueue:queue];
    _devices = [NSMutableArray array];
    // Only the cameras the kernel has; none when its switch is off, and macOS then has no camera, as before.
    const uint32_t cameras = way() == 2 ? 0 : gKernel.cameras();
    if (cameras & 1u) {
        [_devices addObject:[[SurfaceCameraDevice alloc] initWithCamera:0 name:@"Surface Front Camera" model:@"Surface Pro 12-inch OV02C10"
                                                              deviceID:@"5F0C0001-12A2-4150-8C10-500000000001" streamID:@"5F0C0001-12A2-4150-8C10-500000000011" first:YES]];
    }
    if (cameras & 2u) {
        [_devices addObject:[[SurfaceCameraDevice alloc] initWithCamera:1 name:@"Surface Rear Camera" model:@"Surface Pro 12-inch OV13B10"
                                                              deviceID:@"5F0C0002-12A2-4150-8B10-500000000002" streamID:@"5F0C0002-12A2-4150-8B10-500000000012" first:NO]];
    }
    for (SurfaceCameraDevice *device in _devices) {
        NSError *error = nil;
        if (![_provider addDevice:device.device error:&error]) os_log_error(gLog, "a camera was not added: %{public}@", error);
    }
    os_log(gLog, "cameras from the kernel: %x; described the %{public}s way", cameras, way() == 1 ? "second" : way() == 2 ? "third (not at all)" : way() == 3 ? "fourth" : "first");
    return self;
}

- (BOOL)connectClient:(CMIOExtensionClient *)client error:(NSError **)outError {
    return YES;
}

- (void)disconnectClient:(CMIOExtensionClient *)client {
}

- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObjects:CMIOExtensionPropertyProviderName, CMIOExtensionPropertyProviderManufacturer, nil];
}

- (CMIOExtensionProviderProperties *)providerPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties error:(NSError **)outError {
    CMIOExtensionProviderProperties *answer = [CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyProviderName]) answer.name = @"Surface Cameras";
    if ([properties containsObject:CMIOExtensionPropertyProviderManufacturer]) answer.manufacturer = @"UniXNU Surface Pro 12-inch";
    return answer;
}

- (BOOL)setProviderProperties:(CMIOExtensionProviderProperties *)providerProperties error:(NSError **)outError {
    return YES;
}
@end

int main(void) {
    @autoreleasepool {
        gLog = os_log_create("org.surface.camera", "extension");
        SurfaceCameraProvider *source = [[SurfaceCameraProvider alloc] initWithClientQueue:dispatch_queue_create("org.surface.camera.clients", DISPATCH_QUEUE_SERIAL)];
        [CMIOExtensionProvider startServiceWithProvider:source.provider];
        os_log(gLog, "shapes: 1920x1080 %{public}@", gWide ? @"offered" : @"left out (kern.surface_camera_wide=0)");
        // Every two seconds: the setting the shapes were made by has changed and no camera runs: end, to be started with the new one.
        dispatch_source_t watch = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
        dispatch_source_set_timer(watch, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), 2 * NSEC_PER_SEC, NSEC_PER_SEC / 2);
        dispatch_source_set_event_handler(watch, ^{
            if (wideNow() != gWide && gRunning.load() == 0) exit(0);
        });
        dispatch_resume(watch);
        CFRunLoopRun();
    }
    return 0;
}
