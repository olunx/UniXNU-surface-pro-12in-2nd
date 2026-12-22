// SPDX-License-Identifier: MIT
// SurfaceScale.h against a floating-point bilinear reference, at the sizes macOS offers on this panel, plus bounds and speed.
#include "SurfaceScale.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
int main() {
    const uint32_t W = 2196, H = 1464;
    std::vector<surfaceScale::Lines> held(1); surfaceScale::Lines *lines = held.data();
    const uint32_t sizes[][2] = {{2196, 1464}, {4392, 2928}, {2928, 1952}, {3360, 2240}, {2560, 1706}, {1464, 976}, {1098, 732}};
    for (auto &s : sizes) for (int ten = 0; ten < 2; ++ten) {
        const uint32_t w = s[0], h = s[1], stride = w + 16, out = W + 12;
        std::vector<uint32_t> src(size_t(stride) * h), dst(size_t(out) * H + 8, 0xdeadbeef);
        for (auto &p : src) p = uint32_t(rand()) << 1 ^ uint32_t(rand());
        auto channel = [&](uint32_t x, uint32_t y, int c) {
            const uint32_t p = src[size_t(stride) * y + x];
            return double(ten ? (p >> (10 * c + 2)) & 255 : (p >> (8 * c)) & 255); };
        auto convert = [&](const uint8_t *from, uint32_t *to, uint32_t n) {
            auto in = reinterpret_cast<const uint32_t *>(from);
            for (uint32_t x = 0; x < n; ++x) to[x] = ten ? surfaceScale::fromTen(in[x]) : in[x];
            return true; };
        auto t = std::chrono::steady_clock::now();
        assert(surfaceScale::rows(*lines, dst.data(), (size_t(out) * H) * 4, out * 4, W, H, src.data(), src.size() * 4, stride * 4, w, h, 4, convert));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
        double worst = 0;
        for (uint32_t y = 0; y < H; y += 7) for (uint32_t x = 0; x < W; x += 5) {
            const double fx = std::clamp((x + .5) * w / W - .5, 0., w - 1.), fy = std::clamp((y + .5) * h / H - .5, 0., h - 1.);
            const uint32_t x0 = uint32_t(fx), y0 = uint32_t(fy), x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
            for (int c = 0; c < 3; ++c) {
                const double a = fx - x0, b = fy - y0;
                const double want = (channel(x0, y0, c) * (1 - a) + channel(x1, y0, c) * a) * (1 - b) + (channel(x0, y1, c) * (1 - a) + channel(x1, y1, c) * a) * b;
                worst = std::max(worst, std::fabs(want - ((dst[size_t(out) * y + x] >> (8 * c)) & 255)));
            }
            assert(dst[size_t(out) * y + x] >> 24 == 255);
        }
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = W; x < out; ++x) assert(dst[size_t(out) * y + x] == 0xdeadbeef);
        printf("%ux%u %s: worst %.1f of 255, %.1f ms\n", w, h, ten ? "10-bit" : "8-bit", worst, ms);
        assert(worst < 4.);
        assert(!surfaceScale::rows(*lines, dst.data(), 100, out * 4, W, H, src.data(), src.size() * 4, stride * 4, w, h, 4, convert));
        assert(!surfaceScale::rows(*lines, dst.data(), dst.size() * 4, out * 4, W, H, src.data(), src.size() * 4 - stride * 4, stride * 4, w, h, 4, convert));
    }
    const uint32_t full[4] = {0, 0, W, H}, more[4] = {0, 0, 2928, 1952}, moved[4] = {4, 0, 2928, 1952}, small[4] = {0, 0, 1098, 732};
    const uint32_t boxed[4] = {100, 0, 1996, H}, outside[4] = {300, 0, 1996, H}, none[4] = {}, huge[4] = {0, 0, 9000, 6000};
    surfaceScale::Fit f;
    auto is = [&](uint32_t w, uint32_t h, uint32_t x, uint32_t tw) { return f.width == w && f.height == h && f.x == x && f.toWidth == tw && !f.y; };
    using surfaceScale::picture;
    assert(picture(more, full, W, H, 2944, 1952, &f) && is(2928, 1952, 0, W) && !f.whole(W, H));
    assert(picture(full, more, W, H, 2944, 1952, &f) && is(2928, 1952, 0, W));
    assert(picture(full, full, W, H, W, H, &f) && f.whole(W, H));
    assert(picture(small, full, W, H, 1098, 732, &f) && is(1098, 732, 0, W) && picture(full, small, W, H, 1098, 732, &f) && is(1098, 732, 0, W));
    assert(picture(more, boxed, W, H, 2928, 1952, &f) && is(2928, 1952, 100, 1996) && f.toHeight == H);
    assert(!picture(more, full, W, H, 2196, 1464, &f) && !picture(moved, full, W, H, 2944, 1952, &f) && !picture(more, outside, W, H, 2944, 1952, &f) &&
           !picture(none, full, W, H, 2944, 1952, &f) && !picture(huge, full, W, H, 9000, 6000, &f) && !picture(none, none, W, H, 9, 9, &f));
    puts("PASS: scaled frames");
}
