// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which kind of drawing goes wrong on this machine's GPU? Every check here draws something whose every pixel can be worked out on the
// CPU, reads it back and compares. It was written for the garbled desktop of the native Metal plug-in (boot 49, 2026-12-28).
//
//     surface-gpu-check [-q] [name ...]      -q: only the checks that fail, and the sum
//
// One line for a check. A failing one says how many pixels are wrong, by how much at most, the box around them, the first one, and a map
// of 16 x 8 fields (digits: tenths of the field's pixels that are wrong, '.' none, '#' all), which tells blocks from stripes from noise
// without a photo. tools/build-gpu-check.py runs it on the Mac it is built on, where every check has to pass.
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static NSString *const kShaders = @
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct V { float4 at [[position]]; float2 uv; };\n"
"vertex V v_full(uint i [[vertex_id]]) {\n"
"    float2 p = float2(float((i << 1) & 2), float(i & 2));\n"
"    V o; o.at = float4(p * 2.0 - 1.0, 0.0, 1.0); o.uv = float2(p.x, 1.0 - p.y); return o;\n"
"}\n"
// The pattern: every pixel says where it is. 8 bits of x, 8 bits of y, and the bits above them.
"static float4 pattern(uint2 p) {\n"
"    return float4(float(p.x & 255), float(p.y & 255), float(((p.x >> 8) & 15) | (((p.y >> 8) & 15) << 4)), 255.0) / 255.0;\n"
"}\n"
"fragment float4 f_pattern(V in [[stage_in]]) { return pattern(uint2(in.at.xy)); }\n"
"fragment float4 f_read(V in [[stage_in]], texture2d<float> t [[texture(0)]]) { return t.read(uint2(in.at.xy)); }\n"
"fragment float4 f_sample(V in [[stage_in]], texture2d<float> t [[texture(0)]]) {\n"
"    constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::nearest);\n"
"    return t.sample(s, in.at.xy / float2(t.get_width(), t.get_height()));\n"
"}\n"
"fragment float4 f_linear(V in [[stage_in]], texture2d<float> t [[texture(0)]]) {\n"
"    constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::linear);\n"
"    return t.sample(s, in.at.xy / float2(t.get_width(), t.get_height()));\n"
"}\n"
"fragment float4 f_level(V in [[stage_in]], texture2d<float> t [[texture(0)]], constant uint &level [[buffer(0)]]) {\n"
"    return t.read(uint2(in.at.xy) >> level, level);\n"
"}\n"
"fragment float4 f_add(V in [[stage_in]], texture2d<float> t [[texture(0)]]) {\n"
"    return t.read(uint2(in.at.xy)) + float4(1.0, 2.0, 3.0, 0.0) / 255.0;\n"
"}\n"
"fragment float4 f_fetch(float4 was [[color(0)]]) { return was + float4(1.0, 2.0, 3.0, 0.0) / 255.0; }\n"
"fragment float4 f_fetch_one(float4 was [[color(0)]], constant float4 &more [[buffer(0)]]) { return was + more; }\n"
"fragment float4 f_colour(constant float4 &c [[buffer(0)]]) { return c; }\n"
"fragment float4 f_table(V in [[stage_in]], constant float4 *c [[buffer(0)]]) {\n"
"    uint2 p = uint2(in.at.xy); return c[(p.x / 4 + (p.y / 4) * 16) & 255];\n"
"}\n"
"struct Two { float4 a [[color(0)]]; float4 b [[color(1)]]; };\n"
"fragment Two f_two(V in [[stage_in]]) { Two o; o.a = pattern(uint2(in.at.xy)); o.b = float4(o.a.gbr, 1.0); return o; }\n"
"struct Box { float4 rect; float4 colour; };\n"
"struct C { float4 at [[position]]; float4 colour [[flat]]; };\n"
"vertex C v_box(uint i [[vertex_id]], uint n [[instance_id]], constant Box *b [[buffer(0)]], constant float2 &size [[buffer(1)]]) {\n"
"    float2 corner = float2(float(i & 1), float((i >> 1) & 1));\n"
"    float2 p = (b[n].rect.xy + corner * b[n].rect.zw) / size;\n"
"    C o; o.at = float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0); o.colour = b[n].colour; return o;\n"
"}\n"
"fragment float4 f_flat(C in [[stage_in]]) { return in.colour; }\n"
"struct In { float2 at [[attribute(0)]]; float4 colour [[attribute(1)]]; };\n"
"vertex C v_attr(In in [[stage_in]], constant float2 &size [[buffer(1)]]) {\n"
"    float2 p = in.at / size; C o; o.at = float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0); o.colour = in.colour; return o;\n"
"}\n"
"vertex V v_depth(uint i [[vertex_id]], constant float &z [[buffer(0)]]) {\n"
"    float2 p = float2(float((i << 1) & 2), float(i & 2));\n"
"    V o; o.at = float4(p * 2.0 - 1.0, z, 1.0); o.uv = p; return o;\n"
"}\n"
"kernel void k_pattern(texture2d<float, access::write> t [[texture(0)]], uint2 p [[thread_position_in_grid]]) { t.write(pattern(p), p); }\n"
"kernel void k_add(texture2d<float, access::read> a [[texture(0)]], texture2d<float, access::write> b [[texture(1)]],\n"
"                  uint2 p [[thread_position_in_grid]]) { b.write(a.read(p) + float4(1.0, 2.0, 3.0, 0.0) / 255.0, p); }\n"
"kernel void k_buffer(device uint *b [[buffer(0)]], uint i [[thread_position_in_grid]]) { b[i] = i * 2654435761u ^ (i >> 7); }\n";

typedef void (^Want)(int x, int y, int *rgb);          // the red, green and blue a pixel should have, 0..255

static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static id<MTLLibrary> lib;
static NSMutableDictionary<NSString *, id> *pipes;
static int passed, failed, broken, quiet;
static NSString *trouble;                               // why the check in hand could not run

static void patternWant(int x, int y, int *c) { c[0] = x & 255; c[1] = y & 255; c[2] = ((x >> 8) & 15) | (((y >> 8) & 15) << 4); }

