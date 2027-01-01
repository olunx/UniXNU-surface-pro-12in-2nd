#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Reuse the pinned sheng display ABI recipe and build only the Yoga backend."""
import json
import os
import re
from pathlib import Path
import sys

tree = Path(__file__).resolve().parents[1]
device = Path(os.environ['UNIXNU_DEVICE']).resolve()
ref = Path(os.environ['YOGA_DISPLAY_REFERENCE']).resolve() / 'scripts'
builder = ref / 'build-gop-legacy-display-27.py'
# Where Apple's kernel collection of this system has what these drivers bind to: sheng's tables of 26C5035r, carried over by
# tools/read-new-system.py (abi/README.md).
BUILD, KERNELCACHE = '26C91', '0c825660283362c6cfaf03a042f4d3e819d1c83d75b9d8fef980db0965157b87'
tables = device / 'abi' / BUILD
abi_path = tables / f'legacy-display-{BUILD}.json'
probe = device / 'package/yoga-usb/YogaDisplay.cpp'
if json.loads(abi_path.read_text())['kernelcache_sha256'] != KERNELCACHE:
    raise SystemExit(f'Wrong {BUILD} display fixture')
# Keep the public GopFramebuffer build and fixed ABI bindings. The rest of
# this board-specific script builds unrelated peripherals for SM8550.
fixture = json.loads(abi_path.read_text())
recipe = builder.read_text()
if ('queuedAfter(' not in recipe or fixture['methods'].get('finfoSupportIOSharedQueue') != 461
        or '_native_legacy_relbufinfo_notify_dispatch' not in fixture['bindings']):
    raise SystemExit('Display queue ABI mismatch')
recipe = recipe[:recipe.index('# The keystore state service')]
for old, new in [
    ("Path(__file__).resolve().with_name(f'legacy-display-{BUILD}.json')", "yoga_abi"),
    ("ROOT / 'kits/sheng/LegacyDisplayProbe.cpp'", "yoga_probe"),
    ("('26C5035r', True)", f"('{BUILD}', True)"),     # the recipe names the systems it was reviewed for; the class is the same here (abi/README.md)
]:
    if recipe.count(old) != 1:
        raise SystemExit('Unexpected display recipe ' + old)
    recipe = recipe.replace(old, new)
# Build a private copy. The pinned source uses allocClassWithName on
# IODisplay, abstract in the open IOGraphicsFamily. Keep a working native
# implementation if present and fall back only when allocation returned nil.
gop = tree / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
driver = tree / 'scripts/build-arm-driver.py'
stage = tree / 'build/yoga-display'
stage.mkdir(parents=True, exist_ok=True)
staged = stage / gop.name
compiler = stage / driver.name

def once(source, old, new):
    if source.count(old) != 1:
        raise SystemExit('Unexpected Yoga display source: ' + old)
    return source.replace(old, new)

# Two revisions of the display component are built from here. The older one (2bb3503) takes a swap whose two rectangles are the
# whole panel and nothing else, and this port's scaling was written into it. The framework's present one (c24022f) reads the source
# and destination rectangles itself and has a scaled copy of its own (native_legacy_blit_scaled) and, for display hardware it
# drives, several layers. This port keeps its own reducing copy there too (SurfaceScale.h: the sharp sizes are drawn at twice the
# points and reduced, which the component's copy is not written for) and the size macOS is told; what differs between the two
# revisions is where those changes go in, marked `gop_new` below. Branch native-metal, 2026-12-27; the newer revision has not been
# built or run with these changes.
gop_new = 'native_legacy_blit_scaled(' in gop.read_text()
print(f'Display component: {"c24022f-style (rectangles read by the component)" if gop_new else "2bb3503-style"}', flush=True)
body = once(gop.read_text(), 'IOService *display=OSDynamicCast(IOService,object);', """
        bool fallback=false;
        if(!object && (loaded==kOSReturnSuccess || loaded==kOSKextReturnStartStopError)) {
            fallback=true;
            object=OSMetaClass::allocClassWithName("AppleDisplay");
        }
        IOService *display=OSDynamicCast(IOService,object);
        if(display && !display->metaCast("IODisplay")) display=nullptr;""")
body = once(body, 'if(display && edid && display->init()) {', r"""
        const bool initialized=display && edid && edid->getLength()==256 && display->init();
        IOLog("Yoga panel: fallback=%u allocated=%u display=%u edid=%u init=%u\n",
              unsigned(fallback),unsigned(object!=nullptr),unsigned(display!=nullptr),
              edid?unsigned(edid->getLength()):0u,unsigned(initialized));
        if(initialized) {""")
# Metadata only. IODisplay::start expects an IOFramebuffer connection,
# which the mobile family does not supply. Do not start a second scanout.
body = once(body, 'attached=display->attach(self);', """
            OSObject *uuid=self->getProperty("IOMFBUUID");
            if(uuid)display->setProperty("IOMFBUUID",uuid);
            attached=display->attach(self);""")
# macOS 27.3 WindowServer selects 2-plane RGB10A8_2P_XR10 ('b3a8', 0x62336138)
# for the 2944x1840 OLED panel even with BGR10A2/XR10 capabilities withheld.
# NativeAdrenoMetalV2 renders plane 0 as 32-bit BGR10A2Unorm (stride=11776),
# while IOSurface::getBytesPerRow() reports plane-1 stride (2944). Accept 'b3a8'
# and convert plane 0 to 32-bit BGRA8888 for the GOP scanout.
body = once(body,
            'static inline bool nativeHalf(uint32_t format,uint32_t planes) {return format==0x52476841 && !planes;}\n'
            'static inline bool nativeScanoutFormat(uint32_t format,uint32_t planes) {return nativeBgra(format,planes) || nativeHalf(format,planes);}',
            """static inline bool nativeHalf(uint32_t format,uint32_t planes) {return format==0x52476841 && !planes;}
static inline bool nativeXr10(uint32_t format,uint32_t planes) {return format==0x62336138 && planes==2;}
static inline uint64_t nativeEffectiveStride(uint32_t format,uint32_t planes,uint64_t surfW,uint64_t rawStride) {
    if(nativeXr10(format,planes) && rawStride<surfW*4)return (surfW*4+63ull)&~63ull;
    return rawStride;
}
static inline bool nativeScanoutFormat(uint32_t format,uint32_t planes) {return nativeBgra(format,planes) || nativeHalf(format,planes) || nativeXr10(format,planes);}
static bool convertXr10Rows(volatile void *dst,uint64_t dstLength,uint64_t dstStride,const void *src,uint64_t srcLength,uint64_t srcStride,
                            uint32_t width,uint32_t height) {
    if(dstStride<uint64_t(width)*4 || srcStride<uint64_t(width)*4 || !height ||
       dstStride*(height-1)+uint64_t(width)*4>dstLength || srcStride*(height-1)+uint64_t(width)*4>srcLength)return false;
    for(uint32_t y=0;y<height;++y) {
        const uint32_t *in=reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(src)+srcStride*y);
        volatile uint32_t *out=reinterpret_cast<volatile uint32_t *>(static_cast<volatile uint8_t *>(dst)+dstStride*y);
        for(uint32_t x=0;x<width;++x) {
            const uint32_t p=in[x];
            const uint32_t b=(p>>2)&0xffu,g=(p>>12)&0xffu,r=(p>>22)&0xffu;
            out[x]=0xff000000u|(r<<16)|(g<<8)|b;
        }
    }
    return true;
}""")
if gop_new:
    # The component checks the source rectangle against the surface itself; only the row length is this port's (XR10).
    body = once(body,
                '                       native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,\n'
                '                           native_legacy_surface_stride(surface),\n'
                '                           native_legacy_surface_allocation(surface),memory->getLength())) {',
                '                       native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,\n'
                '                           nativeEffectiveStride(format,planes,surfW,native_legacy_surface_stride(surface)),\n'
                '                           native_legacy_surface_allocation(surface),memory->getLength())) {')
else:
  body = once(body,
            '                    const uint32_t format=native_legacy_surface_format(surface),planes=native_legacy_surface_planes(surface);\n'
            '                    if(native_legacy_surface_width(surface)>=width && native_legacy_surface_height(surface)>=height &&\n'
            '                       nativeScanoutFormat(format,planes) &&\n'
            '                       memory && memory->metaCast("IOMemoryDescriptor") &&\n'
            '                       native_legacy_surface_bounds(width,height,native_legacy_surface_stride(surface),\n'
            '                           native_legacy_surface_allocation(surface),memory->getLength())) {',
            '                    const uint32_t format=native_legacy_surface_format(surface),planes=native_legacy_surface_planes(surface);\n'
            '                    const uint64_t effStride=nativeEffectiveStride(format,planes,native_legacy_surface_width(surface),native_legacy_surface_stride(surface));\n'
            '                    if(native_legacy_surface_width(surface)>=width && native_legacy_surface_height(surface)>=height &&\n'
            '                       nativeScanoutFormat(format,planes) &&\n'
            '                       memory && memory->metaCast("IOMemoryDescriptor") &&\n'
            '                       native_legacy_surface_bounds(width,height,effStride,\n'
            '                           native_legacy_surface_allocation(surface),memory->getLength())) {')
body = once(body,
            '        uint64_t sourceStride=native_legacy_surface_stride(surface);',
            '        uint64_t sourceStride=nativeEffectiveStride(native_legacy_surface_format(surface),native_legacy_surface_planes(surface),native_legacy_surface_width(surface),native_legacy_surface_stride(surface));')
body = once(body,
            '        const bool half=nativeHalf(format,planes);',
            '        const bool half=nativeHalf(format,planes);\n'
            '        const bool xr10=nativeXr10(format,planes);')
body = once(body,
            '        if(half) {\n'
            '            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}',
            """        if(xr10) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            static uint32_t xr10SampleCount=0;
            if(xr10SampleCount<4) {
                const uint32_t *midRow=reinterpret_cast<const uint32_t *>(reinterpret_cast<const uint8_t *>(source->getVirtualAddress())+sourceStride*(height/2));
                const uint32_t c0=midRow[width/2],c1=midRow[width/4],c2=midRow[(width*3)/4];
                if(c0 || c1 || c2 || xr10SampleCount==0) {
                    IOLog("Yoga FB: xr10 frame=%u center=0x%08x q1=0x%08x q3=0x%08x stride=%llu\\n",
                          xr10SampleCount,c0,c1,c2,(unsigned long long)sourceStride);
                    ++xr10SampleCount;
                }
            }
            uint64_t copyStart;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyStart));
            if(!convertXr10Rows(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,
                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}
            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(9);
            obsPath(5);
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request,false,mach_absolute_time());
            return;
        }
        if(half) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}""")
