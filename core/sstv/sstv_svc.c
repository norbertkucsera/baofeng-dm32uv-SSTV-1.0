// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SSTV on the radio (sstv_svc.h, docs/spec/sstv.md 5).
//
// Picture area (hal_flash_map_t picture_*): a header sector (the slots' records and the send mode), then SSTV_SLOTS
// slots of SSTV_SLOT_BYTES, each RGB565 rows of 320 pixels from the top.
//
// The screen is two receive slots: "top" holds the picture coming in (or the last one), "under" the one before it.
// Row r of the screen is top's when top has it, else under's. A new picture swaps them: the old top goes under, and
// the new one's rows are written over the old under slot, each sector erased just before the first row that lands in
// it (rows come top down, so the rows the screen still shows from that slot are never in a sector already erased).
// A save copies the screen, row by row, as it was when asked, into a saved slot, a few rows a poll.
#include <stddef.h>
#include <string.h>
#include "config.h"
#include "board.h"
#include "storage/storage.h"
#include "sstv/sstv_svc.h"

#define RING_ROWS	3u		// decoded rows waiting for the screen
#define PCM_RING	1024u		// send audio waiting for the interrupt: 128 ms at 8 kHz, five radio polls
#define IN_BLOCK	160u		// received audio read per call
#define SAVE_ROWS	8u		// rows a save copies per poll
#define HDR_MAGIC	0x56545353u	// "SSTV"
#define HDR_VERSION	2u
#define NO_SLOT		0xFFu
#define HDR_RECORDS	6u		// slot records in the header: six since version 2 (four saved then), the sixth unused

typedef struct {
	uint32_t magic;
	uint8_t version;
	uint8_t tx_mode;
	uint8_t top, under;
	struct {
		uint32_t seq;
		uint8_t valid;
		uint8_t mode;
		uint16_t rows;
	} slot[HDR_RECORDS];
	uint32_t crc;
} hdr_t;

_Static_assert(SSTV_SLOTS <= HDR_RECORDS, "the header holds a record for every slot");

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

// What a screen copy reads: top's first rows, under's for the rest (a save's or a send's snapshot)
typedef struct {
	uint8_t top, under;
	uint16_t top_rows, under_rows;
} layers_t;

static struct {
	sstv_mem_t *mem;
	bool listen_req;
	bool reset_req;
	bool rx_on;
	bool tx_req;
	bool tx_on;
	bool loaded;
	bool hdr_dirty;
	uint16_t rx_erased;		// sectors of top erased for the picture coming in
	bool erased_now;		// an erase happened this poll (a save waits for the next)
	uint32_t seq;
	// The save being written
	bool save_on;
	uint8_t save_dst;
	uint16_t save_row, save_erased;
	layers_t save_src;
	uint8_t save_mode;
	// The send's source
	layers_t tx_src;
	volatile uint16_t pcm_head, pcm_tail;
	volatile uint32_t underruns;
	uint8_t ring_head, ring_tail;
	uint32_t samples, flash_errors;
	int16_t peak;
	sstv_status_t st;
} s;

static uint16_t copy_row[SSTV_WIDTH_MAX];	// a save's row (radio task)

// --- Flash ---

