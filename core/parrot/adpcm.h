// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// IMA ADPCM (the IMA Digital Audio Focus and Technical Working Groups' recommended practice, 1992): 16-bit PCM to 4
// bits a sample and back. Two samples a byte, the first in the low nibble. The state starts at 0 / index 0 at both
// ends, so a stream needs no header.
#ifndef RFOUNDRY_ADPCM_H
#define RFOUNDRY_ADPCM_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
	int16_t pred;
	uint8_t index;
} adpcm_t;

void adpcm_init(adpcm_t *s);
uint8_t adpcm_encode(adpcm_t *s, int16_t pcm);	// one sample: its 4-bit code
int16_t adpcm_decode(adpcm_t *s, uint8_t code);	// one code: its sample
// n samples (even) into n / 2 bytes, and back
void adpcm_encode_block(adpcm_t *s, const int16_t *pcm, size_t n, uint8_t *out);
void adpcm_decode_block(adpcm_t *s, const uint8_t *in, size_t n, int16_t *pcm);

#endif
