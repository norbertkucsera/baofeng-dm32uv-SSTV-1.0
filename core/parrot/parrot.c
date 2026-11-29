// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FM parrot (parrot.h, docs/spec/parrot.md).
//
// Recording: received audio at 8 kHz from the board's receive path, IMA ADPCM, written to the recording area from its
// start in 256-byte pieces, each sector erased just before its first byte. The recording's length, peak and the
// ADPCM state are kept in RAM only: a restart forgets it.
//
// Replay: decoded a piece at a time, pre-emphasized (the receive path gives de-emphasized audio, the transmit path is
// flat) and scaled so its peak sits at the board's nominal deviation, into a ring the timer interrupt empties.
#include <stddef.h>
#include <string.h>
#include "config.h"
#include "board.h"
#include "storage/storage.h"
#include "parrot/parrot.h"
#include "parrot/adpcm.h"

#define IN_BLOCK	160u		// received audio read per call
#define PIECE		256u		// ADPCM bytes written or read at a time
#define PCM_RING	1024u		// replay audio waiting for the interrupt: 128 ms, five radio polls
#define GAIN_MIN_Q8	64		// x 0.25
#define GAIN_MAX_Q8	2048		// x 8
#define PREEMPH_Q2	3		// y = x - 3/4 x[-1]: about +6 dB per octave over 600 Hz

typedef union {
	struct {
		int16_t in[IN_BLOCK];
		uint8_t piece[PIECE];
	} rx;
	struct {
		int16_t pcm[PCM_RING];
		uint8_t piece[PIECE];
		int16_t dec[2u * PIECE];
	} tx;
} parrot_mem_t;

#ifdef HAL_VOCODER_LEND_BYTES
_Static_assert(sizeof(parrot_mem_t) <= HAL_VOCODER_LEND_BYTES, "the parrot does not fit the memory the vocoder lends");
#else
static parrot_mem_t own_mem;
#endif

static struct {
	parrot_mem_t *mem;
	bool on;
	bool rx_on;
	bool tx_req, tx_on;
	bool replay_req;
	uint32_t state_ms;
	// The recording
	adpcm_t enc;
	uint32_t bytes;			// ADPCM bytes in the area
	uint16_t fill;			// bytes in rx.piece not yet written
	uint16_t erased;		// sectors erased for this recording
	int16_t prev;			// the last sample, for the pre-emphasized peak
	int32_t peak;			// the pre-emphasized peak
	uint32_t max_bytes;
	bool full;
	// The replay
	adpcm_t dec;
	uint32_t read;			// ADPCM bytes decoded
	int16_t dprev;
	int32_t gain_q8;
	volatile uint16_t pcm_head, pcm_tail;
	bool decoded_all;
	volatile uint32_t underruns;
	parrot_status_t st;
} s;

// --- Flash ---

static const hal_flash_map_t *area(void)
{
	const hal_flash_map_t *m = storage_map();
	if (m == NULL || board.flash == NULL || m->recording_size < 2u * STORAGE_SECTOR) {
		return NULL;
	}
	return m;
}

static uint32_t area_bytes(void)
{
	return area() != NULL ? area()->recording_size - area()->recording_size % STORAGE_SECTOR : 0u;
}

static bool piece_write(uint32_t off, const uint8_t *b, uint16_t n)
{
	const hal_flash_map_t *m = area();
	if (m == NULL) {
		return false;
	}
	while ((uint32_t)s.erased * STORAGE_SECTOR < off + n) {
		storage_lock();
		bool ok = board.flash->erase(m->recording_addr + (uint32_t)s.erased * STORAGE_SECTOR);
		storage_unlock();
		if (!ok) {
			return false;
		}
		s.erased++;
	}
	storage_lock();
	bool ok = board.flash->write(m->recording_addr + off, b, n);
	storage_unlock();
	return ok;
}

static bool piece_read(uint32_t off, uint8_t *b, uint16_t n)
{
	const hal_flash_map_t *m = area();
	if (m == NULL) {
		return false;
	}
	storage_lock();
	bool ok = board.flash->read(m->recording_addr + off, b, n);
	storage_unlock();
	return ok;
}

// --- Memory ---

static parrot_mem_t *mem_get(void)
{
#ifdef HAL_VOCODER_LEND_BYTES
	size_t len = 0;
	void *m = board.vocoder != NULL && board.vocoder->lend != NULL ? board.vocoder->lend(&len) : NULL;
	if (m == NULL || len < sizeof(parrot_mem_t) || ((uintptr_t)m & 7u) != 0) {
		return NULL;
	}
	return m;
#else
	return &own_mem;
#endif
}

