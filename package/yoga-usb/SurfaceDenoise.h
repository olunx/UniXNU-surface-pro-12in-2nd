// SPDX-License-Identifier: BSD-2-Clause-Patent
// Surface Pro 12-inch 2nd Edition: the hiss of the two microphones, taken out of the voice too (round 88).
//
// Round 87's gate (SurfaceSound.h Quiet) lowers everything above 3 kHz while nothing is louder than the hiss, and lets everything through
// while something is. The owner's recording of build 35cfc12 shows what that sounds like: silence is clean, and the hiss comes and goes with every
// word, which is heard more than a steady one. So the hiss has to go where the voice is not, at the same moment: per frequency.
//
// The usual way: 512 samples at a time (10.7 ms), every 128, under Hann's window; for each of the 257 frequencies the steady noise is the
// least its smoothed power has been in the last two seconds (R. Martin's minimum statistics, simplified), how much of what is there now
// is voice is estimated from the last moment's result and the present power (Ephraim and Malah's "decision directed" estimate, 1984), and the
// frequency is turned down by Wiener's rule, never by more than 30 dB. Round 88 stopped at 18 dB and took the noise at its mean: the owner
// heard a little noise left (build 1a1971e), single frequencies that rise above the mean for a moment. Now the noise is taken at three
// quarters above its mean, so that they stay down: made-up hiss alone comes out 29 dB lower instead of 17. What was learnt of the noise
// is kept from one recording to the next. Whole numbers only: the kernel has no floating point. What comes out is 512 samples late.
#pragma once
#include <stdint.h>

namespace surfaceSound {
struct Denoise {
    static constexpr uint32_t kSize = 512, kHop = 128, kBins = kSize / 2 + 1, kWindows = 8, kWindow = 94;     // a window: a quarter of a second
    static constexpr int32_t kFull = 1 << 15, kLeast = 1024;                                                 // the gain; a 32nd is 30 dB
    static constexpr uint64_t kMost = 1ull << 35;                                                            // no hiss is louder: a held note is none
    struct Pair { int64_t re, im; };
    Pair turn[kSize / 2];                                   // cosine and sine, 28 bits below the point
    int32_t shape[kSize];                                   // Hann's window, 15 bits
    int16_t in[kSize];
    int64_t out[kSize];
    Pair work[kSize];
    uint64_t smooth[kBins], least[kWindows][kBins], noise[kBins], clean[kBins];                              // powers; clean: gain^2 of the last moment times its power
    int32_t gain[kBins];
    uint32_t at, frames, window;
    bool ready, learnt;

