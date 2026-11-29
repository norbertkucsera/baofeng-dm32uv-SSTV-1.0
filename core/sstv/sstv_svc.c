// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SSTV on the radio (sstv_svc.h, docs/spec/sstv.md 5).
//
// Picture area (hal_flash_map_t picture_*): a header sector (the slots' records and the send mode), then SSTV_SLOTS
// slots of SSTV_SLOT_BYTES, each a picture as RGB565 rows of 320 pixels. Received pictures go to the older of the two
// receive slots, which is erased ahead, one sector a poll, while no picture is coming in: a picture only programs
// rows, which never waits for an erase. The header is rewritten (journaled, core/storage) when no picture is coming in.
#include <stddef.h>
#include <string.h>
#include "config.h"
#include "board.h"
#include "storage/storage.h"
#include "sstv/sstv_svc.h"

#define RING_ROWS	4u		// decoded rows waiting for the screen
#define PCM_RING	1024u		// send audio waiting for the interrupt: 128 ms at 8 kHz, five radio polls
#define IN_BLOCK	160u		// received audio read per call
#define HDR_MAGIC	0x56545353u	// "SSTV"
#define HDR_VERSION	1u
#define SLOT_SECTORS	(SSTV_SLOT_BYTES / STORAGE_SECTOR)
#define MIN_ROWS	16u		// a picture shorter than this isn't kept

typedef struct {
	uint32_t magic;
	uint8_t version;
	uint8_t tx_mode;
	uint16_t pad;
	struct {
		uint32_t seq;
		uint8_t valid;
		uint8_t mode;
		uint16_t rows;
	} slot[SSTV_SLOTS];
	uint32_t crc;
} hdr_t;

typedef union {
	struct {
		sstv_dec_t dec;
		int16_t in[IN_BLOCK];
		uint16_t ring[RING_ROWS][SSTV_WIDTH_MAX];
		uint16_t ring_row[RING_ROWS];
	} rx;
	struct {
		sstv_enc_t enc;
		int16_t pcm[PCM_RING];
		uint16_t row[SSTV_WIDTH_MAX];
	} tx;
} sstv_mem_t;

#ifdef HAL_VOCODER_LEND_BYTES
_Static_assert(sizeof(sstv_mem_t) <= HAL_VOCODER_LEND_BYTES, "SSTV does not fit the memory the vocoder lends");
#else
static sstv_mem_t own_mem;
#endif

static struct {
	sstv_mem_t *mem;
	bool listen_req;
	bool rx_on;			// the decoder and the board's receive path run
	bool tx_req;			// a send waits for the radio core
	bool tx_on;			// the encoder runs (memory taken)
	bool loaded;			// the header was read
	bool hdr_dirty;
	uint8_t rx_target;		// the receive slot erased ahead for the next picture
	uint16_t erase_next;		// its next sector to erase (SLOT_SECTORS: ready)
	uint32_t seq;
	volatile uint16_t pcm_head, pcm_tail;	// PCM_RING ring: the radio task writes head, the interrupt tail
	volatile uint32_t underruns;
	uint8_t ring_head, ring_tail;
	sstv_status_t st;
} s;

// --- Flash ---

static const hal_flash_map_t *area(void)
{
	const hal_flash_map_t *m = storage_map();
	if (m == NULL || board.flash == NULL ||
	    m->picture_size < STORAGE_SECTOR + SSTV_SLOTS * SSTV_SLOT_BYTES) {
		return NULL;
	}
	return m;
}

static uint32_t slot_addr(uint8_t slot)
{
	return area()->picture_addr + STORAGE_SECTOR + (uint32_t)slot * SSTV_SLOT_BYTES;
}

static bool flash_read(uint32_t addr, void *buf, uint32_t len)
{
	storage_lock();
	bool ok = board.flash->read(addr, buf, len);
	storage_unlock();
	return ok;
}

static bool flash_write(uint32_t addr, const void *buf, uint32_t len)
{
	storage_lock();
	bool ok = board.flash->write(addr, buf, len);
	storage_unlock();
	return ok;
}

static bool flash_erase(uint32_t addr)
{
	storage_lock();
	bool ok = board.flash->erase(addr);
	storage_unlock();
	return ok;
}