static void say(const char *name, NSString *what) { printf("%s: %s\n", name, what.UTF8String); fflush(stdout); }

static id<MTLRenderPipelineState> pipe_(NSString *v, NSString *f, MTLPixelFormat format, NSUInteger samples, NSUInteger targets, BOOL blend, MTLPixelFormat depth,
                                        MTLVertexDescriptor *layout) {
    NSString *key = [NSString stringWithFormat:@"%@ %@ %lu %lu %lu %d %lu", v, f, (unsigned long)format, (unsigned long)samples, (unsigned long)targets, blend,
                                               (unsigned long)depth];
    id<MTLRenderPipelineState> made = pipes[key];
    if (made) return made;
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:v];
    d.fragmentFunction = f.length ? [lib newFunctionWithName:f] : nil;
    d.rasterSampleCount = samples;
    d.vertexDescriptor = layout;
    for (NSUInteger i = 0; i < targets; i++) {
        d.colorAttachments[i].pixelFormat = format;
        if (blend) {
            d.colorAttachments[i].blendingEnabled = YES;
            d.colorAttachments[i].sourceRGBBlendFactor = MTLBlendFactorOne;
            d.colorAttachments[i].sourceAlphaBlendFactor = MTLBlendFactorOne;
            d.colorAttachments[i].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            d.colorAttachments[i].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        }
    }
    if (depth != MTLPixelFormatInvalid) {
        d.depthAttachmentPixelFormat = depth;
        d.stencilAttachmentPixelFormat = depth;
    }
    NSError *error = nil;
    made = [dev newRenderPipelineStateWithDescriptor:d error:&error];
    if (made) pipes[key] = made;
    else trouble = [NSString stringWithFormat:@"no pipeline %@: %@", key, error.localizedDescription];
    return made;
}
static id<MTLRenderPipelineState> simple(NSString *f, MTLPixelFormat format) { return pipe_(@"v_full", f, format, 1, 1, NO, MTLPixelFormatInvalid, nil); }
static id<MTLComputePipelineState> kernel_(NSString *name) {
    id<MTLComputePipelineState> made = pipes[name];
    if (made) return made;
    NSError *error = nil;
    made = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:name] error:&error];
    if (made) pipes[name] = made;
    else trouble = [NSString stringWithFormat:@"no kernel %@: %@", name, error.localizedDescription];
    return made;
}
static id<MTLTexture> texture(int w, int h, MTLPixelFormat format, MTLStorageMode mode, MTLTextureUsage usage, NSUInteger levels, NSUInteger samples) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:(NSUInteger)w height:(NSUInteger)h mipmapped:levels > 1];
    d.mipmapLevelCount = levels;
    d.usage = usage;
    d.storageMode = mode;
    if (samples > 1) { d.textureType = MTLTextureType2DMultisample; d.sampleCount = samples; }
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    if (!t) trouble = [NSString stringWithFormat:@"no texture %dx%d of format %lu", w, h, (unsigned long)format];
    return t;
}
static id<MTLTexture> target(int w, int h, MTLPixelFormat format) {
    return texture(w, h, format, MTLStorageModePrivate, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead, 1, 1);
}
static MTLRenderPassDescriptor *pass(id<MTLTexture> t, BOOL clear, MTLClearColor colour) {
    MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
    p.colorAttachments[0].texture = t;
    p.colorAttachments[0].loadAction = clear ? MTLLoadActionClear : MTLLoadActionLoad;
    p.colorAttachments[0].storeAction = MTLStoreActionStore;
    p.colorAttachments[0].clearColor = colour;
    return p;
}
static const MTLClearColor kMagenta = {1.0, 0.0, 1.0, 1.0};
static void whole(id<MTLCommandBuffer> c, id<MTLTexture> to, NSString *f, id<MTLTexture> from) {
    id<MTLRenderPipelineState> state = simple(f, to.pixelFormat);
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:pass(to, YES, kMagenta)];
    if (state) {
        [e setRenderPipelineState:state];
        if (from) [e setFragmentTexture:from atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    [e endEncoding];
}
static BOOL finish(id<MTLCommandBuffer> c) {
    [c commit];
    [c waitUntilCompleted];
    if (c.status == MTLCommandBufferStatusError) { trouble = [NSString stringWithFormat:@"the GPU's answer: %@", c.error.localizedDescription]; return NO; }
    return YES;
}

static float halfOf(uint16_t h) {
    const int e = (h >> 10) & 31, m = h & 1023;
    const float v = e == 0 ? (float)m / 16777216.0f : e == 31 ? 65504.0f : (float)(m + 1024) * powf(2.0f, (float)e - 25.0f);
    return (h & 0x8000) ? -v : v;
}
static void pixel(const uint8_t *p, MTLPixelFormat format, int *c) {
    uint32_t v;
    uint16_t h[4];
    switch (format) {
    case MTLPixelFormatRGBA8Unorm: c[0] = p[0]; c[1] = p[1]; c[2] = p[2]; return;
    case MTLPixelFormatR8Unorm: c[0] = p[0]; c[1] = c[2] = 0; return;
    case MTLPixelFormatBGR10A2Unorm:
        memcpy(&v, p, 4);
        c[0] = (int)(((v >> 20) & 1023) * 255u + 511u) / 1023; c[1] = (int)(((v >> 10) & 1023) * 255u + 511u) / 1023; c[2] = (int)((v & 1023) * 255u + 511u) / 1023;
        return;
    case MTLPixelFormatRGBA16Float:
        memcpy(h, p, 8);
        for (int i = 0; i < 3; i++) c[i] = (int)lrintf(halfOf(h[i]) * 255.0f);
        return;
    default: c[0] = p[2]; c[1] = p[1]; c[2] = p[0]; return;                          // BGRA8
    }
}
static size_t bytesOf(MTLPixelFormat f) { return f == MTLPixelFormatRGBA16Float ? 8 : f == MTLPixelFormatR8Unorm ? 1 : 4; }

static void (^spy)(const uint8_t *data, size_t row, int w, int h);      // one more look at a picture that came out wrong

static void judge(const char *name, const uint8_t *data, size_t row, int w, int h, MTLPixelFormat format, int allowed, Want want) {
    long bad = 0;
    int most = 0, x0 = w, y0 = h, x1 = -1, y1 = -1, first[8] = {0};
    static long wrong[8][16], all[8][16];
    memset(wrong, 0, sizeof wrong);
    memset(all, 0, sizeof all);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int got[3], due[3];
        pixel(data + (size_t)y * row + (size_t)x * bytesOf(format), format, got);
        want(x, y, due);
        int off = 0;
        for (int i = 0; i < (format == MTLPixelFormatR8Unorm ? 1 : 3); i++) { const int d = abs(got[i] - due[i]); if (d > off) off = d; }
        const int fy = y * 8 / h, fx = x * 16 / w;
        all[fy][fx]++;
        if (off <= allowed) continue;
        if (!bad) { first[0] = x; first[1] = y; memcpy(first + 2, got, sizeof got); memcpy(first + 5, due, sizeof due); }
        bad++;
        wrong[fy][fx]++;
        if (off > most) most = off;
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
    }
    if (!bad) { passed++; if (!quiet) say(name, @"right"); return; }
    failed++;
    char map[8 * 17 + 1];
    int n = 0;
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 16; x++) {
            const long part = all[y][x] ? wrong[y][x] * 10 / all[y][x] : 0;
            map[n++] = !wrong[y][x] ? '.' : part >= 10 ? '#' : (char)('0' + part);
        }
        map[n++] = y < 7 ? '/' : 0;
    }
    say(name, [NSString stringWithFormat:@"WRONG in %ld of %ld pixels (%dx%d), by %d at most, box %d,%d-%d,%d, first at %d,%d: %d %d %d, should be %d %d %d, map %s",
                                         bad, (long)w * h, w, h, most, x0, y0, x1, y1, first[0], first[1], first[2], first[3], first[4], first[5], first[6], first[7], map]);
    if (spy) spy(data, row, w, h);
}
// A texture back through a blit into a buffer the CPU reads.
static void check(const char *name, id<MTLTexture> t, NSUInteger level, int allowed, Want want) {
    const int w = (int)MAX(t.width >> level, 1ul), h = (int)MAX(t.height >> level, 1ul);
    const size_t row = ((size_t)w * bytesOf(t.pixelFormat) + 255) & ~(size_t)255;
    id<MTLBuffer> b = trouble ? nil : [dev newBufferWithLength:row * (size_t)h options:MTLResourceStorageModeShared];
    if (b) {
        id<MTLCommandBuffer> c = [queue commandBuffer];
        id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
        [e copyFromTexture:t sourceSlice:0 sourceLevel:level sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                  toBuffer:b destinationOffset:0 destinationBytesPerRow:row destinationBytesPerImage:row * (size_t)h];
        [e endEncoding];
        finish(c);
    }
    if (trouble || !b) { broken++; say(name, [@"could not run: " stringByAppendingString:trouble ?: @"no buffer"]); return; }
    judge(name, b.contents, row, w, h, t.pixelFormat, allowed, want);
}