// --- State ---

static void set_state(parrot_state_t st, uint32_t now_ms)
{
	parrot_lock();
	s.st.state = st;
	parrot_unlock();
	s.state_ms = now_ms;
}

static void set_err(parrot_err_t e)
{
	parrot_lock();
	s.st.err = e;
	parrot_unlock();
}

static uint32_t ms_of(uint32_t bytes)
{
	return bytes * 1000u / PARROT_BYTES_PER_S;
}

// --- Receive ---

static void rx_stop(void)
{
	if (!s.rx_on) {
		return;
	}
	if (board.afsk != NULL && board.afsk->rx_stop != NULL) {
		board.afsk->rx_stop();
	}
	s.rx_on = false;
	s.mem = NULL;
}

static bool rx_start(void)
{
	const hal_afsk_t *h = board.afsk;
	if (h == NULL || h->rx_start == NULL || h->rx_read == NULL || h->rx_rate_hz != PARROT_RATE_HZ) {
		set_err(PARROT_ERR_NO_AUDIO);
		return false;
	}
	s.mem = mem_get();
	if (s.mem == NULL) {
		set_err(PARROT_ERR_NO_MEMORY);
		return false;
	}
	if (!h->rx_start()) {
		s.mem = NULL;
		set_err(PARROT_ERR_NO_AUDIO);
		return false;
	}
	s.rx_on = true;
	return true;
}

static void record_begin(const parrot_radio_t *r, uint32_t now_ms)
{
	adpcm_init(&s.enc);
	s.bytes = 0;
	s.fill = 0;
	s.erased = 0;
	s.prev = 0;
	s.peak = 0;
	s.full = false;
	uint32_t max = area_bytes();
	if (r->tot_s != 0) {
		uint32_t tot = ((uint32_t)r->tot_s - (r->tot_s > 1u ? 1u : 0u)) * PARROT_BYTES_PER_S;	// a second short of it
		max = tot < max ? tot : max;
	}
	s.max_bytes = max - max % PIECE;
	parrot_lock();
	s.st.have = false;
	s.st.rec_ms = 0;
	s.st.max_ms = ms_of(s.max_bytes);
	parrot_unlock();
	set_state(PARROT_RECORD, now_ms);
}

static bool flush_piece(void)
{
	if (s.fill == 0) {
		return true;
	}
	if (!piece_write(s.bytes - s.fill, s.mem->rx.piece, s.fill)) {
		return false;
	}
	s.fill = 0;
	return true;
}

// Received samples into the recording (an even count; a stray last one is dropped)
static bool record(const int16_t *pcm, uint16_t n)
{
	for (uint16_t i = 0; i + 1u < n && !s.full; i += 2) {
		for (unsigned k = 0; k < 2; k++) {
			int32_t pre = (int32_t)pcm[i + k] - (PREEMPH_Q2 * (int32_t)s.prev) / 4;
			s.prev = pcm[i + k];
			pre = pre < 0 ? -pre : pre;
			s.peak = pre > s.peak ? pre : s.peak;
		}
		uint8_t lo = adpcm_encode(&s.enc, pcm[i]);
		uint8_t hi = adpcm_encode(&s.enc, pcm[i + 1u]);
		s.mem->rx.piece[s.fill++] = (uint8_t)(lo | (hi << 4));
		s.bytes++;
		if (s.fill == PIECE && !flush_piece()) {
			return false;
		}
		if (s.bytes >= s.max_bytes) {
			s.full = true;		// the rest of this transmission isn't kept
		}
	}
	parrot_lock();
	s.st.rec_ms = ms_of(s.bytes);
	parrot_unlock();
	return true;
}

static void record_fail(uint32_t now_ms)
{
	s.bytes = 0;
	set_err(PARROT_ERR_FLASH);
	set_state(PARROT_LISTEN, now_ms);
}

// The recording ended: send it back when long enough
static void record_done(uint32_t now_ms)
{
	if (!flush_piece()) {
		record_fail(now_ms);
		return;
	}
	if (ms_of(s.bytes) < PARROT_MIN_MS) {
		s.bytes = 0;
		parrot_lock();
		s.st.rec_ms = 0;
		parrot_unlock();
		set_state(PARROT_LISTEN, now_ms);
		return;
	}
	parrot_lock();
	s.st.have = true;
	s.st.rec_ms = ms_of(s.bytes);
	s.st.replay_pct = 0;
	parrot_unlock();
	s.tx_req = true;
	set_state(PARROT_REPLAY, now_ms);
}