static void hdr_load(void)
{
	hdr_t h;
	s.loaded = true;
	s.st.tx_mode = SSTV_ROBOT36;
	if (area() == NULL || !flash_read(area()->picture_addr, &h, sizeof(h)) || h.magic != HDR_MAGIC ||
	    h.version != HDR_VERSION || h.crc != storage_crc32(0, &h, (uint32_t)offsetof(hdr_t, crc))) {
		return;
	}
	s.st.tx_mode = h.tx_mode < SSTV_MODE_COUNT ? h.tx_mode : SSTV_ROBOT36;
	for (unsigned i = 0; i < SSTV_SLOTS; i++) {
		sstv_slot_info_t *o = &s.st.slot[i];
		o->valid = h.slot[i].valid == 1u && h.slot[i].mode < SSTV_MODE_COUNT && h.slot[i].rows <= SSTV_HEIGHT_MAX;
		o->mode = h.slot[i].mode;
		o->rows = h.slot[i].rows;
		o->seq = h.slot[i].seq;
		if (o->valid && o->seq > s.seq) {
			s.seq = o->seq;
		}
	}
}

static void hdr_save(void)
{
	hdr_t h;
	memset(&h, 0, sizeof(h));
	h.magic = HDR_MAGIC;
	h.version = HDR_VERSION;
	sstv_lock();
	h.tx_mode = s.st.tx_mode;
	for (unsigned i = 0; i < SSTV_SLOTS; i++) {
		h.slot[i].valid = s.st.slot[i].valid ? 1u : 0u;
		h.slot[i].mode = s.st.slot[i].mode;
		h.slot[i].rows = s.st.slot[i].rows;
		h.slot[i].seq = s.st.slot[i].seq;
	}
	sstv_unlock();
	h.crc = storage_crc32(0, &h, (uint32_t)offsetof(hdr_t, crc));
	// storage_write is false while the shared sector buffer is taken: try again next poll
	if (area() != NULL && storage_write(area()->picture_addr, &h, sizeof(h))) {
		s.hdr_dirty = false;
	}
}

// The older receive slot becomes the next picture's: its picture is dropped and its sectors erased ahead
static void pick_target(void)
{
	const sstv_slot_info_t *a = &s.st.slot[0], *b = &s.st.slot[1];
	uint8_t t = !a->valid ? 0u : !b->valid ? 1u : a->seq <= b->seq ? 0u : 1u;
	sstv_lock();
	s.rx_target = t;
	if (s.st.slot[t].valid) {
		s.st.slot[t].valid = false;
		s.hdr_dirty = true;
	}
	sstv_unlock();
	s.erase_next = 0;
}

// --- Memory ---

static sstv_mem_t *mem_get(void)
{
#ifdef HAL_VOCODER_LEND_BYTES
	size_t len = 0;
	void *m = board.vocoder != NULL && board.vocoder->lend != NULL ? board.vocoder->lend(&len) : NULL;
	if (m == NULL || len < sizeof(sstv_mem_t) || ((uintptr_t)m & 7u) != 0) {
		return NULL;
	}
	return m;
#else
	return &own_mem;
#endif
}

static void set_err(sstv_err_t e)
{
	sstv_lock();
	s.st.err = e;
	sstv_unlock();
}

// --- Receive ---