static const hal_flash_map_t *area(void)
{
	const hal_flash_map_t *m = storage_map();
	if (m == NULL || board.flash == NULL || m->picture_size < SSTV_AREA_BYTES) {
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
	if (!ok) {
		s.flash_errors++;
	}
	return ok;
}

static bool flash_erase(uint32_t addr)
{
	storage_lock();
	bool ok = board.flash->erase(addr);
	storage_unlock();
	s.erased_now = true;
	if (!ok) {
		s.flash_errors++;
	}
	return ok;
}

// Row row of a slot: erase the sectors it lands in that this write hasn't erased yet (*erased of them done), then
// program it
static bool slot_put_row(uint8_t slot, uint16_t row, const uint16_t *px, uint16_t *erased)
{
	uint32_t end = (uint32_t)(row + 1u) * SSTV_ROW_BYTES;
	while ((uint32_t)*erased * STORAGE_SECTOR < end) {
		if (!flash_erase(slot_addr(slot) + (uint32_t)*erased * STORAGE_SECTOR)) {
			return false;
		}
		(*erased)++;
	}
	return flash_write(slot_addr(slot) + (uint32_t)row * SSTV_ROW_BYTES, px, SSTV_ROW_BYTES);
}

static uint8_t other_rx(uint8_t slot)
{
	return slot == 0u ? 1u : 0u;
}

static void hdr_load(void)
{
	hdr_t h;
	s.loaded = true;
	s.st.tx_mode = SSTV_ROBOT36;
	s.st.top = 0;
	s.st.under = 1;
	s.st.saved_to = NO_SLOT;
	if (area() == NULL || !flash_read(area()->picture_addr, &h, sizeof(h)) || h.magic != HDR_MAGIC ||
	    h.version != HDR_VERSION || h.crc != storage_crc32(0, &h, (uint32_t)offsetof(hdr_t, crc))) {
		return;
	}
	s.st.tx_mode = h.tx_mode < SSTV_MODE_COUNT ? h.tx_mode : SSTV_ROBOT36;
	if (h.top < SSTV_RX_SLOTS) {
		s.st.top = h.top;
		s.st.under = other_rx(h.top);
	}
	for (unsigned i = 0; i < SSTV_SLOTS; i++) {
		sstv_slot_info_t *o = &s.st.slot[i];
		o->valid = h.slot[i].valid == 1u && h.slot[i].mode < SSTV_MODE_COUNT && h.slot[i].rows <= SSTV_HEIGHT_MAX &&
			   h.slot[i].rows != 0u;
		o->mode = h.slot[i].mode;
		o->rows = o->valid ? h.slot[i].rows : 0u;
		o->seq = h.slot[i].seq;
		if (o->seq > s.seq) {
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
	h.top = s.st.top;
	h.under = s.st.under;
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

static layers_t screen_now(void)
{
	layers_t l;
	l.top = s.st.top;
	l.under = s.st.under;
	l.top_rows = s.st.slot[l.top].valid ? s.st.slot[l.top].rows : 0u;
	l.under_rows = s.st.slot[l.under].valid ? s.st.slot[l.under].rows : 0u;
	return l;
}

// Row row of a layered picture: false where neither layer has it (black)
static bool layers_row(const layers_t *l, uint16_t row, uint16_t *px)
{
	if (area() == NULL || row >= SSTV_HEIGHT_MAX) {
		return false;
	}
	if (row < l->top_rows) {
		return flash_read(slot_addr(l->top) + (uint32_t)row * SSTV_ROW_BYTES, px, SSTV_ROW_BYTES);
	}
	if (row < l->under_rows) {
		return flash_read(slot_addr(l->under) + (uint32_t)row * SSTV_ROW_BYTES, px, SSTV_ROW_BYTES);
	}
	return false;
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

// A new picture: the old top goes under, the new one's rows go over the old under slot
static void on_start(void *ctx, const sstv_mode_t *m)
{
	(void)ctx;
	sstv_lock();
	uint8_t old_top = s.st.top;
	if (s.st.slot[old_top].valid) {
		s.st.top = other_rx(old_top);
		s.st.under = old_top;
	}
	sstv_slot_info_t *t = &s.st.slot[s.st.top];
	t->valid = false;
	t->rows = 0;
	t->mode = (uint8_t)m->id;
	t->seq = ++s.seq;
	s.st.state = SSTV_RECEIVING;
	s.st.rx_mode = (uint8_t)m->id;
	s.st.rx_rows = 0;
	s.st.pictures++;
	sstv_unlock();
	s.rx_erased = 0;
}

static void on_row(void *ctx, uint16_t row, const uint8_t *rgb, uint16_t width)
{
	(void)ctx;
	uint16_t px[SSTV_WIDTH_MAX];
	for (uint16_t x = 0; x < SSTV_WIDTH_MAX; x++) {
		px[x] = x < width ? rgb565(&rgb[3 * x]) : 0u;
	}
	bool kept = area() != NULL && row < SSTV_HEIGHT_MAX && slot_put_row(s.st.top, row, px, &s.rx_erased);
	sstv_lock();
	if (kept) {
		sstv_slot_info_t *t = &s.st.slot[s.st.top];
		t->valid = true;
		if (row + 1u > t->rows) {
			t->rows = (uint16_t)(row + 1u);
		}
	}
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
	(void)m;
	(void)rows;
	(void)complete;
	sstv_lock();
	s.st.state = s.listen_req ? SSTV_LISTEN : SSTV_OFF;
	sstv_unlock();
	s.hdr_dirty = true;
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
	if (s.st.err != SSTV_ERR_FLASH) {
		s.st.err = SSTV_ERR_NONE;
	}
	s.st.state = SSTV_LISTEN;
	s.ring_head = s.ring_tail = 0;
	sstv_unlock();
}

// Reset: the picture coming in ends, the receive slots' pictures go, the screen is black
static void do_reset(void)
{
	if (s.rx_on && s.mem->rx.dec.state != SSTV_DEC_IDLE) {
		sstv_dec_reset(&s.mem->rx.dec);
	}
	sstv_lock();
	for (unsigned i = 0; i < SSTV_RX_SLOTS; i++) {
		s.st.slot[i].valid = false;
		s.st.slot[i].rows = 0;
	}
	s.st.err = SSTV_ERR_NONE;
	s.st.generation++;
	s.ring_head = s.ring_tail = 0;
	if (s.st.state == SSTV_RECEIVING) {
		s.st.state = s.rx_on ? SSTV_LISTEN : SSTV_OFF;
	}
	sstv_unlock();
	s.hdr_dirty = true;
}

// A save, a few rows a poll; an erase only when receiving didn't erase this poll
static void save_step(void)
{
	for (unsigned k = 0; k < SAVE_ROWS && s.save_row < SSTV_HEIGHT_MAX; k++) {
		uint32_t end = (uint32_t)(s.save_row + 1u) * SSTV_ROW_BYTES;
		if ((uint32_t)s.save_erased * STORAGE_SECTOR < end && s.erased_now) {
			return;		// the erase this row needs waits for the next poll
		}
		if (!layers_row(&s.save_src, s.save_row, copy_row)) {
			memset(copy_row, 0, sizeof(copy_row));
		}
		if (!slot_put_row(s.save_dst, s.save_row, copy_row, &s.save_erased)) {
			s.save_on = false;
			sstv_lock();
			s.st.saving = false;
			s.st.err = SSTV_ERR_FLASH;
			sstv_unlock();
			return;
		}
		s.save_row++;
	}
	if (s.save_row < SSTV_HEIGHT_MAX) {
		return;
	}
	uint16_t rows = s.save_src.top_rows > s.save_src.under_rows ? s.save_src.top_rows : s.save_src.under_rows;
	s.save_on = false;
	sstv_lock();
	sstv_slot_info_t *o = &s.st.slot[s.save_dst];
	o->valid = true;
	o->rows = rows;
	o->mode = s.save_mode;
	o->seq = ++s.seq;
	s.st.saving = false;
	s.st.saved_to = s.save_dst;
	sstv_unlock();
	s.hdr_dirty = true;
}

void sstv_init(void)
{
	hdr_load();
}

void sstv_poll(const sstv_radio_t *r, uint32_t now_ms)
{
	(void)now_ms;
	if (!s.loaded) {
		sstv_init();
	}
	s.erased_now = false;
	if (s.reset_req) {
		s.reset_req = false;
		do_reset();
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
			for (uint16_t i = 0; i < k; i++) {
				int16_t v = s.mem->rx.in[i] < 0 ? (int16_t)-(s.mem->rx.in[i] + 1) : s.mem->rx.in[i];
				if (v > s.peak) {
					s.peak = v;
				}
			}
			s.samples += k;
			sstv_dec(&s.mem->rx.dec, s.mem->rx.in, k);
			if (!s.rx_on) {
				break;
			}
		}
	}
	if (s.save_on) {
		save_step();
	}
	// The header, while no picture is coming in and nothing else is written
	if (s.hdr_dirty && !s.save_on && s.st.state != SSTV_RECEIVING && !s.tx_on && area() != NULL) {
		hdr_save();
	}
}

bool sstv_rx_active(void)
{
	return s.rx_on;
}

bool sstv_audio_wanted(void)
{
	return s.listen_req || s.tx_req || s.tx_on;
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
	if (on && s.st.err != SSTV_ERR_NONE) {
		s.st.err = SSTV_ERR_NONE;	// a new try
	}
	sstv_unlock();
}

void sstv_rx_reset(void)
{
	s.reset_req = true;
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

// The saved slot a save goes to: the first empty one, else the oldest
static uint8_t save_slot(void)
{
	uint8_t best = SSTV_SAVED_FIRST;
	for (uint8_t i = SSTV_SAVED_FIRST; i < SSTV_SLOTS; i++) {
		if (!s.st.slot[i].valid) {
			return i;
		}
		if (s.st.slot[i].seq < s.st.slot[best].seq) {
			best = i;
		}
	}
	return best;
}

bool sstv_save(void)
{
	bool ok = false;
	sstv_lock();
	layers_t l = screen_now();
	if (s.save_on || area() == NULL) {
		s.st.err = area() == NULL ? SSTV_ERR_FLASH : s.st.err;
	} else if (l.top_rows == 0 && l.under_rows == 0) {
		s.st.err = SSTV_ERR_NO_PICTURE;
	} else {
		s.save_src = l;
		s.save_mode = s.st.slot[l.top_rows != 0 ? l.top : l.under].mode;
		s.save_dst = save_slot();
		s.st.slot[s.save_dst].valid = false;	// being overwritten
		s.save_row = 0;
		s.save_erased = 0;
		s.save_on = true;
		s.st.saving = true;
		s.st.err = SSTV_ERR_NONE;
		ok = true;
	}
	sstv_unlock();
	return ok;
}

bool sstv_delete(uint8_t slot)
{
	bool ok = false;
	sstv_lock();
	if (slot < SSTV_SAVED_FIRST || slot >= SSTV_SLOTS || !s.st.slot[slot].valid) {
		s.st.err = SSTV_ERR_NO_PICTURE;
	} else if ((s.save_on && s.save_dst == slot) || ((s.tx_req || s.tx_on) && s.st.tx_src == slot)) {
		s.st.err = SSTV_ERR_BUSY;	// being written or sent
	} else {
		s.st.slot[slot].valid = false;
		s.st.slot[slot].rows = 0;
		s.hdr_dirty = true;
		ok = true;
	}
	sstv_unlock();
	return ok;
}

bool sstv_send(uint8_t src)
{
	sstv_lock();
	layers_t l;
	if (src == SSTV_SRC_SCREEN) {
		l = screen_now();
	} else if (src < SSTV_SLOTS && s.st.slot[src].valid) {
		l.top = l.under = src;
		l.top_rows = s.st.slot[src].rows;
		l.under_rows = 0;
	} else {
		l.top_rows = l.under_rows = 0;
	}
	bool have = l.top_rows != 0 || l.under_rows != 0;
	bool ok = have && !s.tx_req && !s.tx_on;
	if (ok) {
		s.tx_src = l;
		s.tx_req = true;
		s.st.tx_src = src;
		s.st.err = SSTV_ERR_NONE;
		s.st.state = SSTV_SENDING;
		s.st.tx_on_air = false;
		s.st.tx_line = 0;
		s.st.tx_lines = sstv_mode((sstv_mode_id_t)s.st.tx_mode)->lines;
	} else if (!have) {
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
		s.st.state = s.rx_on ? SSTV_LISTEN : SSTV_OFF;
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

bool sstv_row_take(uint16_t *row, uint16_t *px)
{
	bool got = false;
	sstv_lock();
	if (s.rx_on && s.ring_tail != s.ring_head) {
		memcpy(px, s.mem->rx.ring[s.ring_tail], SSTV_ROW_BYTES);
		*row = s.mem->rx.ring_row[s.ring_tail];
		s.ring_tail = (uint8_t)((s.ring_tail + 1u) % RING_ROWS);
		got = true;
	}
	sstv_unlock();
	return got;
}

bool sstv_screen_row(uint16_t row, uint16_t *px)
{
	sstv_lock();
	layers_t l = screen_now();
	sstv_unlock();
	return layers_row(&l, row, px);
}

bool sstv_slot_row(uint8_t slot, uint16_t row, uint16_t *px)
{
	if (slot >= SSTV_SLOTS || row >= s.st.slot[slot].rows || area() == NULL) {
		return false;
	}
	return flash_read(slot_addr(slot) + (uint32_t)row * SSTV_ROW_BYTES, px, SSTV_ROW_BYTES);
}

void sstv_get_diag(sstv_diag_t *d)
{
	memset(d, 0, sizeof(*d));
	d->rx_on = s.rx_on;
	d->tx_on = s.tx_on;
	d->mem = s.mem != NULL;
	if (s.rx_on) {
		const sstv_dec_t *dec = &s.mem->rx.dec;
		d->dec_state = (uint8_t)dec->state;
		d->dec_line = dec->line;
		d->f = dec->f;
		d->fa = dec->fa;
		d->quiet_ms = dec->quiet_ms;
		d->vis_ok = dec->vis_ok;
		d->vis_bad = dec->vis_bad;
		d->syncs = dec->syncs;
		d->images = dec->images;
		d->complete = dec->complete;
	}
	d->peak = s.peak;
	s.peak = 0;
	d->samples = s.samples;
	d->underruns = s.underruns;
	d->flash_errors = s.flash_errors;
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
	if ((s.tx_src.top_rows == 0 && s.tx_src.under_rows == 0) || area() == NULL) {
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

// The encoder's rows: the picture's, black where it has none
static bool enc_row(void *ctx, uint16_t row, uint8_t *rgb, uint16_t width)
{
	(void)ctx;
	uint16_t *px = s.mem->tx.row;
	if (!layers_row(&s.tx_src, row, px)) {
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
