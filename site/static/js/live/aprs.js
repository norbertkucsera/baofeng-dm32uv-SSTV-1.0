// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS for the Live page: KISS framing (docs/spec/aprs.md 9), AX.25 UI frames, and the APRS formats the radio sends and
// shows: positions (plain and compressed), messages and acks, status, and the Locator's group tag (docs/spec/locator.md 1)

export const FEND = 0xC0, FESC = 0xDB, TFEND = 0xDC, TFESC = 0xDD;

// One KISS frame's bytes between two FENDs, escapes undone: {port, cmd, data}, or null for an empty or broken one
export function kissDecode(raw) {
	if (!raw.length) return null;
	const out = [];
	for (let i = 1; i < raw.length; i++) {
		const b = raw[i];
		if (b !== FESC) { out.push(b); continue; }
		const n = raw[++i];
		if (n === TFEND) out.push(FEND);
		else if (n === TFESC) out.push(FESC);
		else return null;
	}
	return { port: raw[0] >> 4, cmd: raw[0] & 0x0F, data: Uint8Array.from(out) };
}

// A KISS DATA frame for port, FENDs included
export function kissEncode(data, port = 0) {
	const out = [FEND, (port & 0x0F) << 4];
	for (const b of data) {
		if (b === FEND) out.push(FESC, TFEND);
		else if (b === FESC) out.push(FESC, TFESC);
		else out.push(b);
	}
	out.push(FEND);
	return Uint8Array.from(out);
}

function address(b, o) {
	let call = "";
	for (let i = 0; i < 6; i++) {
		const c = b[o + i] >> 1;
		if (c !== 0x20) call += String.fromCharCode(c);
	}
	const ssid = (b[o + 6] >> 1) & 0x0F;
	return { call: ssid ? `${call}-${ssid}` : call, h: !!(b[o + 6] & 0x80), last: !!(b[o + 6] & 0x01) };
}

// An AX.25 UI frame (no FCS): {src, dst, path: ["WIDE1-1*", ...], info}, or null for anything else
export function ax25Decode(b) {
	if (b.length < 16) return null;
	const addrs = [];
	let o = 0;
	for (;;) {
		if (o + 7 > b.length || addrs.length > 10) return null;
		const a = address(b, o);
		addrs.push(a);
		o += 7;
		if (a.last) break;
	}
	if (addrs.length < 2 || o + 2 > b.length || b[o] !== 0x03 || b[o + 1] !== 0xF0) return null;
	const path = addrs.slice(2).map((a) => (a.h ? `${a.call}*` : a.call));
	return { dst: addrs[0].call, src: addrs[1].call, path, info: new TextDecoder("latin1").decode(b.subarray(o + 2)) };
}

function encodeCall(text, last, h = false) {
	const [call, ssid = "0"] = text.toUpperCase().replace(/\*$/, "").split("-");
	const out = new Uint8Array(7);
	for (let i = 0; i < 6; i++) out[i] = (i < call.length ? call.charCodeAt(i) : 0x20) << 1;
	out[6] = 0x60 | ((Number(ssid) & 0x0F) << 1) | (last ? 1 : 0) | (h ? 0x80 : 0);
	return out;
}

// An AX.25 UI frame (no FCS) from src to dst over path, with info as text
export function ax25Encode(src, dst, path, info) {
	const parts = [encodeCall(dst, false), encodeCall(src, path.length === 0)];
	path.forEach((p, i) => parts.push(encodeCall(p, i === path.length - 1)));
	const body = new TextEncoder().encode(info);
	const out = new Uint8Array(parts.length * 7 + 2 + body.length);
	parts.forEach((p, i) => out.set(p, i * 7));
	out[parts.length * 7] = 0x03;
	out[parts.length * 7 + 1] = 0xF0;
	out.set(body, parts.length * 7 + 2);
	return out;
}

const b91 = (s) => [...s].reduce((v, c) => v * 91 + (c.charCodeAt(0) - 33), 0);

function plainPos(s) {
	const m = s.match(/^(\d{2})([\d ]{2}\.[\d ]{2})([NS])(.)(\d{3})([\d ]{2}\.[\d ]{2})([EW])(.)/);
	if (!m) return null;
	const min = (t) => Number(t.replace(/ /g, "0"));
	let lat = Number(m[1]) + min(m[2]) / 60, lon = Number(m[5]) + min(m[6]) / 60;
	if (m[3] === "S") lat = -lat;
	if (m[7] === "W") lon = -lon;
	return { lat, lon, symbol: m[4] + m[8], rest: s.slice(19) };
}

function compressedPos(s) {
	if (s.length < 13 || !/^[\/\\A-Za-j]/.test(s)) return null;
	const body = s.slice(1, 9);
	if (![...body].every((c) => c >= "!" && c <= "{")) return null;
	const lat = 90 - b91(s.slice(1, 5)) / 380926, lon = -180 + b91(s.slice(5, 9)) / 190463;
	const p = { lat, lon, symbol: s[0] + s[9], rest: s.slice(13) };
	const cs = s.slice(10, 12);
	if (cs[0] !== " " && s.charCodeAt(12) - 33 >= 0 && ((s.charCodeAt(12) - 33) & 0x18) !== 0x10 && cs[0] >= "!" && cs[0] <= "z") {
		p.course = (cs.charCodeAt(0) - 33) * 4;
		p.speedKmh = Math.round((1.08 ** (cs.charCodeAt(1) - 33) - 1) * 1.852);
	}
	return p;
}

// The Locator's group in a comment: "LOC:" and 1-99 at its start, or right after an altitude; 0 for none
// (aprs_loc_group, docs/spec/locator.md 1)
export function locGroup(comment) {
	const c = comment.replace(/^\/A=(?:\d{6}|-\d{5})/, "");
	const m = c.match(/^LOC:([1-9]\d?)(?!\d)/);
	return m ? Number(m[1]) : 0;
}