# Surface: the scanout is plain memory that the display controller reads, but the baseline maps it as device memory
# (kIOMapInhibitCache), where each 4-byte store is its own bus write; the baseline measured 143-285 ms for one frame.
# surface-fb-wc=1 maps it write-combined (normal, non-cacheable) instead, so stores leave in whole lines. The copy
# code and the bytes stored are unchanged. The console keeps its own device mapping of the same memory.
body = once(body,
            '        IOMemoryMap *mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);\n'
            '        if(!mapping)return false;\n'
            '        bool valid=mapping->getVirtualAddress() && mapping->getPhysicalAddress()==video.v_baseAddr &&',
            '        unsigned surfaceWc=0;PE_parse_boot_argn("surface-fb-wc",&surfaceWc,sizeof(surfaceWc));\n'
            '        IOMemoryMap *mapping=provider->mapDeviceMemoryWithIndex(0,surfaceWc==1?kIOMapWriteCombineCache:kIOMapInhibitCache);\n'
            '        if(!mapping && surfaceWc==1) {surfaceWc=2;mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);}\n'
            '        IOLog("Yoga FB: scanout mapping %s\\n",!mapping?"failed":surfaceWc==1?"write-combined":surfaceWc==2?"device (write-combined refused)":"device");\n'
            '        if(!mapping)return false;\n'
            '        bool valid=mapping->getVirtualAddress() && mapping->getPhysicalAddress()==video.v_baseAddr &&')
# Surface: scaled resolutions. macOS renders them at another size and names the two rectangles in the swap, for display hardware to
# scale. This driver refused every such swap, so the picture stood still for good (the owner's log after choosing one, 2026-12-22:
# 60 refusals a second). The copy scales them now (SurfaceScale.h). surface-fb-scale=0 advertises no scaling, so macOS keeps to the
# panel's own size, also when it had saved another one.
scale_header = device / 'package/yoga-usb/SurfaceScale.h'
body = once(body, 'class NativeLegacyDisplay;\nstatic NativeLegacyDisplay *gDirectDisplay=nullptr;',
            f'#include "{scale_header}"\n'
            """static bool surfaceScaling() {static int on=-1;if(on<0){unsigned v=1;PE_parse_boot_argn("surface-fb-scale",&v,sizeof(v));on=v!=0;}return on;}
class NativeLegacyDisplay;
static NativeLegacyDisplay *gDirectDisplay=nullptr;""")
if gop_new:
    # c24022f: the component has read the two rectangles (srcRect, dstRect) and asks that the destination lies on the panel and the
    # request's dimensions are the panel's. Here the picture is found as in the older revision (either order of the two, the
    # destination in the size macOS was told), a scaled one is taken only without the display hardware's own scan-out, and the
    # dimensions may be those of the size macOS chose. From there on srcRect is the picture's part of the surface, which the
    # component's own checks below then hold against the surface.
    body = once(body, """                if(width && height &&
                   native_legacy_rect_in_bounds(srcRect,16384,16384) &&
                   native_legacy_rect_in_bounds(dstRect,width,height) &&
                   options && word(kRequestDims)==width && word(kRequestDims+4)==height) {
                    reason=4;
""", """                surfaceScale::Fit fit={};
                const bool rectangles=surfaceScale::picture(srcRect,dstRect,width,height,native_legacy_surface_width(surface),native_legacy_surface_height(surface),&fit) &&
                    (fit.whole(width,height) || (surfaceScaling() && !directOn));
                if(width && height && rectangles && options &&
                   ((word(kRequestDims)==width && word(kRequestDims+4)==height) ||
                    (word(kRequestDims)==fit.width && word(kRequestDims+4)==fit.height) ||
                    (word(kRequestDims)==fit.toWidth && word(kRequestDims+4)==fit.toHeight))) {
                    reason=4;srcRect[0]=0;srcRect[1]=0;srcRect[2]=fit.width;srcRect[3]=fit.height;   // from here on: what must lie in the surface
""")
else:
  body = once(body, """                reason=3;bool rectangles=true;
                const unsigned rectOffsets[]={kRequestRect0,kRequestRect1};
                for(unsigned offset: rectOffsets) {
                    uint32_t rect[4]={};memcpy(rect,bytes+offset,sizeof(rect));
                    rectangles=rectangles && rect[0]==0 && rect[1]==0 && rect[2]==width && rect[3]==height;
                }
""", """                reason=3;
                uint32_t firstRect[4]={},secondRect[4]={};surfaceScale::Fit fit={};
                memcpy(firstRect,bytes+kRequestRect0,sizeof(firstRect));memcpy(secondRect,bytes+kRequestRect1,sizeof(secondRect));
                bool rectangles=surfaceScale::picture(firstRect,secondRect,width,height,native_legacy_surface_width(surface),native_legacy_surface_height(surface),&fit) &&
                    (fit.whole(width,height) || (surfaceScaling() && !directOn));
""")
if not gop_new:
  body = once(body, 'if(width && height && rectangles && options && word(kRequestDims)==width && word(kRequestDims+4)==height) {\n                    reason=4;',
            """if(width && height && rectangles && options &&
                   ((word(kRequestDims)==width && word(kRequestDims+4)==height) ||
                    (word(kRequestDims)==fit.width && word(kRequestDims+4)==fit.height) ||
                    (word(kRequestDims)==fit.toWidth && word(kRequestDims+4)==fit.toHeight))) {
                    reason=4;width=fit.width;height=fit.height;   // from here on: what must lie in the surface""")
body = once(body, """        if(!accepted && reason==2 && !surface && enabled==1) {
            // No surface in any slot""", """        if(!accepted && enabled==1 && request) {
            static uint32_t told;
            ++told;
            if((told&(told-1))==0) {
                uint32_t a[4]={},b[4]={};memcpy(a,bytes+kRequestRect0,16);memcpy(b,bytes+kRequestRect1,16);
                IOLog("Yoga FB: refused %u: reason=%u rect0=%u,%u,%u,%u rect1=%u,%u,%u,%u dims=%u,%u options=%x,%x,%x surface=%llux%llu fmt=%x\\n",
                      told,reason,a[0],a[1],a[2],a[3],b[0],b[1],b[2],b[3],word(kRequestDims),word(kRequestDims+4),word(kRequestOptions),
                      word(kRequestOptions+4),word(kRequestOptions+8),surface?(unsigned long long)native_legacy_surface_width(surface):0ull,
                      surface?(unsigned long long)native_legacy_surface_height(surface):0ull,surface?native_legacy_surface_format(surface):0u);
            }
        }
        if(!accepted && reason==2 && !surface && enabled==1) {
            // No surface in any slot""")
if gop_new:
    # c24022f: the copy has srcRect and dstRect too. They become the picture's part of the surface and its place on the real panel
    # (the request names the place in the size macOS was told), so the component's checks and its "whole panel" test (nativeFull)
    # speak of the real panel; a swap whose rectangles make no picture is treated as the whole panel and fails those checks if the
    # surface is smaller, as before.
    body = once(body, """        if(!memory || !memory->metaCast("IOMemoryDescriptor") ||
           !nativeScanoutFormat(format,planes) ||
           !native_legacy_rect_in_bounds(srcRect,surfW,surfH) ||
""", """        surfaceScale::Fit fit={};
        if(!surfaceScale::picture(srcRect,dstRect,width,height,surfW,surfH,&fit))fit={width,height,0,0,width,height};
        const uint32_t pictureWidth=fit.width,pictureHeight=fit.height;
        const bool scaled=!fit.whole(width,height);
        srcRect[0]=0;srcRect[1]=0;srcRect[2]=pictureWidth;srcRect[3]=pictureHeight;
        dstRect[0]=fit.x;dstRect[1]=fit.y;dstRect[2]=fit.toWidth;dstRect[3]=fit.toHeight;
        if(!memory || !memory->metaCast("IOMemoryDescriptor") ||
           !nativeScanoutFormat(format,planes) ||
           !native_legacy_rect_in_bounds(srcRect,surfW,surfH) ||
""")
    # The whole-panel test must agree with this port's: a picture that is not the whole panel goes to the reducing copy below.
    body = once(body, """        const bool nativeFull=native_legacy_is_full_rect(srcRect,width,height) &&
            native_legacy_is_full_rect(dstRect,width,height) && surfW>=width && surfH>=height;""",
                """        const bool nativeFull=!scaled && native_legacy_is_full_rect(srcRect,width,height) &&
            native_legacy_is_full_rect(dstRect,width,height) && surfW>=width && surfH>=height;""")
else:
  body = once(body, """        if(!memory || !memory->metaCast("IOMemoryDescriptor") || !native_legacy_surface_bounds(width,height,sourceStride,allocation,memory->getLength()) ||
           native_legacy_surface_width(surface)<width || native_legacy_surface_height(surface)<height ||
""", """        surfaceScale::Fit fit={};
        {
            uint32_t firstRect[4]={},secondRect[4]={};auto raw=reinterpret_cast<const unsigned char *>(request);
            memcpy(firstRect,raw+kRequestRect0,sizeof(firstRect));memcpy(secondRect,raw+kRequestRect1,sizeof(secondRect));
            if(!surfaceScale::picture(firstRect,secondRect,width,height,native_legacy_surface_width(surface),native_legacy_surface_height(surface),&fit))fit={width,height,0,0,width,height};
        }
        const uint32_t pictureWidth=fit.width,pictureHeight=fit.height;
        const bool scaled=!fit.whole(width,height);
        if(!memory || !memory->metaCast("IOMemoryDescriptor") || !native_legacy_surface_bounds(pictureWidth,pictureHeight,sourceStride,allocation,memory->getLength()) ||
           native_legacy_surface_width(surface)<pictureWidth || native_legacy_surface_height(surface)<pictureHeight ||
""")
if gop_new:
    body = once(body, 'if(nativeFull && !gpuBypass && native_legacy_gpu_offer(', 'if(nativeFull && !scaled && !gpuBypass && native_legacy_gpu_offer(')
else:
    body = once(body, 'if(!gpuBypass && native_legacy_gpu_offer(', 'if(!scaled && !gpuBypass && native_legacy_gpu_offer(')
# The reducing copy. In c24022f it goes in before the component's own scaled copy (which a picture that is not the whole panel
# would reach next, and never does: this block returns), in the older revision before the XR10 copy.
scaled_before = """        if(!nativeFull) {
            if(!native_legacy_prepare_scanout())""" if gop_new else """        if(xr10) {
            if(!native_legacy_prepare_scanout())"""