void parrot_poll(const parrot_radio_t *r, uint32_t now_ms)
{
	parrot_err_t why = !r->fm ? PARROT_ERR_NOT_FM : r->sstv ? PARROT_ERR_SSTV : r->aprs_rx ? PARROT_ERR_APRS :
			   area() == NULL ? PARROT_ERR_NO_ROOM : PARROT_ERR_NONE;
	if (!s.on) {
		rx_stop();
		return;
	}
	if (s.tx_req || s.tx_on) {
		return;			// the replay has the radio
	}
	if (s.replay_req) {
		s.replay_req = false;
		if (s.st.have && s.st.state == PARROT_LISTEN) {
			rx_stop();
			parrot_lock();
			s.st.replay_pct = 0;
			parrot_unlock();
			s.tx_req = true;
			set_state(PARROT_REPLAY, now_ms);
			return;
		}
	}
	if (why != PARROT_ERR_NONE || r->tx) {
		// Can't listen now (another mode, the user's own transmission): a recording under way is dropped
		if (s.st.state == PARROT_RECORD || s.st.state == PARROT_HANG) {
			s.bytes = 0;
			parrot_lock();
			s.st.rec_ms = 0;
			parrot_unlock();
		}
		rx_stop();
		if (why != PARROT_ERR_NONE) {
			set_err(why);
			set_state(PARROT_PAUSED, now_ms);
		} else if (s.st.state != PARROT_LISTEN) {
			set_state(PARROT_LISTEN, now_ms);
		}
		return;
	}
	if (!s.rx_on) {
		if (s.st.err == PARROT_ERR_NO_MEMORY || s.st.err == PARROT_ERR_NO_AUDIO) {
			// a refusal stands until the parrot is turned on again, or what was in the way is gone
			if (s.st.state == PARROT_PAUSED && now_ms - s.state_ms < 1000u) {
				return;
			}
		}
		if (!rx_start()) {
			set_state(PARROT_PAUSED, now_ms);
			return;
		}
		set_err(PARROT_ERR_NONE);
		set_state(PARROT_LISTEN, now_ms);
	}

	uint16_t k;
	bool fail = false;
	while ((k = board.afsk->rx_read(s.mem->rx.in, IN_BLOCK)) != 0) {
		if (s.st.state == PARROT_RECORD && !fail) {
			fail = !record(s.mem->rx.in, k);
		}
	}
	if (fail) {
		record_fail(now_ms);
		return;
	}
	switch (s.st.state) {
	case PARROT_LISTEN:
		if (r->rx_open) {
			record_begin(r, now_ms);
		}
		break;
	case PARROT_RECORD:
		if (!r->rx_open) {
			set_state(PARROT_HANG, now_ms);
		}
		break;
	case PARROT_HANG:
		if (r->rx_open) {
			s.state_ms = now_ms;
			parrot_lock();
			s.st.state = PARROT_RECORD;	// the same station again (a dip, a breath): one recording
			parrot_unlock();
		} else if (now_ms - s.state_ms >= PARROT_HANG_MS) {
			record_done(now_ms);
		}
		break;
	default:
		set_state(PARROT_LISTEN, now_ms);
		break;
	}
}

bool parrot_rx_active(void)
{
	return s.rx_on;
}

bool parrot_on(void)
{
	return s.on;
}

void parrot_release(void)
{
	rx_stop();
	if (s.tx_on) {
		parrot_tx_end(PARROT_ERR_TX);
	}
}

// --- UI ---

void parrot_enable(bool on)
{
	parrot_lock();
	s.on = on;
	s.st.on = on;
	s.st.err = PARROT_ERR_NONE;
	if (on && s.st.state == PARROT_OFF) {
		s.st.state = PARROT_LISTEN;
	}
	if (!on) {
		s.st.state = PARROT_OFF;
		if (s.tx_req && !s.tx_on) {
			s.tx_req = false;	// a replay waiting for the channel goes
		}
	}
	parrot_unlock();
	if (!on && s.st.rec_ms != 0 && !s.st.have) {
		parrot_lock();
		s.st.rec_ms = 0;	// a recording cut off by turning it off isn't kept
		parrot_unlock();
	}
}

bool parrot_replay(void)
{
	parrot_lock();
	bool ok = s.on && s.st.have && s.st.state == PARROT_LISTEN && !s.tx_req;
	if (ok) {
		s.replay_req = true;
	}
	parrot_unlock();
	return ok;
}

void parrot_get_status(parrot_status_t *st)
{
	parrot_lock();
	*st = s.st;
	if (s.tx_on && s.bytes != 0) {
		st->replay_pct = (uint16_t)(s.read * 100u / s.bytes);
	}
	parrot_unlock();
}