static void fillPattern(uint8_t *to, size_t row, int w, int h) {
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int c[3];
        patternWant(x, y, c);
        uint8_t *p = to + (size_t)y * row + (size_t)x * 4;
        p[0] = (uint8_t)c[2]; p[1] = (uint8_t)c[1]; p[2] = (uint8_t)c[0]; p[3] = 255;
    }
}
static id<MTLTexture> uploaded(int w, int h, MTLStorageMode mode) {
    id<MTLTexture> t = texture(w, h, MTLPixelFormatBGRA8Unorm, mode, MTLTextureUsageShaderRead, 1, 1);
    id<MTLBuffer> b = [dev newBufferWithLength:(NSUInteger)w * (NSUInteger)h * 4 options:MTLResourceStorageModeShared];
    if (!t || !b) return nil;
    fillPattern(b.contents, (size_t)w * 4, w, h);
    if (mode == MTLStorageModeShared) {
        [t replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)w, (NSUInteger)h) mipmapLevel:0 withBytes:b.contents bytesPerRow:(NSUInteger)w * 4];
        return t;
    }
    id<MTLCommandBuffer> c = [queue commandBuffer];
    id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
    [e copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:(NSUInteger)w * 4 sourceBytesPerImage:(NSUInteger)w * (NSUInteger)h * 4
           sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1) toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
    [e endEncoding];
    finish(c);
    return t;
}

typedef struct { float rect[4], colour[4]; } Box;
// 41 x 23 boxes of 11 x 9 pixels on a grid of 13 x 11, each its own colour; the background shows between them.
enum { kAcross = 41, kDown = 23 };
static void boxColour(int i, int *c) { c[0] = (i * 37) & 255; c[1] = (i * 91 + 40) & 255; c[2] = (i * 13 + 90) & 255; }
static void boxes(Box *b) {
    for (int i = 0; i < kAcross * kDown; i++) {
        int c[3];
        boxColour(i, c);
        b[i] = (Box){{(float)((i % kAcross) * 13 + 1), (float)((i / kAcross) * 11 + 1), 11.0f, 9.0f}, {(float)c[0] / 255.0f, (float)c[1] / 255.0f, (float)c[2] / 255.0f, 1.0f}};
    }
}
static const Want kBoxes = ^(int x, int y, int *c) {
    const int i = x / 13 + (y / 11) * kAcross;
    const bool in = x % 13 >= 1 && x % 13 < 12 && y % 11 >= 1 && y % 11 < 10;
    if (in) boxColour(i, c); else { c[0] = c[2] = 255; c[1] = 0; }
};
static const Want kPattern = ^(int x, int y, int *c) { patternWant(x, y, c); };

typedef void (*Check)(const char *name);

static void clears(MTLPixelFormat format, const char *name) {
    id<MTLTexture> t = target(733, 419, format);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    [[c renderCommandEncoderWithDescriptor:pass(t, YES, MTLClearColorMake(0.2, 0.4, 0.8, 1.0))] endEncoding];
    finish(c);
    check(name, t, 0, 1, ^(int x, int y, int *w) { (void)x; (void)y; w[0] = 51; w[1] = 102; w[2] = 204; });
}
static void clear8(const char *n) { clears(MTLPixelFormatBGRA8Unorm, n); }
static void clear10(const char *n) { clears(MTLPixelFormatBGR10A2Unorm, n); }
static void clear16(const char *n) { clears(MTLPixelFormatRGBA16Float, n); }