body = once(body, scaled_before, """        if(scaled) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            static surfaceScale::Lines *lines;
            if(!lines && (lines=static_cast<surfaceScale::Lines *>(IOMalloc(sizeof(surfaceScale::Lines)))))bzero(lines,sizeof(*lines));
            if(!lines) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNoMemory,request,0);return;}
            static surfaceScale::Fit shown;
            if(memcmp(&shown,&fit,sizeof(fit))) {
                shown=fit;
                IOLog("Yoga FB: scaling %ux%u to %ux%u at %u,%u\\n",fit.width,fit.height,fit.toWidth,fit.toHeight,fit.x,fit.y);
                // What the picture does not cover is black, not the rest of the last one.
                native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,width,height,0xff000000U);
            }
            const uint64_t corner=uint64_t(fit.y)*video.v_rowBytes+uint64_t(fit.x)*4;
            uint64_t copyStart;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyStart));
            // 2026-12-27, switch turn: an upright size is in use (SurfaceScale.h upright): the copy turns the picture by a quarter
            // as it fits it, the way kern.surface_turn says (0: its top at the panel's left edge; 1: at the right edge).
            const unsigned surfaceWay=surfaceScale::upright(gSurfaceLooks?gSurfaceTold[0]:0,gSurfaceLooks?gSurfaceTold[1]:0,width,height)?1u+(surface_turn_way&1u):0u;
            if(!(surfaceWay?surfaceScale::turned(*lines,reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,width,height,
                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,pictureWidth,pictureHeight,half?8:4,surfaceWay-1u,
                [&](const uint8_t *from)->uint32_t {
                    if(half){uint32_t p=0;return convertHalfRows(&p,4,4,from,8,8,1,1)?p:0xff000000U;}
                    const uint32_t in=*reinterpret_cast<const uint32_t *>(from);
                    return xr10?surfaceScale::fromTen(in):in;
                })
              :surfaceScale::rows(*lines,reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()+corner),bootMapping->getLength()-corner,video.v_rowBytes,fit.toWidth,fit.toHeight,
                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,pictureWidth,pictureHeight,half?8:4,
                [&](const uint8_t *from,uint32_t *to,uint32_t n) {
                    if(half)return convertHalfRows(to,uint64_t(n)*4,uint64_t(n)*4,from,uint64_t(n)*8,uint64_t(n)*8,n,1);
                    const uint32_t *in=reinterpret_cast<const uint32_t *>(from);
                    if(xr10)for(uint32_t x=0;x<n;++x)to[x]=surfaceScale::fromTen(in[x]);
                    else memcpy(to,in,uint64_t(n)*4);
                    return true;
                }))) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}
            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(9);
            obsPath(5);
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request,false,mach_absolute_time());
            return;
        }
""" + scaled_before)
body = once(body, 'putNumber(source,"MaxSrcRectWidth",8192)', 'putNumber(source,"MaxSrcRectWidth",surfaceScaling()?2*width:width)')
body = once(body, 'putNumber(scaling,"RGBLayer_MinScaleFraction",4) || !putNumber(scaling,"RGBLayer_MaxScale",4)',
            'putNumber(scaling,"RGBLayer_MinScaleFraction",surfaceScaling()?2:1) || !putNumber(scaling,"RGBLayer_MaxScale",surfaceScaling()?4:1)')
# Surface: wait for the GPU before a frame is copied. The compositor submits a swap when the GPU has been given the frame, not when it has drawn it. The
# pinned driver waits for that only when the display hardware reads the surface itself; the copy read it at once, so a frame that took the GPU
# longer than usual was shown half drawn and the whole screen flashed (owner, 2026-12-22, with two windows open). The same wait now comes before
# the copy, 400 ms at most, so a hung GPU cannot stop the picture. The OPPO Pad port (nansi00/OPPO-Pad-Mini-macOS-Release) met and cured the same
# flicker this way. surface-fbwait=0: as before.
body = once(body, 'class NativeLegacyDisplay;\nstatic NativeLegacyDisplay *gDirectDisplay=nullptr;', '''extern "C" bool surface_display_waits(void);
extern "C" uint32_t surface_sleep_waking(void);
extern "C" void surface_backlight_resized(void);          // SurfaceBacklight.cpp: macOS asks for full brightness right after a new size
extern "C" volatile uint32_t surface_display_asked;       // package/yoga-usb/surface_backlight_ctl.c: pixels across, from the menu bar tool
extern "C" void surface_display_gave_up(void);
extern "C" bool surface_display_blank(void);
class NativeLegacyDisplay;
static NativeLegacyDisplay *gDirectDisplay=nullptr;''')
body = once(body, '        if(loop->addEventSource(timer)!=kIOReturnSuccess){timer->release();return;}\n        nanoseconds_to_absolutetime(1000000000ull/hz,&vsyncInterval);',
            '''        if(loop->addEventSource(timer)!=kIOReturnSuccess){timer->release();return;}
        if(!fenceTimer) {
            fenceTimer=IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::fenceFired);
            if(fenceTimer && loop->addEventSource(fenceTimer)!=kIOReturnSuccess)OSSafeReleaseNULL(fenceTimer);
        }
        nanoseconds_to_absolutetime(1000000000ull/hz,&vsyncInterval);''')
# Surface, 2026-12-29: while the panel is kept at 90 Hz (kern.surface_hz=91, SurfaceHz.cpp) the tick that tells macOS of a refresh goes at 90
# too; without this macOS drew 60 pictures a second on a panel that showed 90. The mode macOS was told stays 60 Hz.
body = once(body, 'class NativeLegacyDisplay;\nstatic NativeLegacyDisplay *gDirectDisplay=nullptr;',
            'extern "C" unsigned surface_hz_tick(void);\nclass NativeLegacyDisplay;\nstatic NativeLegacyDisplay *gDirectDisplay=nullptr;')
body = once(body, '        if(!vsyncWanted()){native_legacy_vsync_observed(2,vsyncHz);return;}\n        const uint64_t now=mach_absolute_time();\n',
            '''        if(!vsyncWanted()){native_legacy_vsync_observed(2,vsyncHz);return;}
        {
            const unsigned kept=surface_hz_tick(),rate=kept?kept:native_legacy_refresh_hz();
            if(rate && rate<=240 && rate!=vsyncHz) {
                nanoseconds_to_absolutetime(1000000000ull/rate,&vsyncInterval);
                IOLog("Yoga FB: macOS is told of %u refreshes a second (%u before)\\n",rate,vsyncHz);
                vsyncHz=rate;
            }
        }
        const uint64_t now=mach_absolute_time();
''')
# c24022f has one line more between the two (a wait for a display that is waking), kept where it is.
fence_at = '''        if(snapshotPin.deferFallbackKickIfActive())return;
        if(&sheng_display_standby_wait_awake)sheng_display_standby_wait_awake();
        directToBoot();
        noteScanTaken(request,&scanBlank);
        stat(7);''' if gop_new else '''        if(snapshotPin.deferFallbackKickIfActive())return;
        directToBoot();
        noteScanTaken(request,&scanBlank);
        stat(7);'''
body = once(body, fence_at, '''        if(!directOn && !gpuBypass && fenceTimer && surface_display_waits() && !gpuWrote(request)) {
            uint64_t waited=0;
            if(fenceSince)absolutetime_to_nanoseconds(mach_absolute_time()-fenceSince,&waited);
            if(waited<400000000ull) {transferred=true;return;}     // fenceFired comes back for it
            fenceTimer->cancelTimeout();fenceFor=nullptr;surface_display_gave_up();
        }
''' + fence_at)
# A swap with no picture in it is shown as black. One that comes between two frames is not: it would be a black flash.
body = once(body, '            if(!native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),\n                bootMapping->getLength(),blank.v_rowBytes,bw,bh,0xff000000U)) {',
            '            if(surface_display_blank() && !native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),\n                bootMapping->getLength(),blank.v_rowBytes,bw,bh,0xff000000U)) {')
# Surface: a panel that looks like another size (surface-looks=<points across>, SurfaceScale.h says why). macOS is told the larger size in
# every place it learns the panel's: the family's own dimensions, the display attributes, the timing and the EDID. The copy keeps to
# the real panel. Without the argument the Surface's panel looks 1280 points across (looksUsual, round 58) and no other panel changes; 0 is off. Not with the display hardware reading the surface itself (directOn), which this
# machine does not use.
body = once(body, 'static bool surfaceScaling() {',
            'static uint32_t gSurfacePanel[2],gSurfaceTold[2];static bool gSurfaceLooks;\nstatic bool surfaceScaling() {')
# c24022f has one use more of each: its path for several layers (display hardware it drives; not taken on this board, where no such
# backend registers) reads the dimensions for its own check and for its own blank screen.
panel_sites = body.count('getDisplayDimensions(&width,&height);')
blank_sites = body.count('getDisplayDimensions(&bw,&bh);')
if (panel_sites, blank_sites) != ((9, 2) if gop_new else (8, 1)):
    raise SystemExit(f'display: {panel_sites} and {blank_sites} uses of the display dimensions, {"9 and 2" if gop_new else "8 and 1"} expected')
body = body.replace('getDisplayDimensions(&width,&height);', 'panelDimensions(&width,&height);')
body = body.replace('getDisplayDimensions(&bw,&bh);', 'panelDimensions(&bw,&bh);')
# These three stay with what macOS was told: the dimensions of a blank swap, the check after they are installed, and the mode it sets.
body = once(body, 'panelDimensions(&width,&height);\n            bool options=true;for(unsigned offset=kRequestOptions;',
            'getDisplayDimensions(&width,&height);\n            bool options=true;for(unsigned offset=kRequestOptions;')
body = once(body, 'panelDimensions(&width,&height);\n        setProperty("DisplayWidth",width,32);',
            'getDisplayDimensions(&width,&height);\n        setProperty("DisplayWidth",width,32);')
body = once(body, """            installBootDimensions((uint32_t)video.v_width,(uint32_t)video.v_height);
            uint32_t width=0,height=0;panelDimensions(&width,&height);
            valid=width==video.v_width && height==video.v_height;
""", """            uint32_t toldWidth=(uint32_t)video.v_width,toldHeight=(uint32_t)video.v_height;
            {
                unsigned points=surfaceScale::mostUsual(toldWidth,toldHeight);
                // surface-most (round 72; the usual way since round 74): the size macOS is told at the start when surface-looks
                // does not name the one size; the other sizes stay on offer below it.
                if(!PE_parse_boot_argn("surface-looks",&points,sizeof(points)))PE_parse_boot_argn("surface-most",&points,sizeof(points));
                gSurfacePanel[0]=toldWidth;gSurfacePanel[1]=toldHeight;
                gSurfaceLooks=points && surfaceScaling() && surfaceScale::looks(gSurfacePanel[0],gSurfacePanel[1],points,&toldWidth,&toldHeight);
                gSurfaceTold[0]=toldWidth;gSurfaceTold[1]=toldHeight;
                if(points)IOLog("Yoga FB: to look %u points across: %s; macOS is told %ux%u, the panel is %ux%u\\n",points,gSurfaceLooks?"on":"not possible, left as it is",
                                toldWidth,toldHeight,gSurfacePanel[0],gSurfacePanel[1]);
            }
            installBootDimensions(toldWidth,toldHeight);
            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
            valid=width==toldWidth && height==toldHeight;
""")
body = once(body, 'valid=native_legacy_gop_mapping_observed(this,bootMapping,width,height);',
            'valid=native_legacy_gop_mapping_observed(this,bootMapping,gSurfacePanel[0],gSurfacePanel[1]);')