// --- Replay ---

bool parrot_tx_pending(void)
{
	return s.tx_req && !s.tx_on;
}

uint32_t parrot_tx_limit_ms(void)
{
	return ms_of(s.bytes);
}

bool parrot_tx_check(uint16_t tot_s)
{
	if (s.bytes == 0 || area() == NULL) {
		parrot_tx_end(PARROT_ERR_NO_ROOM);
		return false;
	}
	if (tot_s != 0 && ms_of(s.bytes) > (uint32_t)tot_s * 1000u) {
		parrot_tx_end(PARROT_ERR_TX);	// the channel's time-out changed since the recording
		return false;
	}
	return true;
}

static bool decode_piece(void)
{
	uint32_t left = s.bytes - s.read;
	uint16_t n = (uint16_t)(left < PIECE ? left : PIECE);
	if (n == 0 || !piece_read(s.read, s.mem->tx.piece, n)) {
		return false;
	}
	adpcm_decode_block(&s.dec, s.mem->tx.piece, (size_t)n * 2u, s.mem->tx.dec);
	return true;
}

bool parrot_tx_begin(int16_t amp)
{
	rx_stop();
	s.mem = mem_get();
	if (s.mem == NULL) {
		parrot_tx_end(PARROT_ERR_NO_MEMORY);
		return false;
	}
	adpcm_init(&s.dec);
	s.read = 0;
	s.dprev = 0;
	int32_t g = s.peak > 0 ? ((int32_t)amp * 256) / s.peak : GAIN_MAX_Q8;
	s.gain_q8 = g < GAIN_MIN_Q8 ? GAIN_MIN_Q8 : g > GAIN_MAX_Q8 ? GAIN_MAX_Q8 : g;
	s.pcm_head = s.pcm_tail = 0;
	s.decoded_all = false;
	s.underruns = 0;
	s.tx_on = true;
	parrot_tx_fill();
	return true;
}

void parrot_tx_fill(void)
{
	if (!s.tx_on || s.decoded_all) {
		return;
	}
	for (;;) {
		uint16_t head = s.pcm_head, tail = s.pcm_tail;
		uint16_t used = (uint16_t)((head - tail) & (PCM_RING - 1u));
		uint16_t room = (uint16_t)(PCM_RING - 1u - used);
		uint32_t left = s.bytes - s.read;
		uint16_t piece = (uint16_t)(left < PIECE ? left : PIECE);
		if (piece == 0) {
			s.decoded_all = true;
			return;
		}
		if (room < 2u * piece) {
			return;		// a whole piece at a time: the next fill
		}
		if (!decode_piece()) {
			s.decoded_all = true;	// a flash read failed: what came goes out, then the end
			return;
		}
		s.read += piece;
		for (uint16_t i = 0; i < 2u * piece; i++) {
			int32_t x = s.mem->tx.dec[i];
			int32_t y = (x - (PREEMPH_Q2 * (int32_t)s.dprev) / 4) * s.gain_q8 / 256;
			s.dprev = (int16_t)x;
			s.mem->tx.pcm[head] = (int16_t)(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
			head = (uint16_t)((head + 1u) & (PCM_RING - 1u));
		}
		s.pcm_head = head;
	}
}

void parrot_tx_pull(int16_t *pcm, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		uint16_t tail = s.pcm_tail;
		if (!s.tx_on || tail == s.pcm_head) {
			pcm[i] = 0;
			if (s.tx_on && !s.decoded_all) {
				s.underruns++;
			}
			continue;
		}
		pcm[i] = s.mem->tx.pcm[tail];
		s.pcm_tail = (uint16_t)((tail + 1u) & (PCM_RING - 1u));
	}
}

bool parrot_tx_done(void)
{
	return !s.tx_on || (s.decoded_all && s.pcm_tail == s.pcm_head);
}

void parrot_tx_end(parrot_err_t err)
{
	bool sent = s.tx_on && err == PARROT_ERR_NONE;
	if (s.tx_on) {
		s.tx_on = false;
		s.mem = NULL;
	}
	s.tx_req = false;
	parrot_lock();
	s.st.err = err;
	if (sent) {
		s.st.replays++;
	}
	s.st.replay_pct = 0;
	s.st.state = s.on ? PARROT_LISTEN : PARROT_OFF;
	parrot_unlock();
}

_Static_assert((PCM_RING & (PCM_RING - 1u)) == 0, "PCM_RING must be a power of two");
_Static_assert(2u * PIECE < PCM_RING, "a decoded piece fits the ring");
