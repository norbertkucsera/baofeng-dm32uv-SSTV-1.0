// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Slow scan television (docs/spec/sstv.md): the mode tables, an encoder that turns an image into audio and a decoder
// that turns received FM audio back into image rows. Both work on 16-bit PCM at a rate that divides 1 MHz (8 kHz on
// the radios). Integer only, no RTOS, no board: the radio task feeds and drains them, and the host tests run them.
//
//   - Encoder: the VIS header, then each transmitted line's segments (sync, porches, pixel scans) as a phase
//     continuous tone whose frequency follows the pixel values (1500 Hz black, 2300 Hz white). It asks for image rows
//     through a callback as it reaches them, so the image can come from flash a row at a time.
//   - Decoder: instantaneous frequency from an analytic signal (a Hilbert FIR, a CORDIC phase and its difference per
//     sample), the VIS header detected from the leader, the break and the 30 ms bits, then pixels binned by time along
//     the mode's segment table. The sync pulse of every line pulls the line clock back into step (phase and a small
//     rate correction), so a sender's clock error doesn't slant the picture. Rows go out through a callback as each
//     line ends, in RGB, 8 bits per channel.
#ifndef RFOUNDRY_SSTV_H
#define RFOUNDRY_SSTV_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define SSTV_HZ_VIS_ONE		1100u
#define SSTV_HZ_SYNC		1200u
#define SSTV_HZ_VIS_ZERO	1300u
#define SSTV_HZ_BLACK		1500u
#define SSTV_HZ_LEADER		1900u
#define SSTV_HZ_WHITE		2300u
#define SSTV_WIDTH_MAX		320u	// every mode in the table is 320 pixels wide
#define SSTV_HEIGHT_MAX		256u

// What a segment of a line sends
enum {
	SSTV_SEG_TONE,		// a fixed tone: a porch or a separator
	SSTV_SEG_SYNC,		// the line sync pulse (SSTV_HZ_SYNC)
	SSTV_SEG_PIX,		// a scan of one channel, width pixels
};

// The channels a scan carries, as the buffers that hold a line's values. No mode uses two that share a buffer (RGB
// modes R, G, B; Robot Y, U, V; PD Y, Y2, U, V), so four buffers are enough
enum {
	SSTV_CH_Y = 0,		// luminance (PD: the first of the two rows)
	SSTV_CH_Y2 = 1,		// PD: the second row's luminance
	SSTV_CH_U = 2,		// B-Y
	SSTV_CH_V = 3,		// R-Y
	SSTV_CH_R = 0,
	SSTV_CH_G = 1,
	SSTV_CH_B = 2,
	SSTV_CH_COUNT = 4
};

// How the channels make RGB
enum {
	SSTV_COLOR_RGB,		// Martin, Scottie
	SSTV_COLOR_YUV,		// Robot 72: Y, R-Y and B-Y on every line
	SSTV_COLOR_YUV_ALT,	// Robot 36: R-Y on even lines, B-Y on odd ones, each shared by the pair
	SSTV_COLOR_PD,		// PD: two rows per line, sharing R-Y and B-Y
};

typedef struct {
	uint8_t kind;		// SSTV_SEG_*
	uint8_t ch;		// SSTV_CH_* of a scan
	uint16_t hz;		// a tone's frequency
	uint32_t us;		// duration
} sstv_seg_t;

// Mode ids, in the order of the table and of the radio's mode setting
typedef enum {
	SSTV_ROBOT36,
	SSTV_ROBOT72,
	SSTV_MARTIN1,
	SSTV_MARTIN2,
	SSTV_SCOTTIE1,
	SSTV_SCOTTIE2,
	SSTV_PD50,
	SSTV_PD90,
	SSTV_MODE_COUNT
} sstv_mode_id_t;