body = once(body, '    IOReturn getDotPitch(uint32_t *pitch) override {',
            '    // The real panel, which the copy writes to; getDisplayDimensions is what macOS was told.\n'
            '    void panelDimensions(uint32_t *w,uint32_t *h) {if(gSurfaceLooks){*w=gSurfacePanel[0];*h=gSurfacePanel[1];}else getDisplayDimensions(w,h);}\n'
            '    IOReturn getDotPitch(uint32_t *pitch) override {')
picture_call = 'surfaceScale::picture(srcRect,dstRect,width,height,' if gop_new else 'surfaceScale::picture(firstRect,secondRect,width,height,'
if body.count(picture_call) != 2:
    raise SystemExit('display: the two places that read a swap\'s rectangles were not found')
body = body.replace(picture_call,
                    picture_call.replace('picture(', 'pictureOn(') + 'gSurfaceLooks?gSurfaceTold[0]:0,gSurfaceLooks?gSurfaceTold[1]:0,')
body = once(body, """                    (word(kRequestDims)==fit.toWidth && word(kRequestDims+4)==fit.toHeight))) {""",
            """                    (word(kRequestDims)==fit.toWidth && word(kRequestDims+4)==fit.toHeight) ||
                    (gSurfaceLooks && word(kRequestDims)==gSurfaceTold[0] && word(kRequestDims+4)==gSurfaceTold[1]))) {""")
# The source may be as large as the copy can reduce: twice the real panel, also when macOS is told more.
body = once(body, 'putNumber(source,"MaxSrcRectWidth",surfaceScaling()?2*width:width)',
            'putNumber(source,"MaxSrcRectWidth",surfaceScaling()?2*(gSurfaceLooks?gSurfacePanel[0]:width):width)')
# Surface, round 60: several sizes to choose between while the system runs (the owner, 2026-12-23: all of them in one place). The way
# is the one UniXNU-sheng's external display driver uses on this same family (package/ShengExternalDisplay.cpp): one timing element
# for each size, the first preferred by its score, and macOS names the one it wants in setDigitalOutMode. Here every timing is the
# same panel; they differ in what macOS draws at, and the copy reduces it (SurfaceScale.h sizes()). With surface-looks given there
# is the one size, as in round 58.
body = once(body, 'static uint32_t gSurfacePanel[2],gSurfaceTold[2];static bool gSurfaceLooks;',
            'static uint32_t gSurfacePanel[2],gSurfaceTold[2];static bool gSurfaceLooks;\n'
            'static uint32_t gSurfaceModes[6][2];static unsigned gSurfaceModeCount,gSurfaceModeNow,gSurfaceWatch;static uint64_t gSurfaceBlankAt;\n'
            '// The upright size (switch turn): whether one is in use, for the touch screen (SurfaceInput.cpp), and which way up (surface_backlight_ctl.c).\n'
            'extern "C" { extern volatile uint32_t surface_display_turned,surface_turn_way; unsigned surface_switch_get(const char *name,unsigned otherwise); }')
body = once(body, '            installBootDimensions(toldWidth,toldHeight);\n',
            """            {
                unsigned named=0;
                const bool one=PE_parse_boot_argn("surface-looks",&named,sizeof(named)) || !surfaceScaling();
                gSurfaceModeNow=0;
                gSurfaceModeCount=one?1:surfaceScale::sizes(gSurfacePanel[0],gSurfacePanel[1],toldWidth,toldHeight,gSurfaceModes,6,surface_switch_get("turn",1u)!=0u);
                if(one){gSurfaceModes[0][0]=toldWidth;gSurfaceModes[0][1]=toldHeight;}
                if(gSurfaceModeCount>1)IOLog("Yoga FB: %u sizes for macOS to choose between; it starts with %ux%u\\n",gSurfaceModeCount,toldWidth,toldHeight);
            }
            installBootDimensions(toldWidth,toldHeight);
""")
body = once(body, '            native_legacy_ioav_timing_colors(timing,timingColors);\n',
            """            native_legacy_ioav_timing_colors(timing,timingColors);
            bool surfaceTimings=true;
            if(gSurfaceModeCount>1) {
                const uint32_t first=200000;memcpy(reinterpret_cast<uint8_t *>(timing)+kIOAVElementScore,&first,4);
            }
            for(unsigned i=1;i<gSurfaceModeCount && surfaceTimings;++i) {
                uint8_t more[80]={};const uint32_t w=gSurfaceModes[i][0],h=gSurfaceModes[i][1],across=w+160,down=h+23;
                auto put=[&](unsigned offset,uint32_t value){memcpy(more+offset,&value,4);};
                put(4,across);put(8,w);put(12,32);put(16,80);put(20,48);put(28,1);
                put(36,down);put(40,h);put(44,6);put(48,14);put(52,3);put(56,hz<<16);
                put(68,(uint32_t)((uint64_t)across*down*hz));
                OSObject *element=native_legacy_ioav_timing(more,2,4);
                if(!element){surfaceTimings=false;break;}
                ident(element,kDisplayTimingID+i);
                const uint32_t score=100000-i;memcpy(reinterpret_cast<uint8_t *>(element)+kIOAVElementScore,&score,4);
                native_legacy_ioav_timing_colors(element,timingColors);
                surfaceTimings=timings->setObject(element);
                element->release();
            }
            if(!surfaceTimings)break;
""")
body = once(body, """        if(colorID!=kDisplayColorID || timingID!=kDisplayTimingID)return kIOReturnBadArgument;
        uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
""", """        const unsigned surfaceMode=timingID>=kDisplayTimingID?(unsigned)(timingID-kDisplayTimingID):~0u;
        if(colorID!=kDisplayColorID || (surfaceMode && surfaceMode>=gSurfaceModeCount))return kIOReturnBadArgument;
        if(gSurfaceModeCount>1)gSurfaceWatch=3;
        if(gSurfaceModeCount>1 && surfaceMode!=gSurfaceModeNow) {
            uint64_t surfaceDarkFor=0;
            if(gSurfaceBlankAt)absolutetime_to_nanoseconds(mach_absolute_time()-gSurfaceBlankAt,&surfaceDarkFor);
            const bool surfaceWaking=surface_sleep_waking()!=0;
            if(surfaceScale::namedInTheDark(surfaceMode,gSurfaceModeNow,gSurfaceBlankAt!=0,surfaceDarkFor,surfaceWaking)) {
                IOLog("Yoga FB: size %u of %u was named as the display came back on (dark for %llu ms, just back from sleep %u); macOS still draws size %u, %ux%u: not followed\\n",surfaceMode+1,
                      gSurfaceModeCount,(unsigned long long)(surfaceDarkFor/1000000),unsigned(surfaceWaking),gSurfaceModeNow+1,gSurfaceTold[0],gSurfaceTold[1]);
                timingID=(uint32_t)(kDisplayTimingID+gSurfaceModeNow);
            } else {
                surfaceChoose(surfaceMode);
                surface_backlight_resized();
                IOLog("Yoga FB: macOS chose size %u of %u: it draws at %ux%u for the panel's %ux%u\\n",surfaceMode+1,gSurfaceModeCount,gSurfaceTold[0],gSurfaceTold[1],
                      gSurfacePanel[0],gSurfacePanel[1]);
            }
        }
        uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
""")
# Surface, rounds 75 to 77: the size after a sleep. When the display comes back on, the display family names the first size again
# (boots 53, 56 and 58 of 2026-12-23: 'request_power_change ... powerstate 1', then 'macOS chose size 1 of 5' 0.1 ms later) while
# macOS goes on drawing at the size the owner had chosen, into the upper left of the same large surface. The driver followed the
# naming, so the picture, taken for a part of the larger size, filled the panel's upper left five eighths (his photographs).
# Rounds 75 and 76 tried to read the drawn size from the swap and could not: boot 58 logged the swaps, and after the naming their
# rectangles, their dimensions and their surface are all those of the size named (3512x2342), with the picture in a part of it;
# those fields come from what this driver reports, not from what macOS draws.
# Round 77: the naming itself is not followed when it comes while the display is dark: the last swap had no surface (macOS sends
# such a swap as it puts the display to sleep, boots 36, 53, 56 and 58) and that was more than a second ago, which no choice made
# by a person at the screen can be (SurfaceScale.h namedInTheDark()). The size, the dimensions macOS reads and the properties stay
# those of the size in use. The first three swaps after every naming are still logged.
body = once(body, '    IOReturn setDigitalOutMode(uint32_t colorID,uint32_t timingID) override {\n',
            """    void surfaceChoose(unsigned mode) {
        gSurfaceModeNow=mode;
        gSurfaceTold[0]=gSurfaceModes[mode][0];gSurfaceTold[1]=gSurfaceModes[mode][1];
        gSurfaceLooks=gSurfaceTold[0]!=gSurfacePanel[0] || gSurfaceTold[1]!=gSurfacePanel[1];
        __atomic_store_n(&surface_display_turned,surfaceScale::upright(gSurfaceTold[0],gSurfaceTold[1],gSurfacePanel[0],gSurfacePanel[1])?1u:0u,__ATOMIC_RELAXED);
        installBootDimensions(gSurfaceTold[0],gSurfaceTold[1]);
    }
    IOReturn setDigitalOutMode(uint32_t colorID,uint32_t timingID) override {
""")
body = once(body, """surface=surfaces[0];
            uint32_t width=0,height=0;panelDimensions(&width,&height);
""", """surface=surfaces[0];
            gSurfaceBlankAt=surface?0:mach_absolute_time();      // when the display last got a swap without a surface; 0 once it has one again
            // Round 82: the size macOS draws at, as the menu bar tool tells it after a choice made there (kern.surface_display_draws).
            // It differs from this driver's only when macOS changed its drawing without a naming (see surface_backlight_ctl.c).
            if(const uint32_t surfaceAsked=__atomic_exchange_n(&surface_display_asked,0u,__ATOMIC_ACQ_REL)) {
                unsigned surfaceFound=~0u;
                for(unsigned i=0;i<gSurfaceModeCount;++i)if(gSurfaceModes[i][0]==surfaceAsked)surfaceFound=i;
                if(gSurfaceModeCount>1 && surfaceFound<gSurfaceModeCount && surfaceFound!=gSurfaceModeNow) {
                    const unsigned surfaceWas=gSurfaceModeNow;
                    surfaceChoose(surfaceFound);
                    gSurfaceWatch=3;
                    IOLog("Yoga FB: the menu says macOS draws %u pixels across: size %u of %u taken without a naming (it was %u); it draws at %ux%u for the panel's %ux%u\\n",surfaceAsked,
                          surfaceFound+1,gSurfaceModeCount,surfaceWas+1,gSurfaceTold[0],gSurfaceTold[1],gSurfacePanel[0],gSurfacePanel[1]);
                }
            }
            if(gSurfaceWatch && surface && surface->metaCast("IOSurface")) {
                uint32_t watchFirst[4]={},watchSecond[4]={};
                memcpy(watchFirst,bytes+kRequestRect0,sizeof(watchFirst));memcpy(watchSecond,bytes+kRequestRect1,sizeof(watchSecond));
                --gSurfaceWatch;
                IOLog("Yoga FB: a swap after size %u was named: rectangles %u,%u,%u,%u and %u,%u,%u,%u, dimensions %ux%u, surface %llux%llu\\\\n",gSurfaceModeNow+1,
                      watchFirst[0],watchFirst[1],watchFirst[2],watchFirst[3],watchSecond[0],watchSecond[1],watchSecond[2],watchSecond[3],
                      word(kRequestDims),word(kRequestDims+4),(unsigned long long)native_legacy_surface_width(surface),(unsigned long long)native_legacy_surface_height(surface));
            }
            uint32_t width=0,height=0;panelDimensions(&width,&height);
""")
# Surface, round 61: a swap that changes nothing. With the brightness service published, WindowServer sends one beside its request to
# go dark when the display sleeps: no surface, no layer named as updated or disabled. The pinned check takes a swap without a surface
# only if it disables layers, so this one was refused ('rejected swap reason=2', 'verify_swap failed', boot 36 of 2026-12-23, three
# sleeps), and in that boot the power daemon then held every sleep for 28 to 30 s (boot 35, without the service: 5 s, no such swap).
# It is accepted now and shows nothing new: what is on the panel stays.
body = once(body, 'native_legacy_blank_state(word(kRequestMasks),word(kRequestMasks+4),word(kRequestMasks+8))) {\n                reason=5;accepted=true;',
            '(native_legacy_blank_state(word(kRequestMasks),word(kRequestMasks+4),word(kRequestMasks+8)) ||\n'
            '                (!word(kRequestMasks) && !word(kRequestMasks+4)))) {\n                reason=5;accepted=true;')
