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
        assert(surfaceScale::rows(dst.data(), (size_t(out) * H) * 4, out * 4, W, H, src.data(), src.size() * 4, stride * 4, w, h, 4, convert));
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
        assert(!surfaceScale::rows(dst.data(), 100, out * 4, W, H, src.data(), src.size() * 4, stride * 4, w, h, 4, convert));
        assert(!surfaceScale::rows(dst.data(), dst.size() * 4, out * 4, W, H, src.data(), src.size() * 4 - stride * 4, stride * 4, w, h, 4, convert));
    }
    const uint32_t full[4] = {0, 0, W, H}, more[4] = {0, 0, 2928, 1952}, moved[4] = {4, 0, 2928, 1952}, huge[4] = {0, 0, 5000, 3333}, none[4] = {};
    uint32_t w, h;
    assert(surfaceScale::picture(more, full, W, H, &w, &h) && w == 2928 && h == 1952 && surfaceScale::picture(full, more, W, H, &w, &h) && w == 2928);
    assert(surfaceScale::picture(full, full, W, H, &w, &h) && w == W && h == H);
    assert(!surfaceScale::picture(moved, full, W, H, &w, &h) && !surfaceScale::picture(huge, full, W, H, &w, &h) &&
           !surfaceScale::picture(more, more, W, H, &w, &h) && !surfaceScale::picture(none, full, W, H, &w, &h));
    puts("PASS: scaled frames");
}