typedef struct {
	sstv_mode_id_t id;
	const char *name;	// "Robot 36": protocol text, the same in every language
	uint8_t vis;		// the 7-bit VIS code
	uint8_t color;		// SSTV_COLOR_*
	uint16_t width;
	uint16_t height;	// image rows
	uint16_t lines;		// transmitted lines (height / rows_per_line)
	uint8_t rows_per_line;
	uint32_t start_us;	// sent once between the VIS header and the first line (Scottie's lone sync), 0 for none
	const sstv_seg_t *seg[2];	// the segments of even and odd lines (the same table unless they alternate)
	uint8_t nseg[2];
} sstv_mode_t;

// NULL for an id out of range or a VIS code no mode has
const sstv_mode_t *sstv_mode(sstv_mode_id_t id);
const sstv_mode_t *sstv_mode_by_vis(uint8_t vis);
// One transmitted line, and the whole transmission with its VIS header
uint32_t sstv_line_us(const sstv_mode_t *m, uint16_t line);
uint32_t sstv_duration_ms(const sstv_mode_t *m);

// Pixel value 0..255 and the frequency that carries it
uint16_t sstv_value_hz(uint8_t v);
uint8_t sstv_hz_value(int32_t hz);
// Full range BT.601 between RGB and Y, B-Y (u), R-Y (v), all 0..255 with the color differences centered on 128
void sstv_rgb_yuv(const uint8_t *rgb, uint8_t *y, uint8_t *u, uint8_t *v);
void sstv_yuv_rgb(uint8_t y, uint8_t u, uint8_t v, uint8_t *rgb);

// Fills width * 3 bytes (R, G, B) of image row row; false stops the transmission (the image is gone). Called from
// sstv_enc() only, in its caller's context
typedef bool (*sstv_row_fn)(void *ctx, uint16_t row, uint8_t *rgb, uint16_t width);

#define SSTV_HDR_SEGS	14	// leader, break, leader, start bit, 7 data bits, parity, stop bit, start

typedef struct {
	const sstv_mode_t *m;
	uint32_t step_us;	// one sample
	uint32_t inc_per_hz;	// oscillator phase step of 1 Hz, 2^32 = one turn
	uint32_t phase;
	int16_t amp;
	sstv_row_fn row_fn;
	void *ctx;
	sstv_seg_t hdr[SSTV_HDR_SEGS];
	uint8_t nhdr;
	bool in_hdr;		// still sending the header
	bool stop;		// the row callback said no, or the end was reached
	uint16_t line;		// transmitted line being sent
	uint8_t seg;		// segment within the header or the line
	uint32_t t;		// time of the next sample, us from the segment's start
	uint8_t val[SSTV_CH_COUNT][SSTV_WIDTH_MAX];	// the line's channels as pixel values
	uint8_t rgb[2][SSTV_WIDTH_MAX * 3];		// the image rows the line is made from
	uint32_t samples;	// produced so far
	bool aborted;		// the row callback stopped it
} sstv_enc_t;

// False for a rate that doesn't divide 1 MHz or a mode out of range. vis false leaves the header out (tests)
bool sstv_enc_init(sstv_enc_t *e, sstv_mode_id_t mode, uint32_t rate, int16_t amp, bool vis, sstv_row_fn row_fn,
		   void *ctx);
// Up to max samples of audio; 0 once the transmission is over
size_t sstv_enc(sstv_enc_t *e, int16_t *out, size_t max);
// The image line being sent, for progress (0..lines)
static inline uint16_t sstv_enc_line(const sstv_enc_t *e) { return e->in_hdr ? 0 : e->line; }

// Decoder events
typedef struct {
	// A VIS header named a mode the decoder has: rows follow
	void (*start)(void *ctx, const sstv_mode_t *m);
	// One image row, width * 3 bytes RGB
	void (*row)(void *ctx, uint16_t row, const uint8_t *rgb, uint16_t width);
	// The image is over: every line received (complete), or the line syncs stopped coming (rows is how far it got)
	void (*end)(void *ctx, const sstv_mode_t *m, uint16_t rows, bool complete);
} sstv_dec_cb_t;