static void draws(int w, int h, MTLPixelFormat format, const char *name) {
    id<MTLTexture> t = target(w, h, format);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    whole(c, t, @"f_pattern", nil);
    finish(c);
    check(name, t, 0, 1, kPattern);
}
static void draw8(const char *n) { draws(733, 419, MTLPixelFormatBGRA8Unorm, n); }
static void draw10(const char *n) { draws(733, 419, MTLPixelFormatBGR10A2Unorm, n); }
static void draw16(const char *n) { draws(733, 419, MTLPixelFormatRGBA16Float, n); }
static void drawTiny(const char *n) { draws(37, 29, MTLPixelFormatBGRA8Unorm, n); }
static void drawScreen(const char *n) { draws(2196, 1464, MTLPixelFormatBGRA8Unorm, n); }

static void blitOnly(const char *n) { check(n, uploaded(733, 419, MTLStorageModePrivate), 0, 0, kPattern); }
static void replaced(const char *n) { check(n, uploaded(733, 419, MTLStorageModeShared), 0, 0, kPattern); }

static void through(NSString *f, MTLStorageMode mode, int w, int h, int allowed, const char *name) {
    id<MTLTexture> from = uploaded(w, h, mode), to = target(w, h, MTLPixelFormatBGRA8Unorm);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    whole(c, to, f, from);
    finish(c);
    check(name, to, 0, allowed, kPattern);
}
static void reads(const char *n) { through(@"f_read", MTLStorageModeShared, 733, 419, 0, n); }
static void samples(const char *n) { through(@"f_sample", MTLStorageModeShared, 733, 419, 0, n); }
static void samplesPrivate(const char *n) { through(@"f_sample", MTLStorageModePrivate, 733, 419, 0, n); }
static void samplesLinear(const char *n) { through(@"f_linear", MTLStorageModePrivate, 512, 256, 1, n); }

static void chain(int w, int h, BOOL together, const char *name) {
    id<MTLTexture> t[2] = {target(w, h, MTLPixelFormatBGRA8Unorm), target(w, h, MTLPixelFormatBGRA8Unorm)};
    id<MTLCommandBuffer> c = [queue commandBuffer];
    [[c renderCommandEncoderWithDescriptor:pass(t[0], YES, MTLClearColorMake(0.0, 0.0, 0.0, 1.0))] endEncoding];
    for (int i = 0; i < 12; i++) {
        if (!together) { [c commit]; c = [queue commandBuffer]; }
        whole(c, t[(i + 1) & 1], @"f_add", t[i & 1]);
    }
    finish(c);
    check(name, t[0], 0, 0, ^(int x, int y, int *w_) { (void)x; (void)y; w_[0] = 12; w_[1] = 24; w_[2] = 36; });
}
static void chainOne(const char *n) { chain(733, 419, YES, n); }
static void chainMany(const char *n) { chain(733, 419, NO, n); }
static void chainScreen(const char *n) { chain(2196, 1464, YES, n); }