static uint16_t rgb565(const uint8_t *p)
{
	return (uint16_t)(((p[0] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[2] >> 3));
}

static void on_start(void *ctx, const sstv_mode_t *m)
{
	(void)ctx;
	sstv_lock();
	s.st.state = SSTV_RECEIVING;
	s.st.rx_mode = (uint8_t)m->id;
	s.st.rx_rows = 0;
	s.st.rx_slot = s.rx_target;
	s.st.rx_saving = area() != NULL && s.erase_next >= SLOT_SECTORS;
	sstv_unlock();
}

static void on_row(void *ctx, uint16_t row, const uint8_t *rgb, uint16_t width)
{
	(void)ctx;
	uint16_t px[SSTV_WIDTH_MAX];
	for (uint16_t x = 0; x < width && x < SSTV_WIDTH_MAX; x++) {
		px[x] = rgb565(&rgb[3 * x]);
	}
	if (s.st.rx_saving && row < SSTV_HEIGHT_MAX) {
		flash_write(slot_addr(s.st.rx_slot) + (uint32_t)row * SSTV_ROW_BYTES, px, SSTV_ROW_BYTES);
	}
	sstv_lock();
	uint8_t next = (uint8_t)((s.ring_head + 1u) % RING_ROWS);
	if (next == s.ring_tail) {
		s.st.rows_dropped++;
	} else {
		memcpy(s.mem->rx.ring[s.ring_head], px, sizeof(px));
		s.mem->rx.ring_row[s.ring_head] = row;
		s.ring_head = next;
	}
	s.st.rx_rows = (uint16_t)(row + 1u);
	sstv_unlock();
}

static void on_end(void *ctx, const sstv_mode_t *m, uint16_t rows, bool complete)
{
	(void)ctx;
	(void)complete;
	sstv_lock();
	if (s.st.rx_saving && rows >= MIN_ROWS) {
		sstv_slot_info_t *o = &s.st.slot[s.st.rx_slot];
		o->valid = true;
		o->mode = (uint8_t)m->id;
		o->rows = rows;
		o->seq = ++s.seq;
		s.hdr_dirty = true;
	}
	s.st.pictures++;
	s.st.state = s.listen_req ? SSTV_LISTEN : SSTV_OFF;
	sstv_unlock();
	pick_target();
}

static const sstv_dec_cb_t callbacks = { on_start, on_row, on_end };

static void rx_stop(void)
{
	if (!s.rx_on) {
		return;
	}
	if (s.mem->rx.dec.state == SSTV_DEC_IMAGE) {
		sstv_dec_reset(&s.mem->rx.dec);		// keeps what came (on_end)
	}
	if (board.afsk != NULL && board.afsk->rx_stop != NULL) {
		board.afsk->rx_stop();
	}
	s.rx_on = false;
	s.mem = NULL;
	sstv_lock();
	if (s.st.state == SSTV_LISTEN || s.st.state == SSTV_RECEIVING) {
		s.st.state = SSTV_OFF;
	}
	s.ring_head = s.ring_tail = 0;
	sstv_unlock();
}

static void rx_start(const sstv_radio_t *r)
{
	const hal_afsk_t *h = board.afsk;
	if (!r->fm) {
		set_err(SSTV_ERR_NOT_FM);
		return;
	}
	if (r->aprs_rx) {
		set_err(SSTV_ERR_APRS);
		return;
	}
	if (h == NULL || h->rx_start == NULL || h->rx_read == NULL) {
		set_err(SSTV_ERR_NO_AUDIO);
		return;
	}
	s.mem = mem_get();
	if (s.mem == NULL) {
		set_err(SSTV_ERR_NO_MEMORY);
		return;
	}
	if (!sstv_dec_init(&s.mem->rx.dec, h->rx_rate_hz, &callbacks, NULL) || !h->rx_start()) {
		s.mem = NULL;
		set_err(SSTV_ERR_NO_AUDIO);
		return;
	}
	s.rx_on = true;
	sstv_lock();
	s.st.err = SSTV_ERR_NONE;
	s.st.state = SSTV_LISTEN;
	s.ring_head = s.ring_tail = 0;
	sstv_unlock();
}

void sstv_init(void)
{
	hdr_load();
	pick_target();
}

void sstv_poll(const sstv_radio_t *r, uint32_t now_ms)
{
	(void)now_ms;
	if (!s.loaded) {
		sstv_init();
	}
	bool want = s.listen_req && !r->tx && !s.tx_req && !s.tx_on;
	if (s.rx_on && (!want || !r->fm || r->aprs_rx)) {
		rx_stop();
	}
	// A channel that isn't FM, or APRS on its frequency, waits; a board that refused stays refused until the next
	// sstv_listen(true)
	if (want && !s.rx_on && s.st.err != SSTV_ERR_NO_MEMORY && s.st.err != SSTV_ERR_NO_AUDIO) {
		rx_start(r);
	}
	if (s.rx_on) {
		uint16_t k;
		while ((k = board.afsk->rx_read(s.mem->rx.in, IN_BLOCK)) != 0) {
			sstv_dec(&s.mem->rx.dec, s.mem->rx.in, k);
			if (!s.rx_on) {
				break;
			}
		}
	}
	// Housekeeping while no picture is coming in and nothing is sent: one sector erased ahead, then the header
	if (s.st.state != SSTV_RECEIVING && !s.tx_on && area() != NULL) {
		if (s.erase_next < SLOT_SECTORS) {
			flash_erase(slot_addr(s.rx_target) + (uint32_t)s.erase_next * STORAGE_SECTOR);
			s.erase_next++;
		} else if (s.hdr_dirty) {
			hdr_save();
		}
	}
}

bool sstv_rx_active(void)
{
	return s.rx_on;
}

void sstv_release(void)
{
	rx_stop();
	if (s.tx_on) {
		sstv_tx_end(SSTV_ERR_TX);
	}
}

// --- UI ---

void sstv_listen(bool on)
{
	sstv_lock();
	s.listen_req = on;
	if (on) {
		s.st.err = SSTV_ERR_NONE;	// a new try
	}
	sstv_unlock();
}

void sstv_set_tx_mode(uint8_t mode)
{
	if (mode >= SSTV_MODE_COUNT) {
		return;
	}
	sstv_lock();
	if (s.st.tx_mode != mode) {
		s.st.tx_mode = mode;
		s.hdr_dirty = true;
	}
	sstv_unlock();
}

bool sstv_send(uint8_t slot)
{
	sstv_lock();
	bool ok = slot < SSTV_SLOTS && s.st.slot[slot].valid && !s.tx_req && !s.tx_on;
	if (ok) {
		s.tx_req = true;
		s.st.tx_slot = slot;
		s.st.err = SSTV_ERR_NONE;
		s.st.state = SSTV_SENDING;
		s.st.tx_on_air = false;
		s.st.tx_line = 0;
		s.st.tx_lines = sstv_mode((sstv_mode_id_t)s.st.tx_mode)->lines;
	} else if (slot >= SSTV_SLOTS || !s.st.slot[slot].valid) {
		s.st.err = SSTV_ERR_NO_PICTURE;
	}
	sstv_unlock();
	return ok;
}

void sstv_send_cancel(void)
{
	sstv_lock();
	if (s.tx_req && !s.tx_on) {
		s.tx_req = false;
		s.st.state = SSTV_OFF;
	} else if (s.tx_on) {
		s.mem->tx.enc.stop = true;	// the radio core ends it once what is queued has played
	}
	sstv_unlock();
}

void sstv_get_status(sstv_status_t *out)
{
	sstv_lock();
	*out = s.st;
	if (s.tx_on) {
		out->tx_line = sstv_enc_line(&s.mem->tx.enc);
	}
	sstv_unlock();
}

bool sstv_row_take(uint16_t *row, uint16_t *px, uint16_t *width)
{
	bool got = false;
	sstv_lock();
	if (s.rx_on && s.ring_tail != s.ring_head) {
		memcpy(px, s.mem->rx.ring[s.ring_tail], SSTV_ROW_BYTES);
		*row = s.mem->rx.ring_row[s.ring_tail];
		*width = SSTV_WIDTH_MAX;
		s.ring_tail = (uint8_t)((s.ring_tail + 1u) % RING_ROWS);
		got = true;
	}
	sstv_unlock();
	return got;
}

bool sstv_slot_row(uint8_t slot, uint16_t row, uint16_t *px)
{
	if (slot >= SSTV_SLOTS || row >= SSTV_HEIGHT_MAX || area() == NULL) {
		return false;
	}
	return flash_read(slot_addr(slot) + (uint32_t)row * SSTV_ROW_BYTES, px, SSTV_ROW_BYTES);
}

// --- Send ---

bool sstv_tx_pending(void)
{
	return s.tx_req && !s.tx_on;
}

bool sstv_tx_check(uint16_t tot_s)
{
	const sstv_mode_t *m = sstv_mode((sstv_mode_id_t)s.st.tx_mode);
	sstv_err_t e = SSTV_ERR_NONE;
	if (!s.st.slot[s.st.tx_slot].valid || area() == NULL) {
		e = SSTV_ERR_NO_PICTURE;
	} else if (tot_s != 0 && sstv_duration_ms(m) > (uint32_t)tot_s * 1000u) {
		e = SSTV_ERR_TOO_LONG;
	}
	if (e != SSTV_ERR_NONE) {
		sstv_tx_end(e);
		return false;
	}
	return true;
}

// The encoder's rows: the stored picture's, its missing rows black. Rows of a picture that came in another mode keep
// their 320 pixels; a shorter picture leaves the rest black
static bool enc_row(void *ctx, uint16_t row, uint8_t *rgb, uint16_t width)
{
	(void)ctx;
	uint16_t *px = s.mem->tx.row;
	if (row >= s.st.slot[s.st.tx_slot].rows || !sstv_slot_row(s.st.tx_slot, row, px)) {
		memset(px, 0, SSTV_ROW_BYTES);
	}
	for (uint16_t x = 0; x < width; x++) {
		uint16_t c = px[x];
		rgb[3 * x] = (uint8_t)(((c >> 11) & 0x1Fu) * 255u / 31u);
		rgb[3 * x + 1] = (uint8_t)(((c >> 5) & 0x3Fu) * 255u / 63u);
		rgb[3 * x + 2] = (uint8_t)((c & 0x1Fu) * 255u / 31u);
	}
	return true;
}

bool sstv_tx_begin(int16_t amp)
{
	rx_stop();
	s.mem = mem_get();
	if (s.mem == NULL) {
		sstv_tx_end(SSTV_ERR_NO_MEMORY);
		return false;
	}
	if (!sstv_enc_init(&s.mem->tx.enc, (sstv_mode_id_t)s.st.tx_mode, 8000u, amp, true, enc_row, NULL)) {
		s.mem = NULL;
		sstv_tx_end(SSTV_ERR_TX);
		return false;
	}
	s.pcm_head = s.pcm_tail = 0;
	s.underruns = 0;
	s.tx_on = true;
	sstv_tx_fill();
	sstv_lock();
	s.st.tx_on_air = true;
	sstv_unlock();
	return true;
}

void sstv_tx_fill(void)
{
	if (!s.tx_on) {
		return;
	}
	for (;;) {
		uint16_t head = s.pcm_head, tail = s.pcm_tail;
		uint16_t used = (uint16_t)((head - tail) & (PCM_RING - 1u));
		uint16_t room = (uint16_t)(PCM_RING - 1u - used);
		uint16_t run = (uint16_t)(PCM_RING - head);	// up to the ring's end
		uint16_t n = room < run ? room : run;
		if (n == 0) {
			return;
		}
		size_t got = sstv_enc(&s.mem->tx.enc, &s.mem->tx.pcm[head], n);
		if (got == 0) {
			return;
		}
		s.pcm_head = (uint16_t)((head + got) & (PCM_RING - 1u));
	}
}

void sstv_tx_pull(int16_t *pcm, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		uint16_t tail = s.pcm_tail;
		if (!s.tx_on || tail == s.pcm_head) {
			pcm[i] = 0;
			if (s.tx_on && !s.mem->tx.enc.stop) {
				s.underruns++;
			}
			continue;
		}
		pcm[i] = s.mem->tx.pcm[tail];
		s.pcm_tail = (uint16_t)((tail + 1u) & (PCM_RING - 1u));
	}
}

bool sstv_tx_done(void)
{
	return !s.tx_on || (s.mem->tx.enc.stop && s.pcm_tail == s.pcm_head);
}

void sstv_tx_end(sstv_err_t err)
{
	if (s.tx_on) {
		s.tx_on = false;
		s.mem = NULL;		// the encoder's; a send refused before it started leaves the receiver's alone
	}
	sstv_lock();
	s.tx_req = false;
	s.st.err = err;
	s.st.tx_on_air = false;
	s.st.state = s.rx_on ? SSTV_LISTEN : SSTV_OFF;
	sstv_unlock();
}

_Static_assert((PCM_RING & (PCM_RING - 1u)) == 0, "PCM_RING must be a power of two");
