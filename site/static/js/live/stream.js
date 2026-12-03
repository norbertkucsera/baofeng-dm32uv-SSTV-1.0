// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Live page's connection: one serial stream that carries both the radio's KISS frames (received packets, with
// Tools > APRS > KISS on USB; docs/spec/aprs.md 9) and debug link replies (docs/spec/debuglink.md). The radio writes
// each whole, one after the other, so the bytes split at frame starts: 0xA5 0x5A a debug link frame (length and CRC),
// 0xC0 a KISS frame up to the next 0xC0. Link.request clears the buffer before each request, which would drop the
// packets in between, so this class reads them apart and answers its own requests.

import { crc16, frame, parseKv } from "../flasher/link.js";
import { u16le } from "../flasher/bytes.js";
import { FEND, kissDecode, kissEncode } from "./aprs.js";

export const CMD_GET_VIEW = 0x09, CMD_APRS = 0x11;
export const VIEW_CORE = 0, VIEW_APRS = 13, VIEW_APRS_SET = 14;
export const APRS_OP = { SEND_NOW: 1, MESSAGE: 3, SET: 5 };
export const APRS_FIELD = { kiss: 13 };

const SOF1 = 0xA5, SOF2 = 0x5A;

// Splits a receive buffer into whole frames: [{type: "dl", cmd, seq, payload} | {type: "kiss", port, cmd, data}] and the
// bytes left for later (a frame not yet complete). Anything else is skipped a byte at a time.
export function splitFrames(buf) {
	const out = [];
	let i = 0;
	while (i < buf.length) {
		if (buf[i] === SOF1) {
			if (i + 1 >= buf.length) break;
			if (buf[i + 1] !== SOF2) { i++; continue; }
			if (i + 8 > buf.length) break;
			const n = u16le(buf, i + 4);
			const e = i + 8 + n;
			if (e > buf.length) {
				if (n > 4096) { i++; continue; }	// not a real length: noise
				break;
			}
			if (u16le(buf, i + 6 + n) === crc16(buf.subarray(i + 2, i + 6 + n))) {
				out.push({ type: "dl", cmd: buf[i + 2], seq: buf[i + 3], payload: buf.slice(i + 6, i + 6 + n) });
				i = e;
			} else i++;
		} else if (buf[i] === FEND) {
			const end = buf.indexOf(FEND, i + 1);
			if (end < 0) {
				if (buf.length - i > 1024) { i++; continue; }	// no frame is this long: a lost FEND
				break;
			}
			if (end === i + 1) { i = end; continue; }	// FEND FEND: the second starts the frame
			const k = kissDecode(buf.subarray(i + 1, end));
			if (k) out.push({ type: "kiss", ...k });
			i = end + 1;
		} else i++;
	}
	return { frames: out, rest: buf.slice(i) };
}

export class LiveLink {
	// stream: a SerialStream (flasher/link.js) or anything with buf, write(), clear() and closed
	constructor(stream, { timeout = 1500, onKiss = () => {} } = {}) {
		this.s = stream;
		this.timeout = timeout;
		this.onKiss = onKiss;
		this.seq = 0x60;
		this.waiting = new Map();	// seq -> resolve
		this.busy = Promise.resolve();
		this.stopped = false;
		this.loop = this.read();
	}

	async read() {
		while (!this.stopped && !this.s.closed && !this.s.lost) {
			if (this.s.buf.length) {
				const { frames, rest } = splitFrames(this.s.buf);
				this.s.buf = rest;
				for (const f of frames) {
					if (f.type === "kiss") this.onKiss(f);
					else this.waiting.get(f.seq)?.(f);
				}
			}
			await new Promise((r) => setTimeout(r, 20));
		}
	}

	// One debug link request at a time: the reply payload after its status byte; throws on no answer or a bad status
	request(cmd, payload = new Uint8Array(0)) {
		const run = async () => {
			this.seq = (this.seq + 1) & 0xFF;
			const seq = this.seq;
			const reply = new Promise((resolve) => {
				this.waiting.set(seq, resolve);
				setTimeout(() => resolve(null), this.timeout);
			});
			await this.s.write(frame(cmd, seq, payload));
			const f = await reply;
			this.waiting.delete(seq);
			if (!f) throw Object.assign(new Error(`no answer to command 0x${cmd.toString(16)}`), { status: -1 });
			if (!f.payload.length || f.payload[0] !== 0)
				throw Object.assign(new Error(`command 0x${cmd.toString(16)}: status ${f.payload[0]}`), { status: f.payload[0] });
			return f.payload.subarray(1);
		};
		const p = this.busy.then(run, run);
		this.busy = p.catch(() => {});
		return p;
	}

	// GET_VIEW for one section (debuglink.md 3.7): {key: value}. With a prefix, only its keys, in pages of at most
	// 400 bytes (a build without paging sends the whole section, filtered here)
	async view(section, prefix = "") {
		if (!prefix) {
			const r = await this.request(CMD_GET_VIEW, new Uint8Array([section]));
			return parseKv(new TextDecoder().decode(r.subarray(5)));
		}
		const out = {};
		for (let offset = 0, pages = 0; pages < 20; pages++) {
			const arg = new Uint8Array([section, offset & 0xFF, offset >> 8, 400 & 0xFF, 400 >> 8, ...new TextEncoder().encode(prefix)]);
			const kv = parseKv(new TextDecoder().decode((await this.request(CMD_GET_VIEW, arg)).subarray(5)));
			const more = kv.more;
			for (const [k, v] of Object.entries(kv)) if (k.startsWith(prefix)) out[k] = v;
			if (more === undefined || Number(more) <= offset) break;
			offset = Number(more);
		}
		return out;
	}

	async aprsSet(field, value) {
		const v = value >>> 0;
		await this.request(CMD_APRS, new Uint8Array([APRS_OP.SET, field, v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, v >>> 24]));
	}

	// A message with acks and retries, sent by the radio itself (debuglink.md 3.16): status 5 busy while one waits
	async aprsMessage(to, text) {
		await this.request(CMD_APRS, new Uint8Array([APRS_OP.MESSAGE, ...new TextEncoder().encode(`${to} ${text}`)]));
	}

	async sendKiss(ax25, port = 0) {
		await this.s.write(kissEncode(ax25, port));
	}

	async stop() {
		this.stopped = true;
		await this.loop;
	}
}

