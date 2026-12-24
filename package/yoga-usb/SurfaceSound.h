// SPDX-License-Identifier: BSD-2-Clause-Patent
// The sound device for macOS, the part without hardware: where "now" is on the device's timeline, which periods to hand to the
// audio processor, and taking a period out of the ring the audio server's plug-in writes into. Used by SurfaceAudio.cpp, checked by
// tests/surface-sound.cpp.
//
// The plug-in is UniXNU-sheng's (hal/ShengAudioPlugIn.c), unchanged, and so is the shared layout (ShengAudioAbi.h): sample time t
// lives at frame t % ring; sample time 0 plays at host time `anchor`, and one frame lasts ticksPerFrameQ32 / 2^32 host ticks, by
// the host's clock for the whole boot. The plug-in writes each frame at least `lead` frames before its time; this side takes a
// period out of the ring as its time begins (kAhead periods before it ends), clears it there and hands it to the audio processor,
// which holds kDepth periods of silence from the start, so the frame leaves the speaker about that long after its time.
// Until round 82 a period was taken kDepth periods ahead. On the device (boot 59 of 2026-12-23) the audio server wrote only 1717 to
// 1952 frames ahead, not the 14400 asked for: it had read the device's lead before the service was there for the plug-in to
// connect to, when the plug-in answers three periods. A period's last frame was then written 33 frames before the period was taken,
// and 1076 frames came too late in 18 seconds of sound. Taken at its time, a period leaves the writer 30 ms of room.
//
// The audio processor plays by its own clock, the timeline runs by the host's. When the processor is the slower one its buffers
// are all in use when a period is due, this side falls behind and, once it is further behind than the buffers can hold, leaves
// periods out (counted); when it is the faster one it runs dry for a moment. UniXNU-sheng's own engine steers more finely; this is
// the first version, to be heard before it is refined.
#pragma once
#include <stdint.h>
#include <string.h>