typedef enum {
	SSTV_DEC_IDLE,		// looking for a leader tone
	SSTV_DEC_LEADER,	// in the leader, waiting for the start bit
	SSTV_DEC_VIS,		// reading the VIS bits
	SSTV_DEC_IMAGE,		// receiving lines
} sstv_dec_state_t;

#define SSTV_HILBERT_TAPS	31u
#define SSTV_AVG_MAX		16u	// the 1 ms average's length limit: 16 kHz

typedef struct {
	uint32_t rate;
	uint32_t step_us;
	sstv_dec_cb_t cb;
	void *ctx;

	// Instantaneous frequency
	int16_t x[SSTV_HILBERT_TAPS];
	uint8_t xi;
	int16_t last_phase;
	int16_t f;			// Hz, this sample, smoothed [1 2 1] / 4
	int16_t f1, f2;			// the last two raw values
	uint32_t lvl_sum;		// mean level over 1 ms
	uint8_t lvl_n;
	uint16_t quiet_ms;		// milliseconds of silence in a row
	int16_t avg_ring[SSTV_AVG_MAX];
	uint8_t avg_len, avg_i;
	int32_t avg_sum;
	int16_t fa;			// Hz, averaged over 1 ms
	uint32_t t;			// us since init, wraps

	sstv_dec_state_t state;
	bool run;			// IDLE: in a run of leader tone
	uint32_t run_t0;		// IDLE: start of the leader run
	uint32_t low_t0;		// LEADER: start of a tone under the leader
	bool low;
	uint32_t lead_t0;		// LEADER: when it was entered (time-out)
	uint32_t lead_last;		// LEADER: last leader tone heard
	uint32_t vis_t0;		// start of the start bit
	int32_t bit_sum[8];
	uint16_t bit_n[8];

	// Image
	const sstv_mode_t *m;
	uint32_t img_t0;		// first line's nominal start
	uint32_t line_start_q4;		// current line's start, us x 16 from img_t0
	uint32_t line_len_q4[2];	// even and odd line lengths, us x 16 (rate corrected)
	uint32_t line_nom_q4[2];	// the same, nominal
	uint16_t line;
	uint8_t par_shift;		// Robot 36: 1 when the sender's line parity is opposite to the count's
	uint8_t seg;			// segment being binned
	uint32_t seg_off[2][16];	// each segment's start within a line, us
	uint32_t sync_end[2];		// the line's sync end within the line, us (0: none)
	uint32_t sync_us[2];		// its length
	uint16_t acc[SSTV_WIDTH_MAX];	// the scan being binned: value sums and counts
	uint8_t cnt[SSTV_WIDTH_MAX];
	int32_t sep_sum;		// Robot 36: the separator tone's sum and count, to check the line's parity
	uint16_t sep_n;
	uint8_t val[SSTV_CH_COUNT][SSTV_WIDTH_MAX];
	uint8_t yprev[SSTV_WIDTH_MAX];	// Robot 36: the even line's luminance, waiting for the odd line's B-Y
	uint8_t rgb[SSTV_WIDTH_MAX * 3];
	uint16_t rows_out;
	uint8_t no_sync;		// lines in a row that ended without a sync
	bool sync_low;
	uint32_t sync_t0;
	bool synced;			// this line saw its sync
	bool sync_next;			// the next line's sync came early, while this line was still open

	// Counters
	uint32_t vis_ok, vis_bad, images, complete, syncs;
} sstv_dec_t;

// False for a rate that doesn't divide 1 MHz, or over 16 kHz
bool sstv_dec_init(sstv_dec_t *d, uint32_t rate, const sstv_dec_cb_t *cb, void *ctx);
void sstv_dec(sstv_dec_t *d, const int16_t *s, size_t n);
// Drop an image in progress (end with complete false) and look for a leader again
void sstv_dec_reset(sstv_dec_t *d);
static inline uint16_t sstv_dec_rows(const sstv_dec_t *d) { return d->rows_out; }

#endif