static void computes(const char *name) {
    id<MTLTexture> t = texture(512, 384, MTLPixelFormatRGBA8Unorm, MTLStorageModePrivate, MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead, 1, 1);
    id<MTLComputePipelineState> k = kernel_(@"k_pattern");
    id<MTLCommandBuffer> c = [queue commandBuffer];
    if (k && t) {
        id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
        [e setComputePipelineState:k];
        [e setTexture:t atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake(64, 48, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        [e endEncoding];
    }
    finish(c);
    check(name, t, 0, 0, kPattern);
}
// Drawn, changed by a kernel, drawn from again, four times over: what each writes has to reach the next.
static void mixed(const char *name) {
    const MTLTextureUsage all = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    id<MTLTexture> a = texture(512, 384, MTLPixelFormatRGBA8Unorm, MTLStorageModePrivate, all, 1, 1), b = texture(512, 384, MTLPixelFormatRGBA8Unorm, MTLStorageModePrivate, all, 1, 1);
    id<MTLComputePipelineState> k = kernel_(@"k_add");
    id<MTLCommandBuffer> c = [queue commandBuffer];
    if (a && b && k) {
        [[c renderCommandEncoderWithDescriptor:pass(a, YES, MTLClearColorMake(0.0, 0.0, 0.0, 1.0))] endEncoding];
        for (int i = 0; i < 4; i++) {
            id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
            [e setComputePipelineState:k];
            [e setTexture:a atIndex:0];
            [e setTexture:b atIndex:1];
            [e dispatchThreadgroups:MTLSizeMake(64, 48, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            [e endEncoding];
            whole(c, a, @"f_add", b);
        }
    }
    finish(c);
    check(name, a, 0, 0, ^(int x, int y, int *w) { (void)x; (void)y; w[0] = 8; w[1] = 16; w[2] = 24; });
}
static void bufferWrites(const char *name) {
    enum { kWords = 65536 };
    id<MTLBuffer> b = [dev newBufferWithLength:kWords * 4 options:MTLResourceStorageModeShared];
    id<MTLComputePipelineState> k = kernel_(@"k_buffer");
    id<MTLCommandBuffer> c = [queue commandBuffer];
    if (b && k) {
        id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
        [e setComputePipelineState:k];
        [e setBuffer:b offset:0 atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake(kWords / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [e endEncoding];
    }
    finish(c);
    if (trouble || !b) { broken++; say(name, [@"could not run: " stringByAppendingString:trouble ?: @"no buffer"]); return; }
    const uint32_t *v = b.contents;
    long bad = 0, first = -1;
    for (uint32_t i = 0; i < kWords; i++) if (v[i] != ((i * 2654435761u) ^ (i >> 7))) { if (first < 0) first = i; bad++; }
    if (!bad) { passed++; if (!quiet) say(name, @"right"); return; }
    failed++;
    say(name, [NSString stringWithFormat:@"WRONG in %ld of %d words, first at %ld: %x, should be %x", bad, (int)kWords, first, v[first], ((uint32_t)first * 2654435761u) ^ ((uint32_t)first >> 7)]);
}

static void boxDraw(int how, const char *name) {
    enum { kCount = kAcross * kDown };
    const int w = kAcross * 13, h = kDown * 11;
    const float size[2] = {(float)w, (float)h};
    id<MTLTexture> t = target(w, h, MTLPixelFormatBGRA8Unorm);
    id<MTLBuffer> b = [dev newBufferWithLength:sizeof(Box) * kCount options:MTLResourceStorageModeShared];
    boxes(b.contents);
    MTLVertexDescriptor *layout = nil;
    if (how == 2) {
        layout = [MTLVertexDescriptor vertexDescriptor];
        layout.attributes[0].format = MTLVertexFormatFloat2;
        layout.attributes[1].format = MTLVertexFormatFloat4;
        layout.attributes[1].offset = 8;
        layout.layouts[0].stride = 24;
        for (int i = 0; i < 2; i++) layout.attributes[i].bufferIndex = 0;
    }
    id<MTLRenderPipelineState> state = pipe_(how == 2 ? @"v_attr" : @"v_box", @"f_flat", t.pixelFormat, 1, 1, NO, MTLPixelFormatInvalid, layout);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:pass(t, YES, kMagenta)];
    if (state) {
        [e setRenderPipelineState:state];
        [e setVertexBytes:size length:sizeof size atIndex:1];
        if (how == 0) {                                                                                  // one draw of 943 instances
            [e setVertexBuffer:b offset:0 atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:kCount];
        } else if (how == 1) {                                                                           // 943 draws, each with its own few bytes
            for (int i = 0; i < kCount; i++) {
                [e setVertexBytes:(const Box *)b.contents + i length:sizeof(Box) atIndex:0];
                [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            }
        } else {                                                                                         // one indexed draw with vertex attributes
            id<MTLBuffer> v = [dev newBufferWithLength:kCount * 4 * 24 options:MTLResourceStorageModeShared], n = [dev newBufferWithLength:kCount * 6 * 2 options:MTLResourceStorageModeShared];
            float *to = v.contents;
            uint16_t *index = n.contents;
            const Box *from = b.contents;
            for (int i = 0; i < kCount; i++) {
                for (int k = 0; k < 4; k++) {
                    *to++ = from[i].rect[0] + (float)(k & 1) * from[i].rect[2];
                    *to++ = from[i].rect[1] + (float)(k >> 1) * from[i].rect[3];
                    memcpy(to, from[i].colour, 16);
                    to += 4;
                }
                static const uint16_t order[6] = {0, 1, 2, 2, 1, 3};
                for (int k = 0; k < 6; k++) *index++ = (uint16_t)(i * 4 + order[k]);
            }
            [e setVertexBuffer:v offset:0 atIndex:0];
            [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:kCount * 6 indexType:MTLIndexTypeUInt16 indexBuffer:n indexBufferOffset:0];
        }
    }
    [e endEncoding];
    finish(c);
    check(name, t, 0, 1, kBoxes);
}
static void instances(const char *n) { boxDraw(0, n); }
static void manyDraws(const char *n) { boxDraw(1, n); }
static void indexed(const char *n) { boxDraw(2, n); }

// A window server's way: the picture stays, and one small part after the other is drawn again in a pass of its own.
static void parts(const char *name) {
    id<MTLTexture> t = target(733, 419, MTLPixelFormatBGRA8Unorm);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    whole(c, t, @"f_pattern", nil);
    id<MTLRenderPipelineState> state = simple(@"f_colour", t.pixelFormat);
    const float grey[4] = {0.4f, 0.4f, 0.4f, 1.0f};
    for (int i = 0; i < 24 && state; i++) {
        if (i % 6 == 5) { [c commit]; c = [queue commandBuffer]; }
        id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:pass(t, NO, kMagenta)];
        [e setRenderPipelineState:state];
        [e setScissorRect:(MTLScissorRect){(NSUInteger)(i * 30 + 3), (NSUInteger)(i * 17 + 1), 27, 15}];
        [e setFragmentBytes:grey length:sizeof grey atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
    }
    finish(c);
    check(name, t, 0, 0, ^(int x, int y, int *w) {
        for (int i = 0; i < 24; i++) if (x >= i * 30 + 3 && x < i * 30 + 30 && y >= i * 17 + 1 && y < i * 17 + 16) { w[0] = w[1] = w[2] = 102; return; }
        patternWant(x, y, w);
    });
}
static void blends(const char *name) {
    id<MTLTexture> t = target(733, 419, MTLPixelFormatBGRA8Unorm);
    id<MTLRenderPipelineState> state = pipe_(@"v_full", @"f_colour", t.pixelFormat, 1, 1, YES, MTLPixelFormatInvalid, nil);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:pass(t, YES, MTLClearColorMake(0.0, 0.0, 0.0, 1.0))];
    double due = 0.0;
    if (state) {
        [e setRenderPipelineState:state];
        for (int i = 0; i < 6; i++) {
            const float layer[4] = {0.2f, 0.1f, 0.05f, 0.25f};
            [e setFragmentBytes:layer length:sizeof layer atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            due = 0.2 + due * 0.75;
        }
    }
    [e endEncoding];
    finish(c);
    const int red = (int)lrint(due * 255.0);
    check(name, t, 0, 3, ^(int x, int y, int *w) { (void)x; (void)y; w[0] = red; w[1] = red / 2; w[2] = red / 4; });
}
// Every draw reads what the draw before it left in the same pixel ([[color(0)]]), as the glass effects do.
static void fetches(int w, int h, const char *name) {
    id<MTLTexture> t = target(w, h, MTLPixelFormatBGRA8Unorm);
    id<MTLRenderPipelineState> state = simple(@"f_fetch", t.pixelFormat);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:pass(t, YES, MTLClearColorMake(0.0, 0.0, 0.0, 1.0))];
    if (state) {
        [e setRenderPipelineState:state];
        for (int i = 0; i < 16; i++) [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    [e endEncoding];
    finish(c);
    check(name, t, 0, 0, ^(int x, int y, int *o) { (void)x; (void)y; o[0] = 16; o[1] = 32; o[2] = 48; });
}
// The same, but every draw adds a bit of its own (eight of them red, eight green), so that a wrong picture says which draws are missing: the
// first ones (their shader was not there yet), the last ones, or here one and there another (they did not wait for each other).
static void fetchesWhich(int w, int h, const char *name) {
    id<MTLTexture> t = target(w, h, MTLPixelFormatBGRA8Unorm);
    id<MTLRenderPipelineState> state = simple(@"f_fetch_one", t.pixelFormat);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:pass(t, YES, MTLClearColorMake(0.0, 0.0, 0.0, 1.0))];
    if (state) {
        [e setRenderPipelineState:state];
        for (int i = 0; i < 16; i++) {
            float more[4] = {i < 8 ? (float)(1 << i) / 255.0f : 0.0f, i >= 8 ? (float)(1 << (i - 8)) / 255.0f : 0.0f, 0.0f, 0.0f};
            [e setFragmentBytes:more length:sizeof more atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
    }
    [e endEncoding];
    finish(c);
    spy = ^(const uint8_t *data, size_t row, int width, int height) {
        static uint32_t seen[65536];
        memset(seen, 0, sizeof seen);
        for (int y = 0; y < height; y++) for (int x = 0; x < width; x++) {
            const uint8_t *p = data + (size_t)y * row + (size_t)x * 4;
            seen[(uint32_t)p[2] | (uint32_t)p[1] << 8]++;
        }
        NSMutableString *text = [NSMutableString stringWithString:@"draws that are there (. missing), most frequent first:"];
        for (int n = 0; n < 4; n++) {
            uint32_t best = 0;
            for (uint32_t i = 0; i < 65536; i++) if (seen[i] > seen[best]) best = i;
            if (!seen[best]) break;
            char bits[17] = {0};
            for (int i = 0; i < 16; i++) bits[i] = best >> i & 1 ? "0123456789abcdef"[i] : '.';
            [text appendFormat:@" %s in %u", bits, seen[best]];
            seen[best] = 0;
        }
        say(name, text);
    };
    check(name, t, 0, 0, ^(int x, int y, int *o) { (void)x; (void)y; o[0] = 255; o[1] = 255; o[2] = 0; });
    spy = nil;
}
static void fetchWhich(const char *n) { fetchesWhich(733, 419, n); }
static void fetchWhichScreen(const char *n) { fetchesWhich(2196, 1464, n); }
static void fetch(const char *n) { fetches(733, 419, n); }
static void fetchScreen(const char *n) { fetches(2196, 1464, n); }

static void resolves(const char *name) {
    id<MTLTexture> many = texture(733, 419, MTLPixelFormatBGRA8Unorm, MTLStorageModePrivate, MTLTextureUsageRenderTarget, 1, 4), t = target(733, 419, MTLPixelFormatBGRA8Unorm);
    id<MTLRenderPipelineState> state = pipe_(@"v_full", @"f_pattern", t.pixelFormat, 4, 1, NO, MTLPixelFormatInvalid, nil);
    MTLRenderPassDescriptor *p = pass(many, YES, kMagenta);
    p.colorAttachments[0].resolveTexture = t;
    p.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
    id<MTLCommandBuffer> c = [queue commandBuffer];
    if (many && state) {
        id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:p];
        [e setRenderPipelineState:state];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
    }
    finish(c);
    check(name, t, 0, 1, kPattern);
}
static void depthAndStencil(const char *name) {
    const MTLPixelFormat both = MTLPixelFormatDepth32Float_Stencil8;
    id<MTLTexture> t = target(733, 419, MTLPixelFormatBGRA8Unorm), z = texture(733, 419, both, MTLStorageModePrivate, MTLTextureUsageRenderTarget, 1, 1);
    id<MTLRenderPipelineState> state = pipe_(@"v_depth", @"f_colour", t.pixelFormat, 1, 1, NO, both, nil);
    MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
    d.depthCompareFunction = MTLCompareFunctionLess;
    d.depthWriteEnabled = YES;
    MTLStencilDescriptor *s = [MTLStencilDescriptor new];
    s.stencilCompareFunction = MTLCompareFunctionAlways;
    s.depthStencilPassOperation = MTLStencilOperationReplace;
    d.frontFaceStencil = d.backFaceStencil = s;
    id<MTLDepthStencilState> writes = [dev newDepthStencilStateWithDescriptor:d];
    d.depthCompareFunction = MTLCompareFunctionAlways;
    d.depthWriteEnabled = NO;
    s.stencilCompareFunction = MTLCompareFunctionEqual;
    s.depthStencilPassOperation = MTLStencilOperationKeep;
    d.frontFaceStencil = d.backFaceStencil = s;
    id<MTLDepthStencilState> tests = [dev newDepthStencilStateWithDescriptor:d];
    MTLRenderPassDescriptor *p = pass(t, YES, kMagenta);
    p.depthAttachment.texture = p.stencilAttachment.texture = z;
    p.depthAttachment.loadAction = p.stencilAttachment.loadAction = MTLLoadActionClear;
    p.depthAttachment.clearDepth = 1.0;
    p.depthAttachment.storeAction = p.stencilAttachment.storeAction = MTLStoreActionDontCare;
    id<MTLCommandBuffer> c = [queue commandBuffer];
    if (state && z) {
        id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:p];
        [e setRenderPipelineState:state];
        [e setDepthStencilState:writes];
        // Near on the left half (stencil 1), then far everywhere (stencil 2): the far one may only show on the right. Then white where the stencil says 1, on the upper half.
        const struct { float z; float colour[4]; uint32_t mark; MTLScissorRect at; } step[3] = {
            {0.25f, {0.2f, 0.0f, 0.0f, 1.0f}, 1, {0, 0, 366, 419}}, {0.75f, {0.0f, 0.4f, 0.0f, 1.0f}, 2, {0, 0, 733, 419}}, {0.5f, {0.6f, 0.6f, 0.6f, 1.0f}, 1, {0, 0, 733, 200}}};
        for (int i = 0; i < 3; i++) {
            if (i == 2) [e setDepthStencilState:tests];
            [e setStencilReferenceValue:step[i].mark];
            [e setScissorRect:step[i].at];
            [e setVertexBytes:&step[i].z length:4 atIndex:0];
            [e setFragmentBytes:step[i].colour length:16 atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
        [e endEncoding];
    }
    finish(c);
    check(name, t, 0, 0, ^(int x, int y, int *w) {
        w[0] = w[1] = w[2] = 0;
        if (x < 366 && y < 200) w[0] = w[1] = w[2] = 153;
        else if (x < 366) w[0] = 51;
        else w[1] = 102;
    });
}
// Fields of 32 x 32 pixels, one colour each: every level down to the sixth is exact.
static void levels(const char *name) {
    id<MTLTexture> t = texture(512, 256, MTLPixelFormatBGRA8Unorm, MTLStorageModePrivate, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget, 6, 1);
    id<MTLTexture> to = target(512, 256, MTLPixelFormatBGRA8Unorm);
    id<MTLBuffer> b = [dev newBufferWithLength:512 * 256 * 4 options:MTLResourceStorageModeShared];
    uint8_t *p = b.contents;
    for (int y = 0; y < 256; y++) for (int x = 0; x < 512; x++, p += 4) {
        int c[3];
        boxColour(x / 32 + (y / 32) * 16, c);
        p[0] = (uint8_t)c[2]; p[1] = (uint8_t)c[1]; p[2] = (uint8_t)c[0]; p[3] = 255;
    }
    id<MTLRenderPipelineState> state = simple(@"f_level", to.pixelFormat);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    if (t && b && state) {
        id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
        [e copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:2048 sourceBytesPerImage:2048 * 256 sourceSize:MTLSizeMake(512, 256, 1)
                toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
        [e generateMipmapsForTexture:t];
        [e endEncoding];
        id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:pass(to, YES, kMagenta)];
        [r setRenderPipelineState:state];
        [r setFragmentTexture:t atIndex:0];
        for (uint32_t i = 0; i < 6; i++) {                                                               // six bands, one for each level
            [r setScissorRect:(MTLScissorRect){0, i * 42, 512, i == 5 ? 46 : 42}];
            [r setFragmentBytes:&i length:4 atIndex:0];
            [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
        [r endEncoding];
    }
    finish(c);
    check(name, to, 0, 1, ^(int x, int y, int *w) { boxColour(x / 32 + (y / 32) * 16, w); });
}
static void twoTargets(const char *name) {
    id<MTLTexture> a = target(733, 419, MTLPixelFormatBGRA8Unorm), b = target(733, 419, MTLPixelFormatBGRA8Unorm);
    id<MTLRenderPipelineState> state = pipe_(@"v_full", @"f_two", a.pixelFormat, 1, 2, NO, MTLPixelFormatInvalid, nil);
    MTLRenderPassDescriptor *p = pass(a, YES, kMagenta);
    p.colorAttachments[1].texture = b;
    p.colorAttachments[1].loadAction = MTLLoadActionClear;
    p.colorAttachments[1].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> c = [queue commandBuffer];
    if (state) {
        id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:p];
        [e setRenderPipelineState:state];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
    }
    finish(c);
    check(name, b, 0, 1, ^(int x, int y, int *w) { int o[3]; patternWant(x, y, o); w[0] = o[1]; w[1] = o[2]; w[2] = o[0]; });
}
static void constants(const char *name) {
    id<MTLTexture> t = target(733, 419, MTLPixelFormatBGRA8Unorm);
    id<MTLRenderPipelineState> state = simple(@"f_table", t.pixelFormat);
    static float table[256][4];
    for (int i = 0; i < 256; i++) { int c[3]; boxColour(i, c); for (int k = 0; k < 3; k++) table[i][k] = (float)c[k] / 255.0f; table[i][3] = 1.0f; }
    id<MTLCommandBuffer> c = [queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:pass(t, YES, kMagenta)];
    if (state) {
        [e setRenderPipelineState:state];
        [e setFragmentBytes:table length:sizeof table atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    [e endEncoding];
    finish(c);
    check(name, t, 0, 1, ^(int x, int y, int *w) { boxColour((x / 4 + (y / 4) * 16) & 255, w); });
}
// Letters' masks: one 8-bit atlas, filled bit by bit by the CPU, and copied through.
static void atlas(const char *name) {
    id<MTLTexture> t = texture(512, 512, MTLPixelFormatR8Unorm, MTLStorageModeShared, MTLTextureUsageShaderRead, 1, 1), to = target(512, 512, MTLPixelFormatBGRA8Unorm);
    uint8_t glyph[16 * 16];
    for (int i = 0; i < 32 * 32; i++) {
        for (int k = 0; k < 256; k++) glyph[k] = (uint8_t)(i * 7 + k * 3);
        [t replaceRegion:MTLRegionMake2D((NSUInteger)(i % 32) * 16, (NSUInteger)(i / 32) * 16, 16, 16) mipmapLevel:0 withBytes:glyph bytesPerRow:16];
    }
    id<MTLCommandBuffer> c = [queue commandBuffer];
    whole(c, to, @"f_sample", t);
    finish(c);
    check(name, to, 0, 0, ^(int x, int y, int *w) { w[0] = ((x / 16 + (y / 16) * 32) * 7 + ((x % 16) + (y % 16) * 16) * 3) & 255; w[1] = w[2] = 0; });
}

// A surface as windows and the screen have: rows the CPU and other programs see.
static IOSurfaceRef surface(int w, int h) {
    const size_t row = ((size_t)w * 4 + 255) & ~(size_t)255;
    NSDictionary *about = @{(id)kIOSurfaceWidth: @(w), (id)kIOSurfaceHeight: @(h), (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfaceBytesPerRow: @(row),
                            (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA')};
    return IOSurfaceCreate((__bridge CFDictionaryRef)about);
}
static id<MTLTexture> onSurface(IOSurfaceRef s, MTLTextureUsage usage) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:IOSurfaceGetWidth(s) height:IOSurfaceGetHeight(s) mipmapped:NO];
    d.usage = usage;
    d.storageMode = MTLStorageModeShared;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d iosurface:s plane:0];
    if (!t) trouble = @"no texture on the surface";
    return t;
}
static void surfaceDrawn(int w, int h, int rounds, const char *name) {
    IOSurfaceRef s = surface(w, h);
    if (!s) { broken++; say(name, @"could not run: no surface"); return; }
    IOSurfaceLock(s, 0, NULL);
    memset(IOSurfaceGetBaseAddress(s), 0x55, IOSurfaceGetAllocSize(s));                                   // lines of it in the CPU's caches
    IOSurfaceUnlock(s, 0, NULL);
    id<MTLTexture> t = onSurface(s, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    for (int i = 0; i < rounds && t; i++) {
        id<MTLCommandBuffer> c = [queue commandBuffer];
        if (i + 1 < rounds) [[c renderCommandEncoderWithDescriptor:pass(t, YES, MTLClearColorMake(0.1 * i, 0.0, 0.0, 1.0))] endEncoding];
        else whole(c, t, @"f_pattern", nil);
        finish(c);
        IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);                                                   // and read by it each time
        volatile uint8_t sum = 0;
        for (size_t k = 0; k < IOSurfaceGetAllocSize(s); k += 64) sum ^= ((const uint8_t *)IOSurfaceGetBaseAddress(s))[k];
        (void)sum;
        IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
    }
    if (trouble) { broken++; say(name, [@"could not run: " stringByAppendingString:trouble]); CFRelease(s); return; }
    IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
    judge(name, IOSurfaceGetBaseAddress(s), IOSurfaceGetBytesPerRow(s), w, h, MTLPixelFormatBGRA8Unorm, 1, kPattern);
    IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
    CFRelease(s);
}
static void surfaceRead(const char *n) { surfaceDrawn(733, 419, 4, n); }
static void surfaceScreen(const char *n) { surfaceDrawn(2196, 1464, 4, n); }
// Drawn by the CPU, shown by the GPU, four times with another picture: the GPU has to see the newest.
static void surfaceWritten(const char *name) {
    IOSurfaceRef s = surface(733, 419);
    id<MTLTexture> t = s ? onSurface(s, MTLTextureUsageShaderRead) : nil, to = target(733, 419, MTLPixelFormatBGRA8Unorm);
    for (int i = 0; i < 4 && t; i++) {
        IOSurfaceLock(s, 0, NULL);
        if (i < 3) memset(IOSurfaceGetBaseAddress(s), 40 * i + 30, IOSurfaceGetAllocSize(s));
        else fillPattern(IOSurfaceGetBaseAddress(s), IOSurfaceGetBytesPerRow(s), 733, 419);
        IOSurfaceUnlock(s, 0, NULL);
        id<MTLCommandBuffer> c = [queue commandBuffer];
        whole(c, to, @"f_sample", t);
        finish(c);
    }
    if (!s) trouble = @"no surface";
    check(name, to, 0, 0, kPattern);
    if (s) CFRelease(s);
}

static const struct { const char *name; Check run; } kChecks[] = {
    {"blit-only", blitOnly}, {"cpu-upload", replaced}, {"clear-8", clear8}, {"clear-10", clear10}, {"clear-16f", clear16},
    {"draw-8", draw8}, {"draw-10", draw10}, {"draw-16f", draw16}, {"draw-tiny", drawTiny}, {"draw-screen", drawScreen},
    {"texture-read", reads}, {"texture-nearest", samples}, {"texture-private", samplesPrivate}, {"texture-linear", samplesLinear},
    {"chain-one-buffer", chainOne}, {"chain-many-buffers", chainMany}, {"chain-screen", chainScreen},
    {"compute-texture", computes}, {"compute-and-draw", mixed}, {"compute-buffer", bufferWrites},
    {"instances", instances}, {"many-draws", manyDraws}, {"indexed", indexed}, {"parts", parts}, {"blend", blends},
    {"fetch", fetch}, {"fetch-screen", fetchScreen}, {"fetch-which", fetchWhich}, {"fetch-which-screen", fetchWhichScreen}, {"resolve-4x", resolves}, {"depth-stencil", depthAndStencil}, {"mip-levels", levels},
    {"two-targets", twoTargets}, {"constants-4k", constants}, {"letter-atlas", atlas},
    {"surface-drawn", surfaceRead}, {"surface-screen", surfaceScreen}, {"surface-cpu", surfaceWritten},
};

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        dev = MTLCreateSystemDefaultDevice();
        if (!dev) { printf("no Metal device\n"); return 3; }
        queue = [dev newCommandQueue];
        pipes = [NSMutableDictionary new];
        NSError *error = nil;
        lib = [dev newLibraryWithSource:kShaders options:nil error:&error];
        if (!lib) { printf("%s: the shaders did not compile: %s\n", dev.name.UTF8String, error.localizedDescription.UTF8String); return 3; }
        int names = 0, times = 1;                      // -q: only what is wrong; -n 6: all of it six times
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "-q")) quiet = 1;
            else if (!strcmp(argv[i], "-n") && i + 1 < argc) times = MAX(1, MIN(50, atoi(argv[++i])));
            else names++;
        }
        const CFAbsoluteTime began = CFAbsoluteTimeGetCurrent();
        for (int turn = 0; turn < times; turn++) for (size_t i = 0; i < sizeof kChecks / sizeof kChecks[0]; i++) {
            bool asked = names == 0;
            for (int k = 1; k < argc; k++) asked |= !strcmp(argv[k], kChecks[i].name);
            if (!asked) continue;
            trouble = nil;
            @autoreleasepool {
                @try { kChecks[i].run(kChecks[i].name); }
                @catch (NSException *e) { broken++; say(kChecks[i].name, [@"could not run: " stringByAppendingString:e.reason ?: e.name]); }
            }
        }
        printf("%s: %d right, %d WRONG, %d could not run, %.1f s\n", dev.name.UTF8String, passed, failed, broken, CFAbsoluteTimeGetCurrent() - began);
        return failed || broken ? 1 : 0;
    }
}
