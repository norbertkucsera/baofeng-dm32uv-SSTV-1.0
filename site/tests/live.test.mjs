// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Live page's APRS parsing and its split of one serial stream into KISS frames and debug link replies

import { test } from "node:test";
import assert from "node:assert/strict";
import { kissDecode, kissEncode, ax25Decode, ax25Encode, aprsParse, locGroup, rangeTo, radarRange, distText, compass } from "../static/js/live/aprs.js";
import { splitFrames } from "../static/js/live/stream.js";
import { frame } from "../static/js/flasher/link.js";

const pkt = (src, path, info, dst = "APRDF0") => ax25Decode(ax25Encode(src, dst, path, info));

test("AX.25 round trip with path and SSIDs", () => {
	const f = pkt("Q1ABC-7", ["WIDE1-1", "NOGATE"], "=hello");
	assert.deepEqual(f, { dst: "APRDF0", src: "Q1ABC-7", path: ["WIDE1-1", "NOGATE"], info: "=hello" });
	assert.equal(ax25Decode(new Uint8Array(10)), null);
});

test("KISS escapes both ways", () => {
	const data = Uint8Array.from([1, 0xC0, 2, 0xDB, 3]);
	const k = kissEncode(data);
	assert.equal(k.filter((b) => b === 0xC0).length, 2);
	assert.deepEqual(kissDecode(k.subarray(1, k.length - 1)), { port: 0, cmd: 0, data });
});

test("the radio's compressed Locator packet", () => {
	// the frame aprsRadioTest checks (docs/spec/locator.md): =/6`gzT$DN[  CLOC:7
	const p = aprsParse(pkt("Q1GHI-1", ["WIDE1-1", "NOGATE"], "=/6`gzT$DN[  CLOC:7"));
	assert.equal(p.kind, "position");
	assert.equal(p.group, 7);
	assert.ok(Math.abs(p.lat) <= 90 && Math.abs(p.lon) <= 180);
});

test("plain positions, altitude before the tag", () => {
	const p = aprsParse(pkt("Q1X", [], "!4903.50N/07201.75W[/A=001234LOC:12"));
	assert.equal(p.kind, "position");
	assert.ok(Math.abs(p.lat - 49.0583) < 1e-3 && Math.abs(p.lon + 72.0292) < 1e-3);
	assert.equal(p.group, 12);
	assert.equal(p.altM, 376);
	assert.equal(aprsParse(pkt("Q1X", [], "@092345z4903.50N/07201.75W>moving")).kind, "position");
});

test("the group tag's rules", () => {
	assert.equal(locGroup("LOC:7"), 7);
	assert.equal(locGroup("LOC:99 hi"), 99);
	assert.equal(locGroup("LOC:100"), 0);
	assert.equal(locGroup("LOC:07"), 0);
	assert.equal(locGroup(" LOC:7"), 0);
	assert.equal(locGroup("loc:7"), 0);
	assert.equal(locGroup("/A=-00012LOC:3"), 3);
});

test("messages and acks", () => {
	assert.deepEqual(aprsParse(pkt("Q1A", [], ":Q1ME-7   :Meet at 14{42")), { kind: "message", to: "Q1ME-7", text: "Meet at 14", id: "42" });
	assert.deepEqual(aprsParse(pkt("Q1A", [], ":Q1ME     :no id")), { kind: "message", to: "Q1ME", text: "no id", id: undefined });
	assert.deepEqual(aprsParse(pkt("Q1A", [], ":Q1ME-7   :ack42")), { kind: "ack", to: "Q1ME-7", id: "42", rejected: false });
	assert.equal(aprsParse(pkt("Q1A", [], ">status")).kind, "status");
});

test("distance, bearing and the radar's steps", () => {
	const r = rangeTo({ lat: 47.0412, lon: 23.6236 }, { lat: 46.7712, lon: 23.6236 });
	assert.ok(Math.abs(r.dist - 30020) < 100 && Math.abs(r.deg - 180) < 0.5);
	assert.equal(compass(r.deg), "S");
	assert.equal(radarRange(80), 100);
	assert.equal(radarRange(4400), 10000);
	assert.equal(radarRange(30000), 50000);
	assert.equal(radarRange(900000), 100000);
	assert.equal(distText(2500), "2.5 km");
	assert.equal(distText(30020), "30 km");
});

test("one stream: KISS frames and debug link replies apart", () => {
	const kiss = kissEncode(ax25Encode("Q1A", "APRS", [], "!4903.50N/07201.75W-"));
	const dl = frame(0x89, 0x61, Uint8Array.from([0, 1, 2, 3, 0xC0, 0xC0]));	// a reply holding FENDs
	const buf = Uint8Array.from([0x00, ...kiss, ...dl, 0x41, ...kiss.subarray(0, 10)]);
	const { frames, rest } = splitFrames(buf);
	assert.deepEqual(frames.map((f) => f.type), ["kiss", "dl"]);
	assert.equal(frames[1].seq, 0x61);
	assert.deepEqual([...rest], [...kiss.subarray(0, 10)]);	// an unfinished frame waits for its end
	const again = splitFrames(Uint8Array.from([...rest, ...kiss.subarray(10)]));
	assert.equal(again.frames.length, 1);
	assert.equal(ax25Decode(again.frames[0].data).src, "Q1A");
});

test("LiveLink: views and packets over one fake cable", async () => {
	const { LiveLink, VIEW_APRS } = await import("../static/js/live/stream.js");
	const { parseFrames } = await import("../static/js/flasher/link.js");
	const kiss = kissEncode(ax25Encode("Q1ABC-7", "APRDF0", ["WIDE1-1", "NOGATE"], "=/6`gzT$DN[  CLOC:7"));
	const s = {
		buf: new Uint8Array(0), closed: false, sent: [],
		push(b) { this.buf = Uint8Array.from([...this.buf, ...b]); },
		async write(data) {
			this.sent.push(data);
			const [req] = parseFrames(data);
			if (!req) return;
			const text = new TextEncoder().encode("aprs.call=Q1ME-7\naprs.pos_valid=1\naprs.lat=46.7712000\n");
			this.push(kiss);	// a packet arrives just before the reply
			this.push(frame(req.cmd | 0x80, req.seq, Uint8Array.from([0, 1, 0, 0, 0, 14, ...text])));
		},
	};
	const got = [];
	const link = new LiveLink(s, { onKiss: (k) => got.push(ax25Decode(k.data)) });
	const v = await link.view(VIEW_APRS);
	assert.equal(v["aprs.call"], "Q1ME-7");
	assert.equal(v["aprs.lat"], "46.7712000");
	await new Promise((r) => setTimeout(r, 50));
	assert.equal(got.length, 1);
	assert.equal(got[0].src, "Q1ABC-7");
	await link.stop();
});

test("Maidenhead, 16-point compass, symbols", async () => {
	const { maidenhead, compass16, symbolOf } = await import("../static/js/live/aprs.js");
	assert.equal(maidenhead(-34.6037, -58.3816), "GF05tj");
	assert.equal(maidenhead(46.7712, 23.6236), "KN16ts");
	assert.equal(compass16(157), "SSE");
	assert.equal(compass16(292), "WNW");
	assert.deepEqual(symbolOf("/>"), ["🚗", "Car"]);
	assert.deepEqual(symbolOf("/["), ["🚶", "Person"]);
	assert.deepEqual(symbolOf("\\Z"), ["📍", "Station"]);
});
