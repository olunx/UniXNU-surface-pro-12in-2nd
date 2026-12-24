/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The microphone part's path for two digital microphones: see surface_va.h (after Snapdragon8Elite-Hackintosh's AudioVa.c,
 * Copyright (c) 2026, Leo Zhang. All rights reserved.). */
#include "surface_va.h"

static uint32_t rd(const surface_va_io *io, uint32_t at) { return io->read(io->ctx, at); }
static void wr(const surface_va_io *io, uint32_t at, uint32_t v) { io->write(io->ctx, at, v); }
static void field(const surface_va_io *io, uint32_t at, uint32_t mask, uint32_t v) { wr(io, at, (rd(io, at) & ~mask) | (v & mask)); }
static void wait(const surface_va_io *io, uint32_t ms) { if (io->sleep_ms) io->sleep_ms(io->ctx, ms); }
static uint32_t gain_word(int gain)
{
	if (gain < 0) gain = 0;
	if (gain > SURFACE_VA_GAIN_MOST) gain = SURFACE_VA_GAIN_MOST;
	return (uint32_t)gain;
}

void surface_va_read(const surface_va_io *io, surface_va_words *w)
{
	w->clock = rd(io, SURFACE_VA_MCLK);
	w->pair = rd(io, SURFACE_VA_PAIR01);
	w->mics = rd(io, SURFACE_VA_MICS);
	for (unsigned d = 0; d < 2; ++d) {
		w->mux[d] = rd(io, SURFACE_VA_MUX(d));
		w->source[d] = rd(io, SURFACE_VA_SOURCE(d));
		w->path[d] = rd(io, SURFACE_VA_PATH(d));
		w->set[d] = rd(io, SURFACE_VA_SET(d));
		w->gain[d] = rd(io, SURFACE_VA_GAIN(d));
	}
}

/* A decimator powered up: its clock, the high-pass held, the 150 Hz cut-off asked for (a change request around it), the high-pass
 * let run, then the gain once more (it takes effect only on a running decimator). */
static void decimator_up(const surface_va_io *io, unsigned d, uint32_t gain)
{
	field(io, SURFACE_VA_PATH(d), 1u << 5, 1u << 5);
	field(io, SURFACE_VA_GATE(d), 1u << 0, 0);
	wait(io, 1);
	if ((rd(io, SURFACE_VA_SET(d)) >> 5 & 3u) != 2u) {
		field(io, SURFACE_VA_SET(d), 3u << 5, 2u << 5);
		field(io, SURFACE_VA_GATE(d), 1u << 1, 1u << 1);
		wait(io, 1);
		field(io, SURFACE_VA_GATE(d), 1u << 1, 0);
	}
	wait(io, 1);
	field(io, SURFACE_VA_GATE(d), 1u << 0, 1u << 0);
	wait(io, 6);
	wr(io, SURFACE_VA_GAIN(d), gain);
}

int surface_va_on(const surface_va_io *io, int gain, unsigned divider, surface_va_words *now)
{
	const uint32_t g = gain_word(gain), pair = (divider & 7u) << 1 | 1u;
	int ok = 1;

	if (!(rd(io, SURFACE_VA_MCLK) & 1u)) {
		surface_va_read(io, now);
		return -1;
	}
	for (unsigned d = 0; d < 2; ++d) {
		field(io, SURFACE_VA_PATH(d), 1u << 4, 1u << 4);          /* muted until all is set */
		field(io, SURFACE_VA_PATH(d), 0xfu, 4u);
		field(io, SURFACE_VA_SOURCE(d), 1u, 0);
		field(io, SURFACE_VA_MUX(d), 0xf0u, (d + 1u) << 4);
		field(io, SURFACE_VA_SET(d), 1u << 7, 1u << 7);
		wr(io, SURFACE_VA_GAIN(d), g);
		field(io, SURFACE_VA_SET(d), 3u << 1, 0);
	}
	for (unsigned d = 0; d < 2; ++d) decimator_up(io, d, g);
	field(io, SURFACE_VA_MICS, 1u << 7, 0);
	field(io, SURFACE_VA_PAIR01, 0xfu, pair);
	for (unsigned d = 0; d < 2; ++d) field(io, SURFACE_VA_PATH(d), 1u << 4, 0);

	surface_va_read(io, now);
	for (unsigned d = 0; d < 2; ++d)
		ok &= (now->mux[d] & 0xf0u) == (d + 1u) << 4 && !(now->source[d] & 1u) && (now->path[d] & 0x3fu) == (0x20u | 4u) && (now->set[d] & 0x80u);
	ok &= (now->pair & 0xfu) == pair && !(now->mics & 0x80u);
	if (ok) return 0;
	(void)surface_va_off(io, now);
	return -2;
}

int surface_va_off(const surface_va_io *io, surface_va_words *now)
{
	int ok = 1;

	for (unsigned d = 0; d < 2; ++d) field(io, SURFACE_VA_PATH(d), 1u << 4, 1u << 4);
	field(io, SURFACE_VA_PAIR01, 1u, 0);
	field(io, SURFACE_VA_PAIR01, 0xeu, 0);
	for (unsigned d = 0; d < 2; ++d) field(io, SURFACE_VA_PATH(d), 1u << 5, 0);
	for (unsigned d = 0; d < 2; ++d) field(io, SURFACE_VA_MUX(d), 0xf0u, 0);
	surface_va_read(io, now);
	for (unsigned d = 0; d < 2; ++d) ok &= !(now->mux[d] & 0xf0u) && (now->path[d] & 0x30u) == 0x10u;
	ok &= !(now->pair & 0xfu);
	return ok ? 0 : -1;
}

void surface_va_gain(const surface_va_io *io, int gain)
{
	for (unsigned d = 0; d < 2; ++d) wr(io, SURFACE_VA_GAIN(d), gain_word(gain));
}
