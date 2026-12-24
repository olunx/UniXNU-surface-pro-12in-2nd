/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* surface_va.c on a block of plain words: what is on afterwards, what is never touched (the block's clocks, which the speaker
 * part runs on), the order that matters (muted until set, the gain again on the running decimator), off, and the refusals. */
#include "surface_va.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t word[0x600 / 4], writes, clockWrites, slept, deaf;
static uint32_t order[400];
static uint32_t rd(void *c, uint32_t at) { (void)c; assert(at < sizeof word && !(at & 3)); return word[at / 4]; }
static void wr(void *c, uint32_t at, uint32_t v)
{
	(void)c;
	assert(at < sizeof word && !(at & 3) && writes < 400);
	order[writes++] = at;
	if (at == 0x000 || at == 0x004 || at == 0x080) ++clockWrites;
	if (at == deaf) return;                               /* a word that takes nothing */
	word[at / 4] = v;
}
static void nap(void *c, uint32_t ms) { (void)c; slept += ms; }
static const surface_va_io io = {0, rd, wr, nap};
static void fresh(void)
{
	memset(word, 0, sizeof word);
	word[0x000 / 4] = 1; word[0x004 / 4] = 1; word[0x080 / 4] = 2;      /* the frame signal runs */
	word[0x094 / 4] = 0x80;                                              /* the microphones held in reset */
	word[0x400 / 4] = word[0x480 / 4] = 0x10 | 1;                        /* muted, another rate */
	word[0x40c / 4] = 0xac;
	writes = clockWrites = slept = 0; deaf = 0xffff;
}

int main(void)
{
	surface_va_words w;

	fresh();
	assert(surface_va_on(&io, 24, 2, &w) == 0 && !clockWrites && slept == 18);
	assert(word[0x000 / 4] == 1 && word[0x004 / 4] == 1 && word[0x080 / 4] == 2);
	assert(word[0x084 / 4] == 5 && word[0x094 / 4] == 0);                /* their clock on at a quarter; out of reset */
	assert(word[0x100 / 4] == 0x10 && word[0x108 / 4] == 0x20 && !(word[0x104 / 4] & 1) && !(word[0x10c / 4] & 1));
	for (unsigned d = 0; d < 2; ++d) {
		const uint32_t base = 0x400 + 0x80 * d;
		unsigned unmuted = 0, gains = 0, lastGain = 0;
		assert(word[base / 4] == 0x24 && (word[(base + 4) / 4] & 0xe6) == 0xc0 && word[(base + 0xc) / 4] == 24 && word[(base + 0x18) / 4] == 1);
		for (unsigned i = 0; i < writes; ++i) if (order[i] == base + 0xc) { ++gains; lastGain = i; }
		/* the last write to the path word takes the mute off, and comes after the last gain */
		for (unsigned i = 0; i < writes; ++i) if (order[i] == base) unmuted = i;
		assert(gains == 2 && unmuted > lastGain);
	}
	assert(w.pair == 5 && w.mux[1] == 0x20 && w.gain[0] == 24 && w.clock == 1);

	surface_va_gain(&io, 99);                                             /* held to the most */
	assert(word[0x40c / 4] == 40 && word[0x48c / 4] == 40);
	surface_va_gain(&io, -3);
	assert(word[0x40c / 4] == 0 && word[0x48c / 4] == 0);

	assert(surface_va_off(&io, &w) == 0 && !clockWrites);
	assert(word[0x084 / 4] == 0 && word[0x100 / 4] == 0 && word[0x108 / 4] == 0 && word[0x400 / 4] == 0x14 && word[0x480 / 4] == 0x14);
	assert(word[0x000 / 4] == 1 && word[0x004 / 4] == 1 && word[0x080 / 4] == 2);

	fresh();                                                              /* the master clock is off: nothing is written */
	word[0] = 0;
	assert(surface_va_on(&io, 24, 2, &w) == -1 && !writes && w.clock == 0);

	fresh();                                                              /* the microphones' clock word takes nothing: off again */
	deaf = 0x084;
	assert(surface_va_on(&io, 24, 2, &w) == -2 && !clockWrites);
	assert(word[0x100 / 4] == 0 && word[0x108 / 4] == 0 && (word[0x400 / 4] & 0x30) == 0x10 && (word[0x480 / 4] & 0x30) == 0x10);

	puts("PASS: microphone part: both microphones on (inputs, rate, high-pass, gain, their clock), the block's clocks never written, gain held to 0..40, off, refusals");
	return 0;
}