body = once(body, '            // Validated blank swap (all layers disabled over black): solid-fill the actual GOP.\n',
            '            // Validated blank swap (all layers disabled over black): solid-fill the actual GOP.\n'
            '            uint32_t surfaceMasks[2]={};memcpy(surfaceMasks,reinterpret_cast<const unsigned char *>(request)+kRequestMasks,sizeof(surfaceMasks));\n'
            '            const bool surfaceUnchanged=!surfaceMasks[0] && !surfaceMasks[1];   // Surface: nothing updated, nothing disabled\n'
            '            if(surfaceUnchanged){static uint32_t told;++told;if((told&(told-1))==0)IOLog("Yoga FB: a swap that changes nothing (%u); the picture stays\\n",told);}\n')
body = once(body, 'if(surface_display_blank() && !native_legacy_fill_pixels(', 'if(!surfaceUnchanged && surface_display_blank() && !native_legacy_fill_pixels(')
# What the driver asks of the reference board and of display hardware it drives itself: hooks declared weak_import, each used only after a
# look whether it is there. The kernel's link cannot leave a weak import undefined (the first build of this driver stopped at 21 of them, on
# 2026-12-28, at the very end), and a placeholder function would tell the driver that the hook is there. So each hook this build does not have
# becomes a constant null pointer of its own type: the same look, answered with no. HAVE: those this port's GPU and disk drivers define.
HAVE = {'native_adreno_both_rings_fences', 'native_adreno_fences', 'native_adreno_fences_detail', 'native_adreno_surface_fence', 'native_adreno_register_display_wake',
        'native_adreno_arm_display_watch', 'native_adreno_disarm_display_watch', 'native_adreno_ring_done_lockfree', 'native_adreno_scanout_released',
        'native_ufs_dpu_map', 'native_ufs_dpu_state'}
absent = []
def without(found):
    result, name, arguments = found[1].strip(), found[2], found[3]
    if name in HAVE: return found[0]
    absent.append(name)
    return f'static {result} (*const {name})({arguments})=nullptr;'
if gop_new:
    body = re.sub(r'^extern "C" ([\w \t]+?[ \t\*]+)(\w+)\(((?:[^()]|\([^()]*\))*)\)\s*__attribute__\(\(weak_import\)\);', without, body, flags=re.M)
    body = re.sub(r'&(' + '|'.join(absent) + r')\b', r'\1', body)
    left = set(re.findall(r'\b(\w+)\s*(?:\((?:[^()]|\([^()]*\))*\))?\s*__attribute__\(\(weak_import\)\);', body)) - HAVE
    if left or len(absent) != 21 or len(set(absent)) != 21:
        raise SystemExit(f'display: {len(absent)} optional hooks answered with no, 21 expected; still open: {sorted(left)}')
staged.write_text(body)
script = once(driver.read_text(), 'from kernel_target import',
              f'sys.path.insert(0, {str(driver.parent)!r})\nfrom kernel_target import')
script = once(script, 'ROOT = Path(__file__).resolve().parents[1]', f'ROOT = Path({str(tree)!r})')
script = once(script, "source = ROOT / 'drivers' / directory / filename", f'source = Path({str(staged)!r})')
script = once(script, "command += ['-I', str(out)]",
              f"command += ['-I', str(out), '-I', {str(gop.parent)!r}]")
compiler.write_text(script)
recipe = once(recipe, "ROOT / 'scripts/build-arm-driver.py'", 'yoga_driver')
sys.path.insert(0, str(tree / 'scripts'))
ctx = dict(__file__=str(tree / 'scripts/build-yoga-display.py'), yoga_abi=abi_path, yoga_probe=probe, yoga_driver=compiler)
exec(compile(recipe, str(builder), 'exec'), ctx)
out = ctx['OUT']
run = ctx['run']
require = ctx['require']
compile_cpp = ctx['compile_cpp']
macho = ctx['macho']
BASE = ctx['BASE']
slide = ctx['slide']
TRIPLE = ctx['TRIPLE']
sdk = ctx['sdk']
llvm = ctx['llvm']

import shutil
import struct
import subprocess


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


def emit_collection_bindings(out_dir, prefix, used, bindings_map):
    text, addresses = '.text\n.p2align 2\n', ''
    for name in sorted(used):
        va = bindings_map[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (out_dir / f'{prefix}-bindings.S').write_text(text)
    (out_dir / f'{prefix}-addresses.S').write_text(addresses)
    objs = []
    for stem in (f'{prefix}-bindings', f'{prefix}-addresses'):
        o = out_dir / f'{stem}.o'
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', out_dir / f'{stem}.S', '-o', o])
        objs.append(o)
    return objs


extra_objects = []
extra_sources = [scale_header]

# SoftwareAES (IOAESAccelerator) for macOS: unblocks AppleImage4 on /defaults.
aes_out = out / 'software-aes'
aes_out.mkdir(parents=True, exist_ok=True)
aes_abi_path = tables / f'software-aes-{BUILD}.json'
aes_abi = json.loads(aes_abi_path.read_text())
require(aes_abi['kernelcache_sha256'] == ctx['abi']['kernelcache_sha256'], 'AES fixture of the same collection')
require(int(aes_abi['instance_size'], 16) == 0x120, 'IOAESAccelerator instance size of OriginalAESABI.h')
aes_src = tree / 'drivers/SoftwareAES/NativeAES.cpp'
aes_probe = device / 'package/yoga-usb/YogaSoftwareAes.cpp'
compile_cpp(aes_src, aes_out / 'NativeAES.o', ('-DNATIVE_AES_DARWIN26=1',))
aes_raw = (aes_out / 'NativeAES.o').read_bytes()
aes_found = object_symbols(aes_raw)
aes_slots = [(int(t, 16), int(d, 16)) for t, d in aes_abi['slots']]
aes_pure = int(aes_abi['pure_target'], 16)
aes_bindings = {n: int(v, 16) + slide for n, v in aes_abi['bindings'].items()}
aes_vt = '__ZTV9NativeAES'
aes_family = ('19IOCryptoAccelerator', '16IOAESAccelerator')
aes_entries = object_vtable(aes_raw, aes_found, aes_vt, len(aes_slots) + 1)
require(all(aes_entries[:len(aes_slots)]) and not aes_entries[len(aes_slots)],
        f'{aes_vt}: exactly the {len(aes_slots)} IOAESAccelerator entries')
aes_own = ('__ZN9NativeAES', '__ZNK9NativeAES')
for i, (name, word) in enumerate(aes_entries[:len(aes_slots)]):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == aes_slots[i][1],
            f'{aes_vt} slot {i} ({name}) signed with the original diversity {aes_slots[i][1]:#x}')
    if name.startswith(aes_own):
        continue
    if any(c in name for c in aes_family):
        require(aes_slots[i][0] != aes_pure, f'{aes_vt} slot {i}: the abstract original slot is implemented')
        require(aes_bindings.setdefault(name, aes_slots[i][0] + slide) == aes_slots[i][0] + slide,
                f'{aes_vt} slot {i} ({name}) is the original entry')
    else:
        require(i < BASE, f'{aes_vt} slot {i} ({name}) is a kernel method within the IOService slots')
aes_used = {n for n, _, k in aes_found if k == 1 and any(c in n for c in aes_family)}
require(not (aes_used - set(aes_bindings)), f'AES imports bound to the collection: {sorted(aes_used - set(aes_bindings))}')
aes_used |= {e[0] for e in aes_entries[:len(aes_slots)] if not e[0].startswith(aes_own) and any(c in e[0] for c in aes_family)}
aes_bind_objs = emit_collection_bindings(aes_out, 'aes', aes_used, aes_bindings)
aes_late = aes_out / 'NativeAES.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_NativeAES.cpp', aes_out / 'NativeAES.o', aes_late])
compile_cpp(aes_probe, aes_out / 'YogaSoftwareAes.o', ())
extra_objects += [aes_late, *aes_bind_objs, aes_out / 'YogaSoftwareAes.o']
extra_sources += [aes_abi_path, aes_src, tree / 'drivers/SoftwareAES/OriginalAESABI.h', aes_probe]
print(f'Yoga SoftwareAES: {len(aes_used)} original bindings, {aes_vt} matches {len(aes_slots)} diversities')