    // Once: the tables, by turning a pointer by a 512th of a circle again and again, with 60 bits below the point.
    void prepare()
    {
        constexpr __int128 kC = 1152834691737939372ll, kS = 14148120384212745ll;     // cos and sin of 2 pi / 512 times 2^60
        __int128 c = static_cast<__int128>(1) << 60, s = 0;
        for (uint32_t i = 0; i < kSize; ++i) {
            if (i < kSize / 2) turn[i] = {static_cast<int64_t>(c >> 32), static_cast<int64_t>(s >> 32)};
            shape[i] = static_cast<int32_t>(((static_cast<__int128>(1) << 60) - c) >> 46);
            const __int128 next = (c * kC - s * kS) >> 60;
            s = (s * kC + c * kS) >> 60;
            c = next;
        }
        learnt = false;
        ready = true;
        reset();
    }
    // A new recording: nothing is left of the sound, the noise stays known.
    void reset()
    {
        for (int16_t &v : in) v = 0;
        for (int64_t &v : out) v = 0;
        for (uint32_t k = 0; k < kBins; ++k) {
            smooth[k] = clean[k] = 0;
            gain[k] = kLeast;
            for (uint32_t w = 0; w < kWindows; ++w) least[w][k] = learnt ? noise[k] : ~0ull;
        }
        at = frames = window = 0;
    }
    int32_t take(int32_t sample)
    {
        in[(frames * kHop + at) % kSize] = static_cast<int16_t>(sample);
        const int64_t v = (out[at] * 2 / 3 + (1 << 16)) >> 17;  // 9 bits of the transform's length, 8 below the point; the windows add up to 1.5
        if (++at == kHop) { at = 0; ++frames; frame(); }
        return static_cast<int32_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }

private:
    void transform()
    {
        for (uint32_t i = 1, j = 0; i < kSize; ++i) {
            uint32_t bit = kSize >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) { const Pair t = work[i]; work[i] = work[j]; work[j] = t; }
        }
        for (uint32_t length = 2; length <= kSize; length *= 2)
            for (uint32_t from = 0; from < kSize; from += length)
                for (uint32_t i = 0; i < length / 2; ++i) {
                    const Pair w = turn[i * (kSize / length)], b = work[from + i + length / 2], a = work[from + i];
                    const Pair t = {(b.re * w.re + b.im * w.im) >> 28, (b.im * w.re - b.re * w.im) >> 28};
                    work[from + i] = {a.re + t.re, a.im + t.im};
                    work[from + i + length / 2] = {a.re - t.re, a.im - t.im};
                }
    }
    void frame()
    {
        const uint32_t first = (frames * kHop) % kSize;     // the oldest sample
        for (uint32_t i = 0; i < kSize; ++i) work[i] = {(static_cast<int64_t>(in[(first + i) % kSize]) * shape[i]) >> 7, 0};      // 8 bits below the point
        transform();
        const bool full = frames >= kSize / kHop;           // the window holds nothing but sound
        for (uint32_t k = 0; k < kBins; ++k) {
            const int64_t re = work[k].re >> 6, im = work[k].im >> 6;
            const uint64_t power = static_cast<uint64_t>(re * re + im * im) + 1;
            if (full) {
                smooth[k] = smooth[k] ? (smooth[k] * 7 + power) / 8 : power;
                if (frames >= 24 && smooth[k] < least[window][k]) least[window][k] = smooth[k];
                uint64_t low = ~0ull;
                for (uint32_t w = 0; w < kWindows; ++w) if (least[w][k] < low) low = least[w][k];
                if (low == ~0ull) low = smooth[k] / 2;      // the very first moments
                low += low;                                 // the least of a noise is about half its mean at this smoothing
                noise[k] = (low > kMost ? kMost : low) / 2;
                const uint64_t mean = noise[k] * 7 / 2 + 1;                                                   // the mean, and what a noise is above it now and then
                const uint64_t above = power > mean ? power - mean : 0;
                const uint64_t voice = clean[k] - clean[k] / 48 + above / 48;                                // 0.98 of the last moment
                // voice / (voice + mean), 15 bits; both under 2^57
                const uint64_t whole = (voice + mean) >> 15;
                uint64_t g = whole ? voice / whole : (voice << 15) / (voice + mean);
                if (g > kFull) g = kFull;
                if (g < kLeast) g = kLeast;
                gain[k] = static_cast<int32_t>(g);
                clean[k] = ((power >> 15) * ((g * g) >> 15)) + (((power & 32767) * ((g * g) >> 15)) >> 15);
            }
        }
        if (full && frames >= 24) learnt = true;
        if (full && frames % kWindow == 0) {
            window = (window + 1) % kWindows;
            for (uint32_t k = 0; k < kBins; ++k) least[window][k] = ~0ull;
        }
        for (uint32_t k = 0; k < kBins; ++k) {              // each with its neighbours, and the mirrored half with it
            const int64_t g = (static_cast<int64_t>(gain[k ? k - 1 : 1]) + 2 * gain[k] + gain[k < kBins - 1 ? k + 1 : k - 1]) / 4;
            Pair &p = work[k];
            p = {(p.re * g) >> 15, (p.im * g) >> 15};
            if (k && k < kSize / 2) work[kSize - k] = {p.re, -p.im};
        }
        for (Pair &p : work) p.im = -p.im;                  // back: the same transform of the conjugate
        transform();
        for (uint32_t i = 0; i < kSize; ++i) out[i] = (i + kHop < kSize ? out[i + kHop] : 0) + ((work[i].re * shape[i]) >> 15);
    }
};
}  // namespace surfaceSound
