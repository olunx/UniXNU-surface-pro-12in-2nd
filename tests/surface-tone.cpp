// SPDX-License-Identifier: BSD-2-Clause-Patent
// tests/surface-audio.sh builds this with UniXNU-sheng's ShengGpr.c and ShengAudioReach.c: the two requests SurfaceTone.h makes are
// whole packets for the audio framework with the speaker block's module and settings in them, and the wave is a quiet 1 kHz.
#include "SurfaceTone.h"
extern "C" {
#include "ShengGpr.h"
}
#include <cassert>
#include <cstdio>
#include <cstdlib>
static unsigned count(const uint8_t *p, uint32_t n, uint32_t word) { unsigned c = 0; for (uint32_t i = 0; i + 4 <= n; i += 4) { uint32_t v; memcpy(&v, p + i, 4); c += v == word; } return c; }
static uint32_t after(const uint8_t *p, uint32_t n, uint32_t word, unsigned skip) { for (uint32_t i = 0; i + 4 <= n; i += 4) { uint32_t v; memcpy(&v, p + i, 4); if (v == word) { memcpy(&v, p + i + 4 * skip, 4); return v; } } return ~0u; }
int main()
{
    uint8_t packet[1024], plain[1024];
    GprPacket g = {};
    const uint32_t opened = surfaceTone::openDevice(packet, sizeof packet, 0x2001, 77), theirs = ar_open_speaker_device(plain, sizeof plain, 0x2001, 77);
    assert(opened && opened == theirs && gpr_decode(packet, opened, &g) == GprOk && g.opcode == AR_OP_GRAPH_OPEN && g.token == 77 && g.src_port == 0x2001);
    assert(count(packet, opened, surfaceTone::kSpeakerOutput) == 1 && !count(packet, opened, surfaceTone::kI2sOutput) && count(plain, theirs, surfaceTone::kI2sOutput) == 1);
    assert(after(packet, opened, surfaceTone::kSpeakerOutput, 1) == AR_IID_SPEAKER_I2S);
    unsigned differ = 0;
    for (uint32_t i = 0; i < opened; ++i) differ += packet[i] != plain[i];
    assert(differ && differ <= 4);                                  // nothing else of the request is changed
    assert(!surfaceTone::openDevice(packet, 16, 0x2001, 77));       // no room: no packet
    const ArFormat f = {48000, 16, 2};
    const uint32_t set = surfaceTone::configDevice(packet, sizeof packet, 0x2001, 78, &f);
    assert(set && gpr_decode(packet, set, &g) == GprOk && g.opcode == AR_OP_SET_CFG && g.token == 78);
    // each setting: the device's instance, the parameter, its size, an error word, then the values
    assert(after(packet, set, surfaceTone::kInterface, 3) == 2 && after(packet, set, surfaceTone::kInterface, 4) == 1 && after(packet, set, surfaceTone::kInterface, 5) == 3);
    assert(after(packet, set, surfaceTone::kFormat, 3) == 48000 && after(packet, set, surfaceTone::kFormat, 4) == (16u | 2u << 16) && after(packet, set, surfaceTone::kFormat, 5) == 1);
    assert(after(packet, set, surfaceTone::kFrameFactor, 3) == 1 && after(packet, set, surfaceTone::kPowerMode, 3) == 0 && count(packet, set, AR_IID_SPEAKER_I2S) == 4);
    // The microphones' device: the same request as UniXNU-sheng's but for the interface, which is the microphone part's own first pair.
    const uint32_t mic = surfaceTone::configMic(packet, sizeof packet, 0x2001, 79, &f), other = ar_config_mic_device(plain, sizeof plain, 0x2001, 79, &f, 3);
    assert(mic && mic == other && gpr_decode(packet, mic, &g) == GprOk && g.opcode == AR_OP_SET_CFG && g.token == 79 && count(packet, mic, AR_IID_MIC_DMA) == 4);
    assert(after(packet, mic, surfaceTone::kInterface, 3) == 3 && after(packet, mic, surfaceTone::kInterface, 4) == 1 && after(packet, mic, surfaceTone::kInterface, 5) == 3);
    assert(after(packet, mic, surfaceTone::kFormat, 3) == 48000 && after(packet, mic, surfaceTone::kFormat, 4) == (16u | 2u << 16) && after(packet, mic, surfaceTone::kFrameFactor, 3) == 1);
    differ = 0;
    for (uint32_t i = 0; i < mic; ++i) differ += packet[i] != plain[i];
    assert(differ == 6 && !surfaceTone::configMic(packet, 16, 0x2001, 79, &f));     // the interface's type and index; and four sizes, which theirs rounds up to eight bytes
    int16_t samples[2 * 100];
    uint32_t phase = 0;
    surfaceTone::fill(samples, 60, &phase);
    surfaceTone::fill(samples + 120, 40, &phase);
    int most = 0, crossings = 0;
    for (unsigned i = 0; i < 100; ++i) {
        assert(samples[2 * i] == samples[2 * i + 1] && samples[2 * i] == surfaceTone::kWave[i % 48]);   // both speakers, no jump where the second call begins
        most = abs(samples[2 * i]) > most ? abs(samples[2 * i]) : most;
        if (i && samples[2 * i - 2] < 0 && samples[2 * i] >= 0) ++crossings;
    }
    assert(most == 3277 && crossings == 2 && phase == 100 % 48 && surfaceTone::kWave[12] == 3277 && surfaceTone::kWave[36] == -3277);   // a tenth of full scale
    puts("PASS: test tone: the device's request with the speaker block's module, its four settings, the microphones' device on the microphone part's interface, 1 kHz at a tenth of full scale without a jump");
    return 0;
}