# Minimal en0 IOEthernetController for macOS: supplies MAC for IOTimeSyncFamily / clocksyncd / WindowServer.
eth_out = out / 'ethernet'
eth_out.mkdir(parents=True, exist_ok=True)
eth_abi_path = tables / f'net-ether-{BUILD}.json'
eth_abi = json.loads(eth_abi_path.read_text())
require(eth_abi['kernelcache_sha256'] == ctx['abi']['kernelcache_sha256'], 'Ethernet fixture of the same collection')
macsdk = run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
ionet = tree / '.cache/IONetworkingFamily-188'
if not (ionet / 'IONetworkController.h').is_file():
    subprocess.run(['git', 'clone', '-q', '--depth', '1', '--branch', 'IONetworkingFamily-188',
                    'https://github.com/apple-oss-distributions/IONetworkingFamily.git', str(ionet)], check=True)
ionet_include = eth_out / 'include/IOKit'
ionet_include.mkdir(parents=True, exist_ok=True)
if not (ionet_include / 'network').exists():
    (ionet_include / 'network').symlink_to(ionet)
eth_src = device / 'package/yoga-usb/YogaEthernet.cpp'
compile_cpp(eth_src, eth_out / 'YogaEthernet.o',
            ('-I', str(eth_out / 'include'),
             '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers',
             f'-DYOGA_ETHERNET_CONTROLLER_SIZE={eth_abi["instance_size"]}'))
eth_raw = (eth_out / 'YogaEthernet.o').read_bytes()
eth_found = object_symbols(eth_raw)
eth_pure = int(eth_abi['pure_target'], 16)
eth_bindings = {n: int(v, 16) + slide for n, v in eth_abi['bindings'].items()}
eth_family = tuple(f'{len(c)}{c}' for c in (
    'IONetworkController', 'IOEthernetController', 'IONetworkMedium',
    'IONetworkInterface', 'IOEthernetInterface', 'IOOutputQueue'))
eth_used = {n for n, _, k in eth_found if k == 1 and any(c in n for c in eth_family)}
eth_slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi['slots']]
eth_vt = '__ZTV12YogaEthernet'
eth_own = ('__ZN12YogaEthernet', '__ZNK12YogaEthernet')
eth_entries = object_vtable(eth_raw, eth_found, eth_vt, len(eth_slots) + 1)
require(all(eth_entries[:len(eth_slots)]) and not eth_entries[len(eth_slots)],
        f'{eth_vt}: exactly the {len(eth_slots)} IOEthernetController entries')
override_slot = {}
for i, (name, word) in enumerate(eth_entries[:len(eth_slots)]):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == eth_slots[i][1],
            f'{eth_vt} slot {i} ({name}) signed with the original diversity {eth_slots[i][1]:#x}')
    if name.startswith(eth_own):
        override_slot[name[len(eth_own[0]) if name.startswith(eth_own[0]) else len(eth_own[1]):]] = i
    elif any(c in name for c in eth_family):
        require(eth_slots[i][0] != eth_pure, f'{eth_vt} slot {i}: the abstract original slot is implemented')
        require(eth_bindings.setdefault(name, eth_slots[i][0] + slide) == eth_slots[i][0] + slide,
                f'{eth_vt} slot {i} ({name}) is the original entry')
    else:
        require(i < BASE, f'{eth_vt} slot {i} ({name}) is a kernel method within the IOService slots')
for name in sorted(eth_used - set(eth_bindings)):
    tail = next((name[len(q):] for q in ('__ZN20IOEthernetController', '__ZNK20IOEthernetController')
                 if name.startswith(q)), None)
    if tail in override_slot:
        eth_bindings[name] = eth_slots[override_slot[tail]][0] + slide
eth_used.update(e[0] for e in eth_entries[:len(eth_slots)] if not e[0].startswith(eth_own) and any(c in e[0] for c in eth_family))
for name in sorted(eth_used - set(eth_bindings)):
    require(False, f'{name}: bound to the collection')
eth_bind_objs = emit_collection_bindings(eth_out, 'eth', eth_used, eth_bindings)
eth_late = eth_out / 'YogaEthernet.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_YogaEthernet.cpp', eth_out / 'YogaEthernet.o', eth_late])
extra_objects += [eth_late, *eth_bind_objs]

# Surface: Wi-Fi (surface-wifi=4). The radio's driver is the component UniXNU/Ath12kWifi (Linux's ath12k and mac80211, GPL-2.0 parts among them); the network
# side is UniXNU-sheng's WifiNet.cpp and ShengEthernet.cpp (BSD-2-Clause-Patent), which present en0 to this same system as a Wi-Fi interface. Both are pinned
# checkouts (tools/build-local.sh), neither is part of this repository. ShengEthernet's second class derives from IOEthernetInterface; both of its tables are
# held against the collection's, slot for slot, as YogaEthernet's is above.
wifi_ref = Path(os.environ['SURFACE_WIFI_REFERENCE']).resolve() / 'package'
wifi_component = Path(os.environ['SURFACE_WIFI_COMPONENT']).resolve()
wifi_eth_src = wifi_ref / 'ShengEthernet.cpp'
# AirDrop's interface is no network of its own: without this configd makes a service of awdl0, gives it an address, and devices on the
# local network are no longer found by name (yzddmr6/onepluspad-2pro-macos c2646ec, BSD-2-Clause-Patent).
wifi_eth_text = wifi_eth_src.read_text()
awdl_role = '        interface->setProperty("IO80211VirtualInterfaceRole", "AirLink");\n'
require(wifi_eth_text.count(awdl_role) == 1, 'ShengEthernet.cpp: the place where awdl0 gets its role')
# In a folder of its own and under the original's name: the compiler names the function that registers the classes after the file.
wifi_eth_made = eth_out / 'made/ShengEthernet.cpp'
wifi_eth_made.parent.mkdir(parents=True, exist_ok=True)
# The peer-to-peer service (wifip2pd) asks for AirDrop's interface once, as it starts, 5 s before the card has answered; the refusal
# here is what it never gets over (boot 44: 'IOServiceOpen failed with 0xe00002c7', 'Failed to bind to awdl0'), and while it is in that
# state it holds airportd's own first join back. Ending the service afterwards made macOS join a network by itself in 9 starts of 14 and,
# done earlier, in 0 of 2 (builds fc58fa2, 166b8a6). So the service is kept waiting until the card has answered, in this port's own
# code (SurfaceWifiStack.cpp, surface_wifi_wait_for_card: that one program only, 45 s at the most), and is refused after that as before.
wifi_eth_refusal = '        if (!(isAwdl ? gAwdlKernelRequest : gWifiKernelRequest)) return kIOReturnNotReady;\n'
require(wifi_eth_text.count(wifi_eth_refusal) == 1, 'ShengEthernet.cpp: the place where a connection is refused before the card is there')
wifi_eth_made.write_text('extern "C" void surface_wifi_wait_for_card(void);\n' +
                         wifi_eth_text.replace(awdl_role, awdl_role + '        interface->setProperty("HiddenInterface", true);\n')
                         .replace(wifi_eth_refusal, '        if (!(isAwdl ? gAwdlKernelRequest : gWifiKernelRequest)) surface_wifi_wait_for_card();\n' + wifi_eth_refusal))
compile_cpp(wifi_eth_made, eth_out / 'ShengEthernet.o',
            ('-I', str(wifi_ref), '-I', str(eth_out / 'include'),
             '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers',
             f'-DSHENG_ETHERNET_CONTROLLER_SIZE={eth_abi["instance_size"]}',
             f'-DSHENG_ETHERNET_INTERFACE_SIZE={eth_abi["interface_instance_size"]}', '-Wno-error'))
wifi_raw = (eth_out / 'ShengEthernet.o').read_bytes()
wifi_found = object_symbols(wifi_raw)
wifi_used = {n for n, _, k in wifi_found if k == 1 and any(c in n for c in eth_family)}


def family_table(cls, base, slots):
    table = f'__ZTV{len(cls)}{cls}'
    own = (f'__ZN{len(cls)}{cls}', f'__ZNK{len(cls)}{cls}')
    entries = object_vtable(wifi_raw, wifi_found, table, len(slots) + 1)
    require(all(entries[:len(slots)]) and not entries[len(slots)], f'{table}: exactly the {len(slots)} {base} entries')
    overridden = {}
    for i, (name, word) in enumerate(entries[:len(slots)]):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
                f'{table} slot {i} ({name}) signed with the original diversity {slots[i][1]:#x}')
        if name.startswith(own):
            overridden[name[len(own[0]) if name.startswith(own[0]) else len(own[1]):]] = i
        elif any(c in name for c in eth_family):
            require(slots[i][0] != eth_pure, f'{table} slot {i}: the abstract original slot is implemented')
            require(eth_bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide, f'{table} slot {i} ({name}) is the original entry')
        else:
            require(i < BASE, f'{table} slot {i} ({name}) is a kernel method within the IOService slots')
    for name in sorted(wifi_used - set(eth_bindings)):
        tail = next((name[len(q):] for q in (f'__ZN{len(base)}{base}', f'__ZNK{len(base)}{base}') if name.startswith(q)), None)
        if tail in overridden:
            eth_bindings[name] = slots[overridden[tail]][0] + slide
    wifi_used.update(e[0] for e in entries[:len(slots)] if not e[0].startswith(own) and any(c in e[0] for c in eth_family))


family_table('ShengEthernet', 'IOEthernetController', eth_slots)
family_table('ShengWifiInterface', 'IOEthernetInterface', [(int(t, 16), int(d, 16)) for t, d in eth_abi['interface_slots']])
for name in sorted(wifi_used - set(eth_bindings)):
    require(False, f'{name}: bound to the collection')
wifi_late = eth_out / 'ShengEthernet.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_ShengEthernet.cpp', eth_out / 'ShengEthernet.o', wifi_late])
wifi_includes = ('-I', str(wifi_component / 'include'))
# Round 66: the copy with this board's lines in its log (scripts/surface-wifi-net.py: who asks, when a scan is asked for and told
# ended, how many results were read; no network's name or address). The pinned source's own headers are beside the original.
wifi_net_src = eth_out / 'WifiNet.surface.cpp'
print(subprocess.run([sys.executable, str(device / 'scripts/surface-wifi-net.py'), str(wifi_ref / 'WifiNet.cpp'), str(wifi_net_src)],
                     check=True, stdout=subprocess.PIPE, text=True).stdout, end='', flush=True)