namespace surfaceSound {
constexpr uint32_t kRate = 48000, kPeriod = 480 /* 10 ms */, kSlots = 8, kSlotBytes = 4096, kDepth = 4, kAhead = 1, kChannels = 2;
constexpr uint32_t kPeriodBytes = kPeriod * kChannels * 2;

// Host ticks per frame as 32.32, from the kernel's time base (nanoseconds per tick = numer / denom). 128 bits: with a 19.2 MHz
// timer the product does not fit 64 (UniXNU-sheng's finding).
inline uint64_t ticksPerFrameQ32(uint32_t numer, uint32_t denom)
{
    return numer ? static_cast<uint64_t>((static_cast<__uint128_t>(1000000000ull) * denom << 32) / (static_cast<uint64_t>(kRate) * numer)) : 0;
}
// The sample time that plays at host time `now`.
inline uint64_t framesAt(uint64_t now, uint64_t anchor, uint64_t ticksPerFrame)
{
    return now > anchor && ticksPerFrame ? static_cast<uint64_t>((static_cast<__uint128_t>(now - anchor) << 32) / ticksPerFrame) : 0;
}
// The first period to hand over when playing starts at sample time `play`: the next one that begins, on a period's boundary.
inline uint64_t firstPeriod(uint64_t play) { return (play + kAhead * kPeriod + kPeriod - 1) / kPeriod * kPeriod; }

struct Plan {
    uint64_t from;                                          // the sample time of the first period to hand over
    uint32_t count;                                         // how many, one after the other
    uint32_t skipped;                                       // periods before `from` that are left out: their time has passed
};
// What to hand over now. `sent` is the sample time after the last period handed over, `play` the sample time that plays now,
// `room` the buffers not in use.
inline Plan plan(uint64_t sent, uint64_t play, uint32_t room)
{
    Plan p = {sent, 0, 0};
    const uint64_t due = (play + kAhead * kPeriod) / kPeriod * kPeriod;     // every period that begins before this is due
    if (due <= sent) return p;
    uint64_t behind = (due - sent) / kPeriod;
    if (behind > kSlots) {                                  // further than the buffers hold: only what can still be in time
        p.skipped = static_cast<uint32_t>(behind - 1);
        p.from = due - kPeriod;
        behind = 1;
    }
    p.count = behind < room ? static_cast<uint32_t>(behind) : room;
    return p;
}

// One period at sample time `t` out of the ring (interleaved 16-bit, `ringFrames` frames, a power of two or not), cleared there.
inline void take(int16_t *ring, uint32_t ringFrames, uint64_t t, int16_t *to)
{
    const uint32_t at = static_cast<uint32_t>(t % ringFrames), first = ringFrames - at < kPeriod ? ringFrames - at : kPeriod;
    memcpy(to, ring + kChannels * at, first * kChannels * 2);
    memset(ring + kChannels * at, 0, first * kChannels * 2);
    if (first < kPeriod) {
        memcpy(to + kChannels * first, ring, (kPeriod - first) * kChannels * 2);
        memset(ring, 0, (kPeriod - first) * kChannels * 2);
    }
}

// The loudest this driver lets macOS play, as a part of full scale. The amplifiers take their gain from their registers and the
// audio processor's graph has no speaker protection in it, so until the speakers have been heard at a known level full volume in
// macOS is a fifth of full scale (-14 dB; the test tone is a tenth). surface-audio-max=<percent> sets it, 5 to 100.
constexpr uint32_t kCeilingPercent = 20;
inline uint32_t ceilingQ15(uint32_t percent)
{
    if (percent < 5) percent = 5;
    if (percent > 100) percent = 100;
    return (percent << 15) / 100;
}
inline void quieter(int16_t *period, uint32_t q15)
{
    if (q15 >= 1u << 15) return;
    for (uint32_t i = 0; i < kPeriod * kChannels; ++i) period[i] = static_cast<int16_t>(period[i] * static_cast<int32_t>(q15) / 32768);
}

// ---- the microphones (round 84) -----------------------------------------------------------------------------------------------------
// The audio processor fills one buffer a period with both microphones' frames; eight are out at a time (four until round 85: 80 ms
// may pass now before a period is lost), in the low memory behind the eight that sound is played from. What comes back is put into the plug-in's input ring as one channel, the mean of the two, under
// sample times of the same timeline sound is played on.
//
// Which sample times: the plug-in reads the frames up to "now minus its safety offset" (`lead` here; the driver publishes one period,
// the same the plug-in uses before it has the driver's page), and it reads silence where nothing was written yet. A period comes
// back a period after its first frame was heard, so written to the ring under its own time it would always be late. It is written
// ahead instead: after a period is stored, the ring is to be written up to `now + kPeriod - lead + 2 periods`, which leaves two
// periods (20 ms) for the next one to be late in. The processor's clock is not this machine's, so that distance drifts; while it stays
// between half a period and three and a half the periods are stored one behind the other, outside of that (and for the first one
// after a start) the next is placed afresh: a moment repeated or left out, counted.
constexpr uint32_t kCapSlots = 8, kCapChannels = 2, kCapBytes = kPeriod * kCapChannels * 2;
struct Place {
    uint64_t at;                                            // the sample time of the first of the `count` frames to store
    bool moved;                                             // not where the one before ended
};
inline Place capturePlace(uint64_t next, uint64_t now, uint32_t lead, uint32_t count, bool fresh)
{
    const int64_t floor = static_cast<int64_t>(kPeriod) - static_cast<int64_t>(lead), frames = static_cast<int64_t>(count);
    const int64_t ahead = static_cast<int64_t>(next) + frames - static_cast<int64_t>(now);
    if (!fresh && ahead >= floor + kPeriod / 2 && ahead <= floor + 7 * kPeriod / 2) return {next, false};
    const int64_t at = static_cast<int64_t>(now) + floor + 2 * kPeriod - frames;
    return {at > 0 ? static_cast<uint64_t>(at) : 0, true};
}
// `frames` frames of two channels into the one-channel ring at sample time `at`; peak[0..1]: the largest sample of each channel so far.
// The hiss of the two microphones (round 87). kern.surface_sound_check=2 on the owner's machine: the same in all five settings of pins and clock,
// and nearly all of it above 3 kHz (levels 210, 153 and 102 in the three octaves from 24 kHz down, 25 to 30 in each one below), so it is
// theirs and the part above 3 kHz is what is heard between words. That part is split off (a second-order low-pass; the rest is what it
// leaves, so both together are the signal itself, unchanged) and let through at an eighth while it is no louder than the hiss, in full as soon as
// something is three times as loud: a consonant, a key, music. How loud the hiss is, is the least level of the last two seconds.
struct Quiet {
    static constexpr uint32_t kBlock = 96, kWindow = 250, kWindows = 4, kHold = 20, kMost = 512u * 256u;     // 2 ms; half a second; 40 ms
    static constexpr int32_t kFull = 32768, kLeast = 4096, kUp = kFull / 48, kDown = kFull / 2880;     // open within 1 ms, closed within 60
    static constexpr int64_t kB0 = 8040661, kA1 = -390373000, kA2 = 154098880;                 // Butterworth, 3 kHz at 48 kHz, 28 bits below the point
    int64_t x1, x2, y1, y2;                                 // samples, 8 bits below the point
    uint64_t sum;
    uint32_t at, blocks, open, level, least[kWindows], now;
    int32_t gain;
    void reset() { x1 = x2 = y1 = y2 = 0; sum = 0; at = blocks = level = 0; open = kHold; now = 0; for (uint32_t &l : least) l = ~0u; gain = kFull; }
    int32_t take(int32_t sample)
    {
        const int64_t x = static_cast<int64_t>(sample) * 256;
        const int64_t y = (kB0 * (x + 2 * x1 + x2) - kA1 * y1 - kA2 * y2) >> 28;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        const int64_t high = x - y;
        sum += static_cast<uint64_t>(high < 0 ? -high : high);
        if (++at == kBlock) block();
        const int32_t wanted = open ? kFull : kLeast;
        if (gain < wanted) gain = wanted - gain < kUp ? wanted : gain + kUp;
        else if (gain > wanted) gain = gain - wanted < kDown ? wanted : gain - kDown;
        const int64_t out = (y + ((high * gain) >> 15) + 128) >> 8;
        return static_cast<int32_t>(out > 32767 ? 32767 : out < -32768 ? -32768 : out);
    }
    void block()
    {
        const uint32_t loud = static_cast<uint32_t>(sum / kBlock);
        at = 0;
        sum = 0;
        level = blocks ? (7 * level + loud) / 8 : loud;
        if (blocks >= 50 && level < least[now]) least[now] = level;            // not from the first tenth of a second
        if (++blocks % kWindow == 0) { now = (now + 1) % kWindows; least[now] = ~0u; }
        uint32_t hiss = ~0u;
        for (const uint32_t l : least) if (l < hiss) hiss = l;
        if (hiss != ~0u && hiss > kMost) hiss = kMost;          // a steady tone louder than any hiss is no hiss
        if (hiss == ~0u || loud > 3 * static_cast<uint64_t>(hiss) + 512) open = kHold;
        else if (open) --open;
    }
};
inline void captureStore(int16_t *ring, uint32_t ringFrames, uint64_t at, const int16_t *both, uint32_t frames, int32_t *peak, Quiet *quiet = nullptr)
{
    for (uint32_t i = 0; i < frames; ++i) {
        const int32_t a = both[2 * i], b = both[2 * i + 1];
        if ((a < 0 ? -a : a) > peak[0]) peak[0] = a < 0 ? -a : a;
        if ((b < 0 ? -b : b) > peak[1]) peak[1] = b < 0 ? -b : b;
        const int32_t one = (a + b) / 2;
        ring[(at + i) % ringFrames] = static_cast<int16_t>(quiet ? quiet->take(one) : one);
    }
}
// How loud a noise is and where it lies: the mean square of a signal, octave by octave (Haar's filter pair: half the sum goes on to
// the next octave at half the rate, half the difference counts for this one). At 48 kHz: 12 to 24 kHz, 6 to 12, 3 to 6, 1.5 to 3,
// 750 Hz to 1.5 kHz, 375 to 750, 190 to 375, and what is below. Coarse, whole numbers only, and nothing of the sound can be had back.
constexpr unsigned kOctaves = 8;
struct Octaves {
    int32_t held[kOctaves];
    bool has[kOctaves];
    uint64_t sum[kOctaves], all;
    uint32_t count[kOctaves], samples;
    void add(int32_t sample)
    {
        all += static_cast<uint64_t>(static_cast<int64_t>(sample) * sample);
        ++samples;
        int32_t v = sample * 64;                            // six bits below the point
        for (unsigned k = 0; k + 1 < kOctaves; ++k) {
            if (!has[k]) { has[k] = true; held[k] = v; return; }
            has[k] = false;
            const int64_t high = (static_cast<int64_t>(held[k]) - v) / 2;
            sum[k] += static_cast<uint64_t>(high * high) >> 12;
            ++count[k];
            v = static_cast<int32_t>((static_cast<int64_t>(held[k]) + v) / 2);
        }
        sum[kOctaves - 1] += static_cast<uint64_t>(static_cast<int64_t>(v) * v) >> 12;
        ++count[kOctaves - 1];
    }
    static uint32_t root(uint64_t v) { uint64_t r = 0; for (uint64_t b = 1ull << 31; b; b >>= 1) if ((r | b) * (r | b) <= v) r |= b; return static_cast<uint32_t>(r); }
    uint32_t level(unsigned k) const { return count[k] ? root(sum[k] / count[k]) : 0; }     // root mean square, in steps of the 16-bit sample
    uint32_t whole() const { return samples ? root(all / samples) : 0; }
};
}  // namespace surfaceSound
