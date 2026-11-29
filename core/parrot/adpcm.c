// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// IMA ADPCM (adpcm.h)
#include "parrot/adpcm.h"

static const int16_t steps[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
	118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
	6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
	32767,
};

static const int8_t index_step[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

void adpcm_init(adpcm_t *s)
{
	s->pred = 0;
	s->index = 0;
}

// The decoder's step, shared by both ends so they stay in lockstep
static int16_t apply(adpcm_t *s, uint8_t code)
{
	int32_t step = steps[s->index];
	int32_t diff = step >> 3;
	if (code & 4) {
		diff += step;
	}
	if (code & 2) {
		diff += step >> 1;
	}
	if (code & 1) {
		diff += step >> 2;
	}
	int32_t p = s->pred + ((code & 8) ? -diff : diff);
	s->pred = (int16_t)(p > 32767 ? 32767 : p < -32768 ? -32768 : p);
	int32_t i = (int32_t)s->index + index_step[code & 15];
	s->index = (uint8_t)(i < 0 ? 0 : i > 88 ? 88 : i);
	return s->pred;
}

uint8_t adpcm_encode(adpcm_t *s, int16_t pcm)
{
	int32_t step = steps[s->index];
	int32_t diff = (int32_t)pcm - s->pred;
	uint8_t code = 0;
	if (diff < 0) {
		code = 8;
		diff = -diff;
	}
	if (diff >= step) {
		code |= 4;
		diff -= step;
	}
	if (diff >= step >> 1) {
		code |= 2;
		diff -= step >> 1;
	}
	if (diff >= step >> 2) {
		code |= 1;
	}
	(void)apply(s, code);
	return code;
}

int16_t adpcm_decode(adpcm_t *s, uint8_t code)
{
	return apply(s, code & 15u);
}

void adpcm_encode_block(adpcm_t *s, const int16_t *pcm, size_t n, uint8_t *out)
{
	for (size_t i = 0; i + 1 < n; i += 2) {
		uint8_t lo = adpcm_encode(s, pcm[i]);
		uint8_t hi = adpcm_encode(s, pcm[i + 1]);
		out[i / 2] = (uint8_t)(lo | (hi << 4));
	}
}

void adpcm_decode_block(adpcm_t *s, const uint8_t *in, size_t n, int16_t *pcm)
{
	for (size_t i = 0; i + 1 < n; i += 2) {
		pcm[i] = adpcm_decode(s, in[i / 2] & 15u);
		pcm[i + 1] = adpcm_decode(s, in[i / 2] >> 4);
	}
}
