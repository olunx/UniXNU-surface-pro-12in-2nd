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
    const uint32_t sizes[][2] = {{2196, 1464}, {4392, 2928}, {2928, 1952}, {3360, 2240}, {2560, 1706}, {2880, 1920}, {1464, 976}, {1098, 732}};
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
    // A panel that looks like another size: what macOS is told, and its rectangles on the real panel.
    uint32_t tw = 0, th = 0, to[4];
    using surfaceScale::looks; using surfaceScale::onPanel; using surfaceScale::pictureOn;
    assert(looks(W, H, 1280, &tw, &th) && tw == 2560 && th == 1706);
    assert(looks(W, H, 1440, &tw, &th) && tw == 2880 && th == 1920 && looks(W, H, 2046, &tw, &th) && tw == 4092 && th == 2728);
    assert(looks(W, H, 1100, &tw, &th) && tw == 2200 && th == 1466);
    assert(surfaceScale::looksUsual(W, H) == 1464 && !surfaceScale::looksUsual(2944, 1840) && !surfaceScale::looksUsual(W, 1465));
    assert(looks(W, H, 1152, &tw, &th) && tw == 2304 && th == 1536 && looks(W, H, 1600, &tw, &th) && tw == 3200 && th == 2134);
    assert(looks(W, H, 1464, &tw, &th) && tw == 2928 && th == 1952 && looks(W, H, 1756, &tw, &th) && tw == 3512 && th == 2342 && looks(W, H, 1254, &tw, &th) && tw == 2508 && th == 1672);   // Windows at 150, 125, 175 percent
    {   // What macOS may choose between: the one from the start first, no size twice, only on this panel.
        uint32_t list[6][2] = {};
        assert(surfaceScale::sizes(W, H, 2928, 1952, list, 6) == 4 && list[0][0] == 2928 && list[0][1] == 1952 && list[1][0] == W && list[1][1] == H && list[2][0] == 2508 &&
               list[2][1] == 1672 && list[3][0] == 2560 && list[3][1] == 1706);                   // nothing above the size of the start
        assert(surfaceScale::mostUsual(W, H) == 1756 && surfaceScale::mostUsual(2944, 1840) == 0);
        { uint32_t w = 0, h = 0; assert(surfaceScale::looks(W, H, surfaceScale::mostUsual(W, H), &w, &h) && w == 3512 && h == 2342); }
        assert(surfaceScale::sizes(W, H, 3512, 2342, list, 6) == 5 && list[0][0] == 3512 && list[0][1] == 2342 && list[1][0] == W && list[4][0] == 2928 && list[4][1] == 1952);   // surface-most=1756
        assert(surfaceScale::sizes(W, H, W, H, list, 6) == 4 && list[0][0] == W && list[1][0] == 2508 && list[2][0] == 2560 && list[3][0] == 2928);
        assert(surfaceScale::sizes(W, H, 2560, 1706, list, 2) == 2 && surfaceScale::sizes(2944, 1840, 2944, 1840, list, 6) == 1 && list[0][0] == 2944);
    }
    tw = th = 7;
    assert(!looks(W, H, 1098, &tw, &th) && !looks(W, H, 0, &tw, &th) && !looks(W, H, 1281, &tw, &th) && !looks(W, H, 2198, &tw, &th) &&
           !looks(0, H, 1280, &tw, &th) && !looks(W, 0, 1280, &tw, &th) && !looks(16000, 9000, 8200, &tw, &th) && !looks(W, H, 2196, &tw, &th) &&
           !looks(W, H, 2048, &tw, &th) && tw == 7 && th == 7);
    const uint32_t told[4] = {0, 0, 2560, 1706}, half[4] = {1280, 853, 1280, 853}, over[4] = {0, 0, 2561, 1706}, off[4] = {2560, 0, 1, 1},
                   low[4] = {0, 0, 1280, 853}, one[4] = {2559, 1705, 1, 1};
    assert(onPanel(told, 2560, 1706, W, H, to) && to[0] == 0 && to[1] == 0 && to[2] == W && to[3] == H);
    assert(onPanel(half, 2560, 1706, W, H, to) && to[0] == 1098 && to[1] == 732 && to[2] == 1098 && to[3] == 732);
    assert(onPanel(one, 2560, 1706, W, H, to) && to[0] + to[2] == W && to[1] + to[3] == H && to[2] && to[3]);
    assert(!onPanel(over, 2560, 1706, W, H, to) && !onPanel(off, 2560, 1706, W, H, to) && !onPanel(none, 2560, 1706, W, H, to) && !onPanel(told, 0, 0, W, H, to));
    for (uint32_t x = 0; x < 2560; x += 37) for (uint32_t w = 1; x + w <= 2560; w += 211) {     // always inside the panel, never empty
        const uint32_t r[4] = {x, 0, w, 1706};
        assert(onPanel(r, 2560, 1706, W, H, to) && to[2] && to[0] + to[2] <= W && to[3] == H);
    }
    assert(pictureOn(told, told, W, H, 2560, 1706, 2560, 1706, &f) && is(2560, 1706, 0, W) && f.toHeight == H && !f.whole(W, H));
    assert(pictureOn(low, told, W, H, 2560, 1706, 1280, 853, &f) && is(1280, 853, 0, W) && pictureOn(told, low, W, H, 2560, 1706, 1280, 853, &f) && is(1280, 853, 0, W));
    assert(pictureOn(told, half, W, H, 2560, 1706, 2560, 1706, &f) && f.x == 1098 && f.y == 732 && f.toWidth == 1098 && f.toHeight == 732);
    assert(!pictureOn(told, told, W, H, 2560, 1706, 2196, 1464, &f) && !pictureOn(over, over, W, H, 2560, 1706, 4000, 4000, &f) &&
           !pictureOn(full, none, W, H, 2560, 1706, 4000, 4000, &f));
    assert(pictureOn(full, full, W, H, W, H, W, H, &f) && f.whole(W, H) && pictureOn(full, full, W, H, 0, 0, W, H, &f) && f.whole(W, H) &&
           pictureOn(more, full, W, H, W, H, 2944, 1952, &f) && is(2928, 1952, 0, W));
    {
        // Boots 53, 56 and 58: the first size was named again as the display came back on, 6.5 s after the swap without a surface.
        using surfaceScale::namedInTheDark;
        assert(namedInTheDark(0, 1, true, 6500000000ull) && namedInTheDark(0, 4, true, 913000000000ull) && namedInTheDark(2, 1, true, 1000000001ull));
        assert(!namedInTheDark(0, 1, false, 0) && !namedInTheDark(1, 0, false, 6500000000ull));   // pictures are shown: a choice made at the screen
        assert(!namedInTheDark(0, 1, true, 30000000) && !namedInTheDark(0, 1, true, 1000000000ull)); // a blank moment while macOS changes the size itself
        assert(!namedInTheDark(1, 1, true, 6500000000ull));                                       // the size in use: nothing to refuse
        assert(namedInTheDark(0, 1, false, 0, true) && namedInTheDark(0, 1, true, 30000000, true)); // just back from a sleep: whatever the swaps say
        assert(!namedInTheDark(1, 1, false, 0, true) && !namedInTheDark(0, 1, false, 0, false));
    }
    {
        // An upright picture turned onto the lying panel (switch turn), against a floating-point reference, both ways and both formats.
        using surfaceScale::turned; using surfaceScale::turnedPoint; using surfaceScale::upright; using surfaceScale::pictureOn;
        const uint32_t sizesUp[][2] = {{1560, 2340}, {1464, 2196}, {780, 1170}};
        for (auto &u : sizesUp) for (unsigned way = 0; way < 2; ++way) for (int ten = 0; ten < 2; ++ten) {
            const uint32_t w = u[0], h = u[1], stride = w + 16, out = W + 12;
            std::vector<uint32_t> src(size_t(stride) * h), dst(size_t(out) * H + 8, 0xdeadbeef);
            for (auto &p : src) p = uint32_t(rand()) << 1 ^ uint32_t(rand());
            auto one = [&](const uint8_t *from) { const uint32_t p = *reinterpret_cast<const uint32_t *>(from); return ten ? surfaceScale::fromTen(p) : p; };
            auto channel = [&](uint32_t x, uint32_t y, int c) { const uint32_t p = src[size_t(stride) * y + x]; return double(ten ? (p >> (10 * c + 2)) & 255 : (p >> (8 * c)) & 255); };
            const auto began = std::chrono::steady_clock::now();
            assert(turned(*lines, dst.data(), (size_t(out) * H) * 4, out * 4, W, H, src.data(), src.size() * 4, stride * 4, w, h, 4, way, one));
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
            if (w == 1560 && !ten) printf("turned %ux%u way %u: %.1f ms on this machine\n", w, h, way, ms);
            double worst = 0;
            for (uint32_t y = 0; y < H; y += 7) for (uint32_t x = 0; x < W; x += 5) {
                // The panel's pixel centre, as a place in the picture: along the panel's width the picture's height, and the other way round.
                const double along = ((way ? W - 1 - x : x) + 0.5) * h / W - 0.5, across = ((way ? y : H - 1 - y) + 0.5) * w / H - 0.5;
                const double sy = std::min(std::max(along, 0.0), double(h - 1)), sx = std::min(std::max(across, 0.0), double(w - 1));
                const uint32_t y0 = uint32_t(sy), x0 = uint32_t(sx), y1 = std::min(y0 + 1, h - 1), x1 = std::min(x0 + 1, w - 1);
                const double fy = sy - y0, fx = sx - x0;
                for (int c = 0; c < 3; ++c) {
                    const double want = (channel(x0, y0, c) * (1 - fx) + channel(x1, y0, c) * fx) * (1 - fy) + (channel(x0, y1, c) * (1 - fx) + channel(x1, y1, c) * fx) * fy;
                    worst = std::max(worst, std::fabs(want - double((dst[size_t(out) * y + x] >> (8 * c)) & 255)));
                }
                assert(dst[size_t(out) * y + x] >> 24 == 0xff);
            }
            assert(worst < 4.0);
            for (uint32_t y = 0; y < H; ++y) for (uint32_t x = W; x < out; ++x) assert(dst[size_t(out) * y + x] == 0xdeadbeef);   // nothing beside the panel
            assert(dst[size_t(out) * H] == 0xdeadbeef);
            // Too little room on either side is refused.
            assert(!turned(*lines, dst.data(), (size_t(out) * H) * 4 - out * 4, out * 4, W, H, src.data(), src.size() * 4, stride * 4, w, h, 4, way, one));
            assert(!turned(*lines, dst.data(), (size_t(out) * H) * 4, out * 4, W, H, src.data(), src.size() * 4 - stride * 4, stride * 4, w, h, 4, way, one));
        }
        {
            // Which way: a picture with one bright corner at its top left. Way 0 has the picture's top at the panel's left edge and
            // its left at the panel's bottom; way 1 the other way round. A touch at that place of the panel lands on that corner.
            const uint32_t w = 1560, h = 2340;
            std::vector<uint32_t> src(size_t(w) * h, 0xff000000u), dst(size_t(W) * H);
            for (uint32_t y = 0; y < 100; ++y) for (uint32_t x = 0; x < 100; ++x) src[size_t(w) * y + x] = 0xffffffffu;
            auto one = [](const uint8_t *from) { return *reinterpret_cast<const uint32_t *>(from); };
            for (unsigned way = 0; way < 2; ++way) {
                assert(turned(*lines, dst.data(), dst.size() * 4, W * 4, W, H, src.data(), src.size() * 4, w * 4, w, h, 4, way, one));
                const uint32_t cx = way ? W - 20 : 20, cy = way ? 20 : H - 20;
                assert(dst[size_t(W) * cy + cx] == 0xffffffffu && dst[size_t(W) * (H - 1 - cy) + cx] == 0xff000000u && dst[size_t(W) * cy + (W - 1 - cx)] == 0xff000000u);
                uint32_t tx = uint32_t(uint64_t(cx) * 65535 / (W - 1)), ty = uint32_t(uint64_t(cy) * 65535 / (H - 1));
                turnedPoint(way, 65535, &tx, &ty);
                assert(tx < 65535 * 100 / w && ty < 65535 * 100 / h);                 // within the bright corner of the upright picture
                uint32_t far = 70000, edge = 0; turnedPoint(way, 65535, &far, &edge); assert(far <= 65535 && edge <= 65535);
            }
        }
        // The upright size is offered only when asked for and only below the start's size; it is the last, so the others keep their place.
        uint32_t list[7][2];
        assert(surfaceScale::sizes(W, H, 3512, 2342, list, 6, true) == 6 && list[5][0] == 1560 && list[5][1] == 2340 && list[4][0] == 2928);
        assert(surfaceScale::sizes(W, H, 3512, 2342, list, 6) == 5 && surfaceScale::sizes(W, H, 2928, 1952, list, 6, true) == 4 && surfaceScale::sizes(2944, 1840, 2944, 1840, list, 6, true) == 1);
        assert(upright(1560, 2340, W, H) && !upright(2928, 1952, W, H) && !upright(0, 0, W, H) && !upright(1560, 2340, 1464, 2196));
        // A swap at the upright size: the whole picture from the surface's corner, in either order of the two rectangles; a part is refused.
        surfaceScale::Fit fit = {};
        const uint32_t whole[4] = {0, 0, 1560, 2340}, part[4] = {0, 0, 1560, 1170}, moved[4] = {10, 0, 1550, 2340};
        assert(pictureOn(whole, whole, W, H, 1560, 2340, 3512, 2342, &fit) && fit.width == 1560 && fit.height == 2340 && !fit.x && !fit.y && fit.toWidth == W && fit.toHeight == H && !fit.whole(W, H));
        assert(!pictureOn(moved, part, W, H, 1560, 2340, 3512, 2342, &fit) && !pictureOn(moved, whole, W, H, 1560, 2340, 3512, 2342, &fit) && !pictureOn(whole, whole, W, H, 1560, 2340, 1500, 2342, &fit));
    }
    puts("PASS: scaled frames; a size named in the dark or just after a sleep; an upright picture turned onto the panel, both ways");
}
