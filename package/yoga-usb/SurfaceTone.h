// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// A test tone through the audio processor to the speaker block (round 74). The requests are UniXNU-sheng's (ShengAudioReach.c: a
// playback stream of three modules ending in a device, graph commands, memory, writes); that file's device is an I2S output, this
// chip's speakers hang on the speaker block's own interface ("codec DMA", WSA, the first receive interface), so the device's module
// and its settings are put in here. Module and parameter numbers are the audio framework's own (Linux names them in
// sound/soc/qcom/qdsp6/audioreach.h: MODULE_ID_CODEC_DMA_SINK, PARAM_ID_CODEC_DMA_INTF_CFG, PARAM_ID_HW_EP_MF_CFG,
// PARAM_ID_HW_EP_FRAME_SIZE_FACTOR, PARAM_ID_HW_EP_POWER_MODE_CFG; interface type 2 is WSA, index 1 its first).
// tests/surface-tone.cpp
#include <stdint.h>
#include <string.h>
extern "C" {
#include "ShengAudioReach.h"
}

namespace surfaceTone {
constexpr uint32_t kSpeakerOutput = 0x07001023, kI2sOutput = 0x0700100a, kInterface = 0x08001063, kFormat = 0x08001017, kFrameFactor = 0x08001018, kPowerMode = 0x08001176;

// The request that opens the device: sheng's, with its one module made the speaker block's output. 0 unless exactly one place in the
// packet names the I2S module next to the device's instance.
inline uint32_t openDevice(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    const uint32_t length = ar_open_speaker_device(out, capacity, port, token);
    unsigned places = 0, at = 0;
    for (uint32_t i = 0; i + 8 <= length; i += 4) {
        uint32_t module, instance;
        memcpy(&module, out + i, 4);
        memcpy(&instance, out + i + 4, 4);
        if (module == kI2sOutput && instance == AR_IID_SPEAKER_I2S) { ++places; at = i; }
    }
    if (places != 1) return 0;
    const uint32_t module = kSpeakerOutput;
    memcpy(out + at, &module, 4);
    return length;
}

// The device's settings: which interface, the format on it, one frame a period, the default power mode.
inline uint32_t configDevice(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{
    const uint32_t interface[3] = {2, 1, (1u << f->channels) - 1}, factor = 1, power = 0;
    uint8_t format[12];
    const uint32_t one = 1;
    memcpy(format, &f->rate, 4); memcpy(format + 4, &f->bits, 2); memcpy(format + 6, &f->channels, 2); memcpy(format + 8, &one, 4);
    const ArParam params[4] = {{AR_IID_SPEAKER_I2S, kInterface, sizeof interface, reinterpret_cast<const uint8_t *>(interface)},
                               {AR_IID_SPEAKER_I2S, kFormat, sizeof format, format},
                               {AR_IID_SPEAKER_I2S, kFrameFactor, 4, reinterpret_cast<const uint8_t *>(&factor)},
                               {AR_IID_SPEAKER_I2S, kPowerMode, 4, reinterpret_cast<const uint8_t *>(&power)}};
    return ar_set_cfg(out, capacity, port, token, AR_APM_IID, params, 4);
}

// The microphones' device (round 84). UniXNU-sheng's request opens a source on a chip's own interface already
// (ar_open_mic_device: MODULE_ID_CODEC_DMA_SOURCE); its settings name another machine's interface, so they are made here: the
// microphone part's interface (type 3, "VA"), its first transmit pair (index 1), as many channels as the format has.
inline uint32_t configMic(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{
    const uint32_t interface[3] = {3, 1, (1u << f->channels) - 1}, factor = 1, power = 0;
    uint8_t format[12];
    const uint32_t one = 1;
    memcpy(format, &f->rate, 4); memcpy(format + 4, &f->bits, 2); memcpy(format + 6, &f->channels, 2); memcpy(format + 8, &one, 4);
    const ArParam params[4] = {{AR_IID_MIC_DMA, kFormat, sizeof format, format},
                               {AR_IID_MIC_DMA, kFrameFactor, 4, reinterpret_cast<const uint8_t *>(&factor)},
                               {AR_IID_MIC_DMA, kInterface, sizeof interface, reinterpret_cast<const uint8_t *>(interface)},
                               {AR_IID_MIC_DMA, kPowerMode, 4, reinterpret_cast<const uint8_t *>(&power)}};
    return ar_set_cfg(out, capacity, port, token, AR_APM_IID, params, 4);
}

// One period of 1 kHz at 48 kHz, a tenth of full scale (-20 dB). Round 74 began at a thirtieth (-30 dB) because the amplifiers' gain is
// not known; that tone played (boot 57) and the owner did not notice it, so it is three times the amplitude now, still far from full.
constexpr int16_t kWave[48] = {0, 428, 848, 1254, 1638, 1995, 2317, 2600, 2838, 3028, 3165, 3249, 3277, 3249, 3165, 3028, 2838, 2600, 2317, 1995, 1638, 1254, 848, 428, 0, -428, -848, -1254, -1638, -1995, -2317, -2600, -2838, -3028, -3165, -3249, -3277, -3249, -3165, -3028, -2838, -2600, -2317, -1995, -1639, -1254, -848, -428};
// `frames` stereo frames of it, going on where *phase says.
inline void fill(int16_t *samples, uint32_t frames, uint32_t *phase)
{
    for (uint32_t i = 0; i < frames; ++i) {
        samples[2 * i] = samples[2 * i + 1] = kWave[*phase];
        *phase = (*phase + 1) % 48;
    }
}
}