compile_cpp(wifi_net_src, eth_out / 'WifiNet.o', (*wifi_includes, '-I', str(wifi_ref), '-I', str(device / 'package/yoga-usb'), '-Wno-error'))   # SurfaceWifi6.h
# 2026-12-27: AirDrop's interface (awdl0), upstream's own file unchanged. It starts only with the boot argument awdl=1; without it the
# interface is not made (ShengEthernet.cpp) and this code returns at its first line.
compile_cpp(wifi_ref / 'WifiAwdl.cpp', eth_out / 'WifiAwdl.o', (*wifi_includes, '-I', str(wifi_ref), '-Wno-error'))
compile_cpp(device / 'package/yoga-usb/SurfaceWifiStack.cpp', eth_out / 'SurfaceWifiStack.o', wifi_includes)
print('Surface Wi-Fi: compiling the component', flush=True)
wifi_module = [Path(line.split(' ', 1)[1]) for line in subprocess.run([sys.executable, str(device / 'scripts/build-surface-wifi.py'), str(wifi_component), str(out / 'ath12k-wifi'),
    TRIPLE, str(llvm)], check=True, stdout=subprocess.PIPE, text=True).stdout.splitlines() if line.startswith('OBJ ')]
require(len(wifi_module) > 100, 'the Wi-Fi component\'s objects')
# Names of the family both classes use are bound once.
extra_objects += [wifi_late, *emit_collection_bindings(eth_out, 'wifi-eth', wifi_used - eth_used, eth_bindings), eth_out / 'WifiNet.o', eth_out / 'WifiAwdl.o', eth_out / 'SurfaceWifiStack.o', *wifi_module]
extra_sources += [wifi_eth_src, wifi_ref / 'WifiNet.cpp', wifi_ref / 'WifiAwdl.cpp', wifi_ref / 'WifiAwdl.h', wifi_ref / 'WifiAwdlCore.h', device / 'scripts/surface-wifi-net.py', device / 'package/yoga-usb/SurfaceWifiStack.cpp', device / 'package/yoga-usb/SurfaceWifi6.h', device / 'package/yoga-usb/SurfaceWifiStack.h', wifi_component / 'include/nw_abi.h']
print(f'Surface Wi-Fi: {len(wifi_module)} component objects, {len(wifi_used)} original bindings')
extra_sources += [eth_abi_path, eth_src]
print(f'Yoga Ethernet: {len(eth_used)} original bindings, {eth_vt} matches {len(eth_slots)} diversities')

# Surface: USB mice and keyboards on the port without the disk (SurfaceUsbInput.cpp). Compiled against Apple's public IOHIDFamily
# headers of the profile's pinned source, so every IOHIDDevice virtual signs with its real name's discriminator, and bound to the
# family of the collection through the reference's fixture, as the reference does for its own keyboard cover.
hid_out = out / 'usb-input'
hid_out.mkdir(parents=True, exist_ok=True)
hid_abi_path = tables / f'hid-device-{BUILD}.json'
hid_abi = json.loads(hid_abi_path.read_text())
require(hid_abi['kernelcache_sha256'] == ctx['abi']['kernelcache_sha256'], 'HID fixture of the same collection')
hid_tag = 'IOHIDFamily-2238.120.5'
hid_family_source = tree / 'refer/IOHIDFamily'
if not (hid_family_source / 'IOHIDFamily/IOHIDDevice.h').is_file():
    hid_family_source = tree / '.cache' / hid_tag
    if not (hid_family_source / 'IOHIDFamily/IOHIDDevice.h').is_file():
        subprocess.run(['git', 'clone', '-q', '--depth', '1', '--branch', hid_tag,
                        'https://github.com/apple-oss-distributions/IOHIDFamily.git', str(hid_family_source)], check=True)
hid_include = hid_out / 'include'
shutil.rmtree(hid_include, ignore_errors=True)
for source_dir, relative in ((hid_family_source / 'IOHIDFamily', 'IOKit/hid'),
                             (hid_family_source / 'IOHIDSystem/IOKit/hidsystem', 'IOKit/hidsystem')):
    (hid_include / relative).mkdir(parents=True)
    for path in sorted(source_dir.glob('*.h')):
        shutil.copyfile(path, hid_include / relative / path.name)
shutil.copyfile(Path(macsdk) / 'usr/include/TargetConditionals.h', hid_include / 'TargetConditionals.h')
hid_src = device / 'package/yoga-usb/SurfaceUsbInput.cpp'
compile_cpp(hid_src, hid_out / 'SurfaceUsbInput.o',
            ('-I', str(hid_include), '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers'))
hid_raw = (hid_out / 'SurfaceUsbInput.o').read_bytes()
hid_found = object_symbols(hid_raw)
hid_slots = [(int(t, 16), int(d, 16)) for t, d in hid_abi['slots']]
hid_pure = int(hid_abi['pure_target'], 16)
hid_bindings = {n: int(v, 16) + slide for n, v in hid_abi['bindings'].items()}
hid_vt = '__ZTV13SurfaceUsbHid'
hid_own = ('__ZN13SurfaceUsbHid', '__ZNK13SurfaceUsbHid')
hid_entries = object_vtable(hid_raw, hid_found, hid_vt, len(hid_slots) + 1)
require(all(hid_entries[:len(hid_slots)]) and not hid_entries[len(hid_slots)],
        f'{hid_vt}: exactly the {len(hid_slots)} IOHIDDevice entries')
for i, (name, word) in enumerate(hid_entries[:len(hid_slots)]):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == hid_slots[i][1],
            f'{hid_vt} slot {i} ({name}) signed with the original diversity {hid_slots[i][1]:#x}')
    if name.startswith(hid_own):
        continue
    if '11IOHIDDevice' in name:
        require(hid_slots[i][0] != hid_pure, f'{hid_vt} slot {i}: the abstract original slot is implemented')
        require(hid_bindings.setdefault(name, hid_slots[i][0] + slide) == hid_slots[i][0] + slide,
                f'{hid_vt} slot {i} ({name}) is the original entry')
    else:
        require(i < BASE, f'{hid_vt} slot {i} ({name}) is a kernel method within the IOService slots')
hid_used = {n for n, _, k in hid_found if k == 1 and '11IOHIDDevice' in n}
# A direct call of a base method this class overrides: its slot is that of the override, else that of its name's discriminator.
hid_override = {}
for i, (name, _) in enumerate(hid_entries[:len(hid_slots)]):
    if name.startswith(hid_own):
        hid_override[name.split('13SurfaceUsbHid', 1)[1]] = i
for name in sorted(hid_used - set(hid_bindings)):
    slot = hid_override.get(name.split('11IOHIDDevice', 1)[1])
    if slot is None:
        matches = [i for i, (_, d) in enumerate(hid_slots) if d == ctx['discriminator'](name[1:])]
        require(len(matches) == 1, f'{name}: one original IOHIDDevice slot with its discriminator')
        slot = matches[0]
    require(hid_slots[slot][0] != hid_pure, f'{name}: not an abstract original slot')
    hid_bindings[name] = hid_slots[slot][0] + slide
hid_used |= {e[0] for e in hid_entries[:len(hid_slots)] if '11IOHIDDevice' in e[0]}
hid_bind_objs = emit_collection_bindings(hid_out, 'hid', hid_used, hid_bindings)
hid_late = hid_out / 'SurfaceUsbInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_SurfaceUsbInput.cpp', hid_out / 'SurfaceUsbInput.o', hid_late])
extra_objects += [hid_late, *hid_bind_objs]
extra_sources += [hid_abi_path, hid_src, device / 'package/yoga-usb/usb_hid.h', device / 'package/yoga-usb/SurfaceInput.h', device / 'package/yoga-usb/xhci.h']
print(f'Surface USB input: {len(hid_used)} original bindings, {hid_vt} matches {len(hid_slots)} diversities')


def family_class(raw, own, base, table, discriminator, slide):
    """A class of this port's on top of one of the family's: every entry of its table of methods is signed as the family's own is, the
    entries it does not make itself are the family's (or the kernel's, within IOService's part), and what it calls of the family by name
    has one place. Returns the names to bind and where each is."""
    found, slots, pure = object_symbols(raw), [(int(t, 16), int(d, 16)) for t, d in table['slots']], int(table['pure_target'], 16)
    bindings = {n: int(v, 16) + slide for n, v in table['bindings'].items()}
    vt, mine, theirs = f'__ZTV{len(own)}{own}', (f'__ZN{len(own)}{own}', f'__ZNK{len(own)}{own}'), f'{len(base)}{base}'
    entries = object_vtable(raw, found, vt, len(slots) + 1)
    require(all(entries[:len(slots)]) and not entries[len(slots)], f'{vt}: exactly the {len(slots)} entries of {base}')
    override = {}
    for i, (name, word) in enumerate(entries[:len(slots)]):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
                f'{vt} slot {i} ({name}) signed with the original diversity {slots[i][1]:#x}')
        if name.startswith(mine):
            override[name.split(f'{len(own)}{own}', 1)[1]] = i
        elif theirs in name:
            require(slots[i][0] != pure, f'{vt} slot {i}: the abstract original slot is implemented')
            require(bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide, f'{vt} slot {i} ({name}) is the original entry')
        else:
            require(i < table['base_slots'], f'{vt} slot {i} ({name}) is a kernel method within the IOService slots')
    used = {n for n, _, k in found if k == 1 and theirs in n} | {n for n, _, k in found if k == 1 and n in table['bindings']}
    for name in sorted(used - set(bindings)):
        slot = override.get(name.split(theirs, 1)[1])
        if slot is None:
            matches = [i for i, (_, d) in enumerate(slots) if d == discriminator(name[1:])]
            require(len(matches) == 1, f'{name}: one original {base} slot with its discriminator')
            slot = matches[0]
        require(slots[slot][0] != pure, f'{name}: not an abstract original slot')
        bindings[name] = slots[slot][0] + slide
    return used | {name for name, _ in entries[:len(slots)] if theirs in name}, bindings