// What an APRS frame says: {kind: "position" | "message" | "ack" | "status" | "other", ...}
export function aprsParse(f) {
	const info = f.info;
	const dti = info[0];
	if (dti === "!" || dti === "=" || dti === "/" || dti === "@") {
		const s = dti === "/" || dti === "@" ? info.slice(8) : info.slice(1);
		const p = plainPos(s) || compressedPos(s);
		if (p) {
			const alt = p.rest.match(/\/A=(-?\d{5,6})/);
			return { kind: "position", lat: p.lat, lon: p.lon, symbol: p.symbol, course: p.course, speedKmh: p.speedKmh,
				altM: alt ? Math.round(Number(alt[1]) * 0.3048) : undefined, comment: p.rest.trim(), group: locGroup(p.rest) };
		}
	}
	if (dti === ":" && info.length >= 11 && info[10] === ":") {
		const to = info.slice(1, 10).trim();
		const body = info.slice(11);
		const ack = body.match(/^(ack|rej)([A-Za-z0-9]{1,5})\s*$/);
		if (ack) return { kind: "ack", to, id: ack[2], rejected: ack[1] === "rej" };
		const m = body.match(/^(.*?)(?:\{([A-Za-z0-9]{1,5})(?:\}.*)?)?$/s);
		return { kind: "message", to, text: m[1], id: m[2] };
	}
	if (dti === ">") return { kind: "status", text: info.slice(1) };
	return { kind: "other" };
}

const RAD = Math.PI / 180;
// Great-circle distance (m) and initial bearing (degrees from true north) from a to b
export function rangeTo(a, b) {
	const dLat = (b.lat - a.lat) * RAD, dLon = (b.lon - a.lon) * RAD;
	const h = Math.sin(dLat / 2) ** 2 + Math.cos(a.lat * RAD) * Math.cos(b.lat * RAD) * Math.sin(dLon / 2) ** 2;
	const dist = 2 * 6371000 * Math.asin(Math.min(1, Math.sqrt(h)));
	const y = Math.sin(dLon) * Math.cos(b.lat * RAD);
	const x = Math.cos(a.lat * RAD) * Math.sin(b.lat * RAD) - Math.sin(a.lat * RAD) * Math.cos(b.lat * RAD) * Math.cos(dLon);
	return { dist, deg: (Math.atan2(y, x) / RAD + 360) % 360 };
}

// The radar's outer ring for the farthest member, as on the radio (ui_radar_range_m): 15 % beyond it, up to 100 km
export const RANGES = [100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000, 100000];
export function radarRange(far) {
	const want = far + far / 7;
	return RANGES.find((r) => r >= want) || RANGES[RANGES.length - 1];
}

export function distText(m) {
	if (m < 1000) return `${Math.round(m)} m`;
	return m < 10000 ? `${(m / 1000).toFixed(1)} km` : `${Math.round(m / 1000)} km`;
}

const POINTS = ["N", "NE", "E", "SE", "S", "SW", "W", "NW"];
export const compass = (deg) => POINTS[Math.round(deg / 45) % 8];

// "QQ1ABC-7" -> "QQ1ABC": the callsign shown on the radar, without its SSID
export const baseCall = (c) => c.replace(/-\d+$/, "");

const POINTS16 = ["N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE", "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"];
export const compass16 = (deg) => POINTS16[Math.round(deg / 22.5) % 16];

// The Maidenhead locator (6 characters) of a position
export function maidenhead(lat, lon) {
	const x = lon + 180, y = lat + 90;
	const A = "ABCDEFGHIJKLMNOPQRSTUVWX";
	return A[Math.floor(x / 20)] + A[Math.floor(y / 10)] + Math.floor((x % 20) / 2) + Math.floor(y % 10) +
		A[Math.floor((x % 2) * 12)].toLowerCase() + A[Math.floor((y % 1) * 24)].toLowerCase();
}

// What an APRS symbol (table + code) stands for, for the station list and the map: [picture, name]. The primary
// table's common ones; anything else is a plain station
const SYMBOLS = {
	">": ["🚗", "Car"], "[": ["🚶", "Person"], "-": ["🏠", "House"], "k": ["🚚", "Truck"], "u": ["🚚", "Truck"],
	"v": ["🚐", "Van"], "j": ["🚙", "Jeep"], "b": ["🚲", "Bicycle"], "<": ["🏍️", "Motorcycle"], "Y": ["⛵", "Yacht"],
	"s": ["🚤", "Boat"], "'": ["✈️", "Aircraft"], "^": ["✈️", "Aircraft"], "X": ["🚁", "Helicopter"], "O": ["🎈", "Balloon"],
	"#": ["📡", "Digipeater"], "&": ["📡", "Gateway"], "r": ["📡", "Repeater"], "_": ["🌦️", "Weather"], "W": ["🌦️", "Weather"],
	"a": ["🚑", "Ambulance"], "f": ["🚒", "Fire truck"], "h": ["🏥", "Hospital"], "n": ["⛺", "Camp"], ";": ["⛺", "Camp"],
	"/": ["📍", "Station"], "l": ["💻", "Laptop"], "$": ["📞", "Phone"], "y": ["🏠", "House with Yagi"], "R": ["🚙", "RV"],
};
export function symbolOf(sym = "") {
	const code = sym[1];
	if (sym[0] === "/" || sym[0] === "\\") return SYMBOLS[code] || ["📍", "Station"];
	return code === "#" || code === "&" ? SYMBOLS[code] : ["📍", "Station"];	// an overlay: the code's meaning
}
