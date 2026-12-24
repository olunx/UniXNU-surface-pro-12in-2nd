/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The audio block's microphone part ("VA macro", 0x07660000) for this machine's two digital microphones (round 84).
 *
 * The two microphones share one clock and one data line (LPASS pins 6 and 7: the device tree's dmic01, 2.4 MHz), one on each
 * edge. Each has a decimator: decimator 0 takes microphone 0, decimator 1 microphone 1, 48 kHz, 150 Hz high-pass, and what they
 * give goes to the audio processor over the block's own interface (its "VA" interface, the first transmit channel pair).
 *
 * The sequence and the register facts are those of mccding/Snapdragon8Elite-Hackintosh, drivers/PianoAudio/AudioVa.{h,c}
 * (Copyright (c) 2026, Leo Zhang. All rights reserved. BSD-2-Clause-Patent), changed for this board: microphones 0 and 1 instead of
 * that phone's, and the block's clocks left alone, because here the speaker part runs on the frame signal this same block makes
 * (SurfaceAudio.cpp, "frame signal") and it is on whenever this is used: on() refuses if the master clock is off, and off() turns
 * no clock off.
 * tests/surface-va.c */
#ifndef SURFACE_VA_H
#define SURFACE_VA_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SURFACE_VA_MCLK 0x000u            /* bit 0: the master clock runs */
#define SURFACE_VA_PAIR01 0x084u          /* microphones 0 and 1: bit 0 their clock, bits 3:1 its divider (2: 9.6 MHz / 4) */
#define SURFACE_VA_MICS 0x094u            /* bit 7: all microphones held in reset */
#define SURFACE_VA_MUX(d) (0x100u + 8u * (d))    /* decimator d's microphone: bits 7:4 = n + 1, 0 none */
#define SURFACE_VA_SOURCE(d) (0x104u + 8u * (d)) /* bit 0 = 0: the digital microphones */
#define SURFACE_VA_PATH(d) (0x400u + 0x80u * (d))   /* bits 3:0 the rate (4: 48 kHz), bit 4 mute, bit 5 the decimator's clock */
#define SURFACE_VA_SET(d) (0x404u + 0x80u * (d))    /* bit 7 digital microphone, bits 6:5 high-pass (2: 150 Hz), bits 2:1 mode */
#define SURFACE_VA_GAIN(d) (0x40cu + 0x80u * (d))   /* signed dB */
#define SURFACE_VA_GATE(d) (0x418u + 0x80u * (d))   /* bit 0 the high-pass runs, bit 1 a change of its cut-off asked */
#define SURFACE_VA_GAIN_MOST 40

typedef struct {
	void *ctx;
	uint32_t (*read)(void *ctx, uint32_t offset);
	void (*write)(void *ctx, uint32_t offset, uint32_t value);
	void (*sleep_ms)(void *ctx, uint32_t ms);
} surface_va_io;

typedef struct {
	uint32_t clock, pair, mics, mux[2], source[2], path[2], set[2], gain[2];
} surface_va_words;

/* The words as they are. */
void surface_va_read(const surface_va_io *io, surface_va_words *w);
/* Both microphones on at gain dB (0 to 40), their clock 9.6 MHz over 2, 3, 4 or 6 for a divider of 0 to 3 (2: 2.4 MHz). 0: on, and *now is what reads back. -1: the master clock is off, nothing was written.
 * -2: something did not read back as written; the path is off again. */
int surface_va_on(const surface_va_io *io, int gain, unsigned divider, surface_va_words *now);
/* Off: muted, the microphones' clock, the decimators' clocks, their inputs. 0 if it reads back so. */
int surface_va_off(const surface_va_io *io, surface_va_words *now);
/* The gain of both, while they run. */
void surface_va_gain(const surface_va_io *io, int gain);

#ifdef __cplusplus
}
#endif
#endif