# Surface: the light sensor for macOS's automatic brightness (SurfaceLight.cpp, 2026-12-29), a class on top of the same family's
# IOHIDEventService, compiled against the same headers (abi/README.md, hid-event).
light_out = out / 'light'
light_out.mkdir(parents=True, exist_ok=True)
light_abi_path = tables / f'hid-event-{BUILD}.json'
light_abi = json.loads(light_abi_path.read_text())
require(light_abi['kernelcache_sha256'] == ctx['abi']['kernelcache_sha256'] and int(light_abi['instance_size'], 16) == 0xc8, 'HID event fixture of the same collection')
light_src = device / 'package/yoga-usb/SurfaceLight.cpp'
extra_sources += [light_abi_path, light_src]
try:
    compile_cpp(light_src, light_out / 'SurfaceLight.o', ('-I', str(hid_include), '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers'))
    light_used, light_bindings = family_class((light_out / 'SurfaceLight.o').read_bytes(), 'SurfaceLight', 'IOHIDEventService', light_abi, ctx['discriminator'], slide)
    light_late = light_out / 'SurfaceLight.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_SurfaceLight.cpp', light_out / 'SurfaceLight.o', light_late])
    extra_objects += [light_late, *emit_collection_bindings(light_out, 'light', light_used, light_bindings)]
    print(f'Surface light: {len(light_used)} original bindings, SurfaceLight matches {len(light_abi["slots"])} diversities')
except (Exception, SystemExit) as error:
    # Written without a Mac to compile it on. A mistake here costs the automatic brightness and nothing else: the values are taken, macOS gets none.
    print(f'WARNING: the light sensor\'s service for macOS was NOT built ({type(error).__name__}: {error}). The build goes on without automatic\n'
          '         brightness; everything else is as before. Tell Claude.', flush=True)
    compile_cpp(light_src, light_out / 'SurfaceLight.none.o', ('-DSURFACE_LIGHT_NONE=1',))
    extra_objects.append(light_out / 'SurfaceLight.none.o')

# Surface: the USB-C port without the system disk under macOS's own xHCI driver (SurfaceUsbApple.cpp, 2026-12-30): a class on top of
# AppleUSBXHCI by the table of this collection (abi/README.md, usb-xhci). The declarations are made from the table; the compiled class is
# then held against it entry by entry, and every IOService method the original makes itself must be the original's in the class too.
xhci_out = out / 'usb-apple'
xhci_out.mkdir(parents=True, exist_ok=True)
xhci_abi_path = tables / f'usb-xhci-{BUILD}.json'
xhci_src = device / 'package/yoga-usb/SurfaceUsbApple.cpp'
xhci_gen = device / 'scripts/surface-usb-xhci-abi.py'
extra_sources += [xhci_abi_path, xhci_src, xhci_gen, device / 'package/yoga-usb/SurfaceUsbSources.h']
try:
    xhci_abi = json.loads(xhci_abi_path.read_text())
    require(xhci_abi['kernelcache_sha256'] == ctx['abi']['kernelcache_sha256'], 'xHCI table of the same collection')
    subprocess.run([sys.executable, str(xhci_gen), str(xhci_abi_path), str(xhci_out / 'OriginalUsbXhciABI.h')], check=True)
    compile_cpp(xhci_src, xhci_out / 'SurfaceUsbApple.o', ('-I', str(xhci_out), '-I', str(device / 'package/yoga-usb')))
    xhci_raw = (xhci_out / 'SurfaceUsbApple.o').read_bytes()
    xhci_table = dict(xhci_abi, slots=[[t, d] for t, d in xhci_abi['slots']])
    xhci_used, xhci_bindings = family_class(xhci_raw, 'SurfaceXhci', 'AppleUSBXHCI', xhci_table, ctx['discriminator'], slide)
    xhci_entries = object_vtable(xhci_raw, object_symbols(xhci_raw), '__ZTV11SurfaceXhci', len(xhci_abi['slots']))
    xhci_text = range(*(int(x, 16) for x in xhci_abi['kernel_text']))
    xhci_mine = {'27maxCapabilityForDomainStateEm': 260, xhci_abi['methods']['292']['name']: 292, xhci_abi['methods']['419']['name']: 419, xhci_abi['methods']['421']['name']: 421}
    xhci_made = {}
    for i, (name, _) in enumerate(xhci_entries):
        if name.startswith(('__ZN11SurfaceXhci', '__ZNK11SurfaceXhci')):
            xhci_made[i] = name
        elif i < xhci_abi['base_slots'] and int(xhci_abi['slots'][i][0], 16) not in xhci_text and i not in (0, 1, 7):
            # Below the kernel's own code: a method the original's extensions make. The class must reach it, not IOService's.
            require('12AppleUSBXHCI' in name, f'__ZTV11SurfaceXhci slot {i} ({name}) reaches the original\'s own method')
    # Destructors, the class's own description and its allocation are every class's own (slots 0, 1, 7 and the like within IOService's part).
    xhci_changed = {i: n for i, n in xhci_made.items() if i >= xhci_abi['base_slots'] or int(xhci_abi['slots'][i][0], 16) not in xhci_text and i not in (0, 1, 7)}
    require(sorted(xhci_changed) == sorted(xhci_mine.values()) and all(any(tail in xhci_changed[slot] for tail in (t,)) for t, slot in xhci_mine.items()),
            f'SurfaceXhci changes the four methods it says and no other: {xhci_changed}')
    xhci_late = xhci_out / 'SurfaceUsbApple.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_SurfaceUsbApple.cpp', xhci_out / 'SurfaceUsbApple.o', xhci_late])
    extra_objects += [xhci_late, *emit_collection_bindings(xhci_out, 'usb-apple', xhci_used, xhci_bindings)]
    print(f'Surface USB under macOS\'s driver: {len(xhci_used)} original bindings, SurfaceXhci matches {len(xhci_abi["slots"])} diversities, changes slots {sorted(xhci_changed)}')
except (Exception, SystemExit) as error:
    # Written without a Mac to compile it on. A mistake here costs kern.surface_usb_apple and nothing else: the port stays with this port's own driver.
    print(f'WARNING: macOS\'s own USB driver for the other port was NOT built ({type(error).__name__}: {error}). The build goes on without it\n'
          '         (kern.surface_usb_apple answers -100); everything else is as before. Tell Claude.', flush=True)
    compile_cpp(xhci_src, xhci_out / 'SurfaceUsbApple.none.o', ('-DSURFACE_USB_APPLE_NONE=1',))
    extra_objects.append(xhci_out / 'SurfaceUsbApple.none.o')

# Surface: the external display as a second screen of macOS (SurfaceExternalDisplay.cpp, 2027-01-01, switch dp stage 5): a second class on
# top of the same IOMobileFramebufferLegacy as the panel's, by the same table and the same generated header. It is held against the table
# entry by entry as the other classes of this file are (family_class), and as UniXNU-sheng's recipe holds its own external display: no
# method the family makes itself may be the kernel's in this class. What it uses of the family and the panel's class already has keeps its
# one place (original-bindings.o); only what is new gets a binding here.
screen_out = out / 'screen'
screen_out.mkdir(parents=True, exist_ok=True)
screen_src = device / 'package/yoga-usb/SurfaceExternalDisplay.cpp'
extra_sources += [screen_src, device / 'package/yoga-usb/surface_dp_screen.h', device / 'package/yoga-usb/surface_dp_sink.h', device / 'package/yoga-usb/surface_screen_copy.h']
try:
    screen_obj = screen_out / 'SurfaceExternalDisplay.o'
    compile_cpp(screen_src, screen_obj, ('-I', str(out), '-I', str(gop.parent)))
    screen_raw = screen_obj.read_bytes()
    screen_used, screen_bindings = family_class(screen_raw, 'SurfaceExternalDisplay', 'IOMobileFramebufferLegacy', ctx['abi'], ctx['discriminator'], slide)
    screen_entries = object_vtable(screen_raw, object_symbols(screen_raw), '__ZTV22SurfaceExternalDisplay', len(ctx['slots']))
    for i, (name, _) in enumerate(screen_entries):
        if '22SurfaceExternalDisplay' not in name and '25IOMobileFramebufferLegacy' not in name:
            require(ctx['slots'][i][0] not in ctx['legacy_family'], f'SurfaceExternalDisplay slot {i} ({name}): the family makes this method itself')
    for name in sorted(screen_used & set(ctx['bindings'])):
        require(screen_bindings[name] == ctx['bindings'][name], f'{name}: one place for the panel\'s class and the screen\'s')
    screen_new = screen_used - set(ctx['bindings'])
    screen_late = screen_out / 'SurfaceExternalDisplay.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_SurfaceExternalDisplay.cpp', screen_obj, screen_late])
    extra_objects += [screen_late, *(emit_collection_bindings(screen_out, 'screen', screen_new, screen_bindings) if screen_new else [])]
    print(f'Surface screen: SurfaceExternalDisplay matches {len(ctx["slots"])} diversities, {len(screen_used)} original bindings ({len(screen_new)} of them new: {sorted(screen_new)})')
except (Exception, SystemExit) as error:
    # Written without a Mac to compile it on. A mistake here costs the external display as a screen of macOS and nothing else: stage 5 of the
    # switch dp then does what stage 4 does (the picture of bars), and the panel's class is as before.
    print(f'WARNING: the external display\'s screen for macOS was NOT built ({type(error).__name__}: {error}). The build goes on without it\n'
          '         (an external display shows the test picture, as before); everything else is as before. Tell Claude.', flush=True)
    compile_cpp(screen_src, screen_out / 'SurfaceExternalDisplay.none.o', ('-DSURFACE_SCREEN_NONE=1',))
    extra_objects.append(screen_out / 'SurfaceExternalDisplay.none.o')

archive = out / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
ctx['run'](['xcrun', 'ar', 'rcs', archive, ctx['late'], out / 'original-bindings.o',
            out / 'original-addresses.o', out / 'LegacyDisplayProbe.o', out / 'LegacyDisplaySupport27.o',
            *extra_objects])
sources = [builder, abi_path, probe, driver, compiler, staged, Path(__file__).resolve(), *extra_sources,
           *sorted((tree / 'drivers/GopFramebuffer').glob('*.h')),
           tree / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp']
sha = ctx['sha']
report = dict(source_sha256={str(p): sha(p) for p in sources},
              archive_sha256=sha(archive), kernelcache_sha256=ctx['abi']['kernelcache_sha256'],
              generated_abi_sha256=sha(out / 'OriginalLegacyFramebufferABI.h'),
              compiled_object_sha256=sha(ctx['obj']), bindings={n: hex(v) for n, v in ctx['bindings'].items()},
              virtual_entries=len(ctx['slots']), owned_entries=ctx['owned'], inherited_native_entries=ctx['native'],
              original_bindings='fixed-collection-addresses', original_instructions_modified=False)
(out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
print('Yoga GOP framebuffer archive', sha(archive))
