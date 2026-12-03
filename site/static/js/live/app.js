// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Live page: a radio on the programming cable as the laptop's APRS station. What the radio decodes arrives as KISS
// frames (Tools > APRS > KISS on USB, turned on while the page is connected and put back after); the radio's callsign,
// position, channel, Locator settings and the state of the message it is sending come from debug link views, and a
// message typed here is sent by the radio itself (debug link APRS MESSAGE), with its acks and retries and, to a
// member of the Locator's group, on the group's frequency (docs/spec/locator.md 3). Three tabs: messages as
// conversations, a radar map of the stations heard, and every packet. Demo shows the page with made-up stations.

import { SerialStream, serialApi, serialSupported, CABLES, RFOUNDRY_USB } from "../flasher/link.js";
import { LiveLink, VIEW_APRS, VIEW_APRS_SET, VIEW_CORE, APRS_FIELD } from "./stream.js";
import { ax25Decode, ax25Encode, aprsParse, rangeTo, radarRange, RANGES, compass16, maidenhead, symbolOf } from "./aprs.js";

const STALE_MS = 15 * 60 * 1000;	// a position older than this is dimmed, as on the radio
const POLL_MS = 3000;
const MAX_TRAFFIC = 300, MAX_MESSAGES = 500, MAX_TRACK = 200;
const MSG_MAX = 67;	// APRS message text (APRS_MSG_TEXT_MAX)
const DL_BUSY = 5;	// the radio is still sending the previous message
const WINDOWS = [[15 * 60e3, "15 min"], [60 * 60e3, "1 hour"], [6 * 3600e3, "6 hours"], [24 * 3600e3, "24 hours"], [0, "All"]];
const QUICK_DEFAULT = ["CQ", "QTH?", "QSL", "73", "QRV", "On my way", "OK", "Need help", "My position", "de {call}"];

const CSS = `
.live{max-width:1180px;margin:0 auto;padding:12px 16px 24px;font:15px/1.45 var(--font-sans);color:var(--text)}
.live .top{display:flex;flex-wrap:wrap;gap:.5rem;align-items:center;margin-bottom:.5rem}
.live .top h2{margin:0 .75rem 0 0;font-size:1.35rem}
.live .conn{display:flex;gap:.5rem;align-items:center;margin-left:auto}
.live .dot{width:.6rem;height:.6rem;border-radius:50%;background:var(--faint)}
.live .dot.on{background:var(--ok)}
.live .dot.demo{background:var(--warn)}
.live.in-shell{max-width:none;padding:14px 20px 24px}
.live.in-shell .chat{height:calc(100vh - 230px);min-height:420px}
.live .status{padding:.5rem .75rem;border-radius:var(--radius-sm);background:var(--surface);border:1px solid var(--border);margin-bottom:.75rem;font-size:var(--text-sm)}
.live .warn{color:var(--warn)} .live .bad{color:var(--bad)} .live .muted{color:var(--muted)}
.live .tabs{display:flex;gap:.25rem;border-bottom:1px solid var(--border);margin-bottom:.75rem}
.live .tabs button{background:none;border:0;border-bottom:3px solid transparent;padding:.5rem .9rem;font:inherit;color:var(--muted);cursor:pointer}
.live .tabs button.on{color:var(--text);border-bottom-color:var(--accent);font-weight:600}
.live .n{display:inline-block;min-width:1.3em;margin-left:.3rem;padding:0 .35em;border-radius:1em;background:var(--accent-soft);color:var(--accent);font-size:var(--text-xs);text-align:center}
.live button.link{background:none;border:0;color:var(--link);font:inherit;cursor:pointer;padding:.2rem .35rem}
.live table{width:100%;border-collapse:collapse;font-size:var(--text-sm)}
.live th,.live td{text-align:left;padding:.35rem .5rem;border-bottom:1px solid var(--border);vertical-align:top}
.live th{color:var(--muted);font-weight:500}
.live .mono{font-family:var(--font-mono);font-size:.8rem;word-break:break-all}
.live .empty{color:var(--muted);padding:1.5rem;text-align:center}
/* messages */
.live .chat{display:grid;grid-template-columns:260px 1fr;border:1px solid var(--border);border-radius:var(--radius);background:var(--surface);height:min(70vh,640px);overflow:hidden}
@media (max-width:760px){.live .chat{grid-template-columns:1fr;height:auto}.live .chat .threads{max-height:180px}}
.live .threads{border-right:1px solid var(--border);overflow:auto}
.live .threads .new{display:flex;gap:.35rem;padding:.5rem;border-bottom:1px solid var(--border)}
.live .threads .new input{flex:1;min-width:0;text-transform:uppercase}
.live .thread{display:block;width:100%;text-align:left;background:none;border:0;border-bottom:1px solid var(--border);padding:.55rem .75rem;font:inherit;color:inherit;cursor:pointer}
.live .thread.on{background:var(--accent-soft)}
.live .thread b{display:flex;justify-content:space-between;gap:.5rem}
.live .thread small{display:block;color:var(--muted);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.live .conv{display:flex;flex-direction:column;min-width:0;min-height:0}
.live .conv header{display:flex;align-items:center;gap:.75rem;padding:.6rem .9rem;border-bottom:1px solid var(--border)}
.live .conv header h3{margin:0;font-size:1.15rem}
.live .conv header small{color:var(--muted)}
.live .msgs{flex:1;overflow:auto;padding:.5rem .9rem}
.live .day{text-align:center;color:var(--muted);font-size:var(--text-sm);margin:.75rem 0 .25rem}
.live .msg{display:flex;flex-direction:column;align-items:flex-start;margin:.4rem 0}
.live .msg.mine{align-items:flex-end}
.live .bubble{max-width:75%;padding:.45rem .75rem;border-radius:12px;background:var(--code-bg);white-space:pre-wrap;word-break:break-word}
.live .msg.mine .bubble{background:var(--accent);color:var(--accent-text)}
.live .meta{display:flex;gap:.5rem;align-items:center;font-size:var(--text-xs);color:var(--muted);margin-top:.15rem}
.live .meta button{background:none;border:0;color:var(--faint);cursor:pointer;font-size:.9rem;padding:0 .2rem}
.live .meta button:hover{color:var(--bad)}
.live .quick{display:flex;flex-wrap:wrap;gap:.15rem .35rem;align-items:center;padding:.35rem .6rem;border-top:1px solid var(--border)}
.live .quick button.chip{background:none;border:0;color:var(--link);font:inherit;font-size:var(--text-sm);cursor:pointer;padding:.15rem .35rem;border-radius:6px}
.live .quick button.chip:hover{background:var(--info-soft)}
.live .quick .sp{flex:1}
.live .quick textarea{width:100%;min-height:6rem;font:inherit}
.live .compose{display:flex;gap:.5rem;align-items:center;padding:.5rem .6rem;border-top:1px solid var(--border)}
.live input,.live select,.live textarea{font:inherit;padding:.4rem .55rem;border:1px solid var(--border);border-radius:var(--radius-sm);background:var(--bg);color:var(--text)}
.live .compose input{flex:1;min-width:0}
.live .count{font-size:var(--text-sm);color:var(--muted);min-width:3.2rem;text-align:right}
.live .note{color:var(--muted);font-size:var(--text-sm);margin:.5rem 0 0}
/* map */
.live .maphead{display:flex;flex-wrap:wrap;gap:.5rem 1rem;align-items:center;margin-bottom:.5rem}
.live .maphead .pos{font-size:1.05rem;font-weight:600}
.live .ctrls{display:flex;flex-wrap:wrap;gap:.35rem .9rem;align-items:center;padding:.4rem .6rem;border:1px solid var(--border);border-radius:var(--radius);background:var(--surface);margin-bottom:.6rem;font-size:var(--text-sm)}
.live .ctrls .zoom{display:flex;align-items:center;gap:.25rem}
.live .ctrls .zoom b{min-width:7.5rem;text-align:center;color:var(--link)}
.live .seg button{background:none;border:0;border-bottom:2px solid transparent;font:inherit;color:var(--muted);padding:.2rem .45rem;cursor:pointer}
.live .seg button.on{color:var(--text);border-bottom-color:var(--accent)}
.live .mapgrid{display:flex;flex-wrap:wrap;gap:1rem;align-items:flex-start}
.live .mapgrid canvas{flex:1 1 340px;max-width:560px;min-width:0}
.live .mapgrid .stations{flex:1 1 300px;min-width:0}
.live canvas{width:100%;aspect-ratio:1;background:var(--surface);border:1px solid var(--border);border-radius:var(--radius);touch-action:none}
.live .stations h4{margin:.25rem 0 .4rem;font-size:var(--text-sm);letter-spacing:.06em;color:var(--muted)}
.live .st{display:flex;justify-content:space-between;gap:.75rem;padding:.55rem .25rem;border-bottom:1px solid var(--border)}
.live .st.old{opacity:.5}
.live .st b{font-size:1.02rem}
.live .st small{display:block;color:var(--muted)}
.live .st .r{text-align:right;white-space:nowrap;font-size:var(--text-sm);color:var(--muted)}
.live .tag{display:inline-block;margin-left:.35rem;padding:0 .4em;border-radius:1em;background:var(--ok-soft);color:var(--ok);font-size:var(--text-xs);vertical-align:middle}
.live a{color:var(--link)}
`;

// --- small helpers

const el = (tag, attrs = {}, ...kids) => {
	const e = document.createElement(tag);
	for (const [k, v] of Object.entries(attrs)) {
		if (k === "class") e.className = v;
		else if (k === "value") e.value = v;
		else if (k.startsWith("on")) e.addEventListener(k.slice(2), v);
		else if (v !== undefined && v !== null && v !== false) e.setAttribute(k, v === true ? "" : v);
	}
	for (const k of kids.flat()) if (k !== null && k !== undefined && k !== false) e.append(k instanceof Node ? k : String(k));
	return e;
};
const agoText = (ms) => {
	const s = Math.max(0, Math.round(ms / 1000));
	if (s < 60) return `${s} s ago`;
	if (s < 3600) return `${Math.floor(s / 60)} min ago`;
	if (s < 86400) return `${Math.floor(s / 3600)} h ago`;
	return `${Math.floor(s / 86400)} d ago`;
};
const ago = (t) => el("span", { "data-t": t }, agoText(Date.now() - t));	// kept current by the tick, no redraw
const clock = (t) => new Date(t).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
const dayText = (t) => new Date(t).toLocaleDateString([], { weekday: "long", month: "long", day: "numeric" });
const mhz = (hz) => (Number(hz) / 1e6).toFixed(4).replace(/0{1,2}$/, "");
const store = {
	get(k, d) { try { const v = localStorage.getItem("rfoundry-live-" + k); return v === null ? d : JSON.parse(v); } catch { return d; } },
	set(k, v) { try { localStorage.setItem("rfoundry-live-" + k, JSON.stringify(v)); } catch { /* private window */ } },
};
const distText = (m, unit) => {
	if (unit === "mi") {
		const mi = m / 1609.344;
		return mi < 0.1 ? `${Math.round(m * 3.28084)} ft` : `${mi < 10 ? mi.toFixed(1) : Math.round(mi)} mi`;
	}
	return m < 1000 ? `${Math.round(m)} m` : `${m < 10000 ? (m / 1000).toFixed(1) : Math.round(m / 1000)} km`;
};
const ringText = (m, unit) => distText(m, unit).replace(/\.0 /, " ");

// --- state

const emptyMe = () => ({ call: "", pos: null, rxHz: 0, listening: false, rxBuilt: false, kissWas: null,
	loc: { on: false, active: false, group: 0, hz: 0 }, msg: { pending: false, acked: false, tries: 0, loc: false } });
const state = {
	link: null, stream: null, timer: 0,
	demo: null,
	me: emptyMe(),
	stations: new Map(),	// call -> {call, last, count, pos, track: [{lat, lon, t}], symbol, group, comment, speedKmh}
	messages: store.get("messages", []),	// {key, t, from, to, text, msgno, mine, state, via}
	traffic: [],
	outgoing: null,	// the message the radio is sending now (one at a time)
	tab: store.get("tab", "messages"),
	chat: store.get("chat", ""),
	read: store.get("read", {}),	// call -> time the conversation was last open
	draft: "",
	newTo: "",
	editQuick: false,
	quick: store.get("quick", QUICK_DEFAULT),
	zoom: store.get("zoom", 0),	// 0 auto, else the range in m
	unit: store.get("unit", "km"),
	window: store.get("window", 24 * 3600e3),
	paths: store.get("paths", true),
	scope: store.get("scope", "all"),	// all | group
	error: "",
	toast: "",
};
const saveMessages = () => store.set("messages", state.messages.slice(-MAX_MESSAGES));
const isMe = (call) => !!state.me.call && call === state.me.call;
const otherOf = (m) => (m.mine ? m.to : m.from);

// --- what arrives

function heard(f, t = Date.now()) {
	const p = aprsParse(f);
	state.traffic.unshift({ t, src: f.src, dst: f.dst, path: f.path, info: f.info, kind: p.kind });
	if (state.traffic.length > MAX_TRAFFIC) state.traffic.length = MAX_TRAFFIC;
	if (isMe(f.src)) return render();	// our own packet, digipeated back
	const s = state.stations.get(f.src) || { call: f.src, last: 0, count: 0, pos: null, track: [] };
	s.last = t;
	s.count++;
	if (p.kind === "position") {
		s.pos = { lat: p.lat, lon: p.lon, t };
		s.symbol = p.symbol;
		s.group = p.group;
		s.comment = p.comment;
		s.speedKmh = p.speedKmh;
		const last = s.track[s.track.length - 1];
		if (!last || last.lat !== p.lat || last.lon !== p.lon) s.track.push({ lat: p.lat, lon: p.lon, t });
		if (s.track.length > MAX_TRACK) s.track.shift();
	}
	state.stations.set(f.src, s);
	if (p.kind === "message" && (!state.me.call || isMe(p.to))) {
		const dup = state.messages.find((m) => !m.mine && m.from === f.src && m.msgno && m.msgno === p.id && m.text === p.text);
		if (!dup) {
			state.messages.push({ key: `${t}-${Math.random()}`, t, from: f.src, to: p.to, text: p.text, msgno: p.id });
			saveMessages();
		}
	}
	render();
}

function onKiss(k) {
	if (k.cmd !== 0) return;	// DATA only (SetHardware 'G' lines are the iGate's)
	const f = ax25Decode(k.data);
	if (f) heard(f);
}

// --- the radio

async function poll() {
	const link = state.link;
	if (!link) return;
	const before = JSON.stringify(state.me);
	try {
		const a = await link.view(VIEW_APRS);
		const s = await link.view(VIEW_APRS_SET);
		const c = await link.view(VIEW_CORE, "ch.rx_hz").catch(() => ({}));
		const me = state.me;
		me.call = a["aprs.call"] || "";
		me.listening = a["aprs.rx_listening"] === "1";
		me.rxBuilt = a["aprs.rx_built"] === "1";
		me.pos = a["aprs.pos_valid"] === "1" ? { lat: Number(a["aprs.lat"]), lon: Number(a["aprs.lon"]) } : null;
		me.msg = { pending: a["aprs.msg_pending"] === "1", acked: a["aprs.msg_acked"] === "1", tries: Number(a["aprs.msg_tries"] || 0), loc: a["aprs.msg_loc"] === "1" };
		me.loc = { on: s["set.loc_on"] === "1", active: s["set.loc_active"] === "1", group: Number(s["set.loc_group"] || 0), hz: Number(s["set.loc_freq_hz"] || 0), known: "set.loc_on" in s };
		me.rxHz = Number(c["ch.rx_hz"] || 0);
		state.error = "";
		trackOutgoing();
	} catch (e) {
		state.error = `The radio stopped answering (${e.message}).`;
		if (state.stream?.lost) await disconnect();
	}
	if (JSON.stringify(state.me) !== before || state.error) render();
}

// The message the radio is sending: its state from the radio's view. The view may still show the previous state for a
// moment after the request, so "done" counts only once the message was seen pending, or 15 s on
function trackOutgoing() {
	const o = state.outgoing;
	if (!o) return;
	const m = state.me.msg;
	if (m.pending) {
		o.seen = true;
		o.state = m.tries > 1 ? `sent ${m.tries}×` : m.tries ? "sent" : "sending";
		o.via = m.loc ? "group" : "aprs";
	} else if (o.seen || Date.now() - o.t > 15000) {
		o.state = m.acked ? "delivered" : "not confirmed";
		state.outgoing = null;
	}
	saveMessages();
}

async function connect() {
	if (!serialSupported()) {
		state.error = "This browser has no Web Serial: use Chrome or Edge on a computer.";
		return render();
	}
	stopDemo();
	try {
		const port = await serialApi().requestPort({ filters: [RFOUNDRY_USB, ...CABLES] });
		state.stream = await SerialStream.open(port);
		state.link = new LiveLink(state.stream, { onKiss });
		const set = await state.link.view(VIEW_APRS_SET);
		if (set["aprs.built"] !== "1") throw new Error("this firmware has no APRS");
		state.me.kissWas = set["set.aprs_kiss"] === "1";
		if (!state.me.kissWas) await state.link.aprsSet(APRS_FIELD.kiss, 1);
		state.error = "";
		await poll();
		state.timer = setInterval(poll, POLL_MS);
	} catch (e) {
		if (e?.name === "NotFoundError") return;	// the chooser closed with nothing picked
		state.error = `Could not connect: ${e.message || e}. Is RadioFoundry running on the radio and the cable in?`;
		await disconnect();
	}
	render();
}

async function disconnect() {
	clearInterval(state.timer);
	const { link, stream } = state;
	state.link = null;
	state.stream = null;
	if (link && state.me.kissWas === false) await link.aprsSet(APRS_FIELD.kiss, 0).catch(() => {});	// as it was
	await link?.stop().catch(() => {});
	await stream?.close().catch(() => {});
	render();
}

function toast(text) {
	state.toast = text;
	render();
	setTimeout(() => { if (state.toast === text) { state.toast = ""; render(); } }, 6000);
}

async function send(to, text) {
	to = to.trim().toUpperCase();
	text = text.trim();
	if (!to || !text) return;
	if (!/^[A-Z0-9]{1,6}(-\d{1,2})?$/.test(to)) return toast(`"${to}" is not a callsign.`);
	if (state.outgoing) return toast("The radio is still sending the last message: it waits for the answer (up to a few minutes).");
	const msg = { key: `${Date.now()}-${Math.random()}`, t: Date.now(), from: state.me.call || "me", to, text, mine: true, state: "sending" };
	if (state.demo) {
		state.messages.push(msg);
		state.outgoing = msg;
		const member = state.stations.get(to)?.group;
		msg.via = member ? "group" : "aprs";
		setTimeout(() => { msg.state = "sent"; render(); }, 800);
		setTimeout(() => { msg.state = "delivered"; state.outgoing = null; saveMessages(); render(); }, 2500);
	} else {
		if (!state.link) return toast("Connect the radio first.");
		try {
			await state.link.aprsMessage(to, text);
		} catch (e) {
			return toast(e.status === DL_BUSY ? "The radio is still sending its last message: try again when it is answered or given up."
				: `The radio didn't take the message (${e.message}). It needs a callsign, and an APRS or Locator frequency it can send on.`);
		}
		state.messages.push(msg);
		state.outgoing = msg;
	}
	state.draft = "";
	state.chat = to;
	store.set("chat", to);
	saveMessages();
	render();
}

// --- demo: members of group 7 around a town, walking, a message now and then

function startDemo() {
	if (state.link) return;
	const home = { lat: 46.7712, lon: 23.6236 };
	state.me = { ...emptyMe(), call: "Q1ME-7", pos: home, rxHz: 145350000, listening: true, rxBuilt: true, kissWas: true,
		loc: { on: true, active: true, group: 7, hz: 145350000, known: true } };
	const walkers = [
		{ call: "Q1ABC-7", sym: "/[", lat: 46.7712 - 0.03, lon: 23.6236, dlat: 0.0006, dlon: 0.0002, tag: "LOC:7" },
		{ call: "Q1XYZ-9", sym: "/>", lat: 46.80, lon: 23.66, dlat: -0.0004, dlon: 0.0009, tag: "LOC:7" },
		{ call: "Q1QQ-7", sym: "/-", lat: 46.7712, lon: 23.6236 - 0.06, dlat: 0, dlon: 0, tag: "LOC:7" },
		{ call: "Q1DIG-10", sym: "/#", lat: 46.70, lon: 23.70, dlat: 0, dlon: 0, tag: "Hill digi" },
	];
	const b91 = (v, n) => { let s = ""; for (let i = 0; i < n; i++) { s = String.fromCharCode(33 + (v % 91)) + s; v = Math.floor(v / 91); } return s; };
	let n = 0;
	const tick = () => {
		const w = walkers[n % walkers.length];
		w.lat += w.dlat;
		w.lon += w.dlon;
		const info = `=${w.sym[0]}${b91(Math.round(380926 * (90 - w.lat)), 4)}${b91(Math.round(190463 * (180 + w.lon)), 4)}${w.sym[1]}  C${w.tag}`;
		heard(ax25Decode(ax25Encode(w.call, "APRDF0", ["WIDE1-1", "NOGATE"], info)));
		if (n === 6) heard(ax25Decode(ax25Encode("Q1ABC-7", "APRDF0", ["WIDE1-1", "NOGATE"], ":Q1ME-7   :Hi! Do you copy? I'm at the bridge{1")));
		if (n === 9) heard(ax25Decode(ax25Encode("Q1XYZ-9", "APRDF0", ["WIDE1-1", "NOGATE"], ":Q1ME-7   :QSL 73{7")));
		n++;
	};
	for (let i = 0; i < 12; i++) tick();
	state.demo = setInterval(tick, 2500);
	render();
}

function stopDemo() {
	if (!state.demo) return;
	clearInterval(state.demo);
	state.demo = null;
	state.stations.clear();
	state.traffic.length = 0;
	state.messages = store.get("messages", []);
	state.outgoing = null;
	state.me = emptyMe();
}

// --- status

function statusLine() {
	if (state.demo) return el("div", { class: "status" }, el("b", {}, "Demo"), ": made-up stations, no radio. Messages you send here go nowhere.");
	if (!state.link) return el("div", { class: "status" }, state.error ? el("span", { class: "bad" }, state.error)
		: "Not connected. Plug in the programming cable, switch the radio on, then Connect radio. Chrome or Edge.");
	const m = state.me;
	const bits = [el("b", {}, m.call || el("span", { class: "bad" }, "no callsign")), " · channel ", m.rxHz ? `${mhz(m.rxHz)} MHz` : "?", " · "];
	if (m.loc.active) bits.push(`Locator group ${m.loc.group} on ${mhz(m.loc.hz)} MHz · `);
	if (!m.rxBuilt) bits.push(el("span", { class: "bad" }, "this firmware can't receive APRS"));
	else if (m.loc.active && m.rxHz && m.rxHz !== m.loc.hz) bits.push(el("span", { class: "warn" }, `tune the radio to ${mhz(m.loc.hz)} MHz to hear the group`));
	else bits.push(m.listening ? "receiving" : el("span", { class: "warn" }, "not receiving: tune the channel to the APRS or the group's frequency"));
	if (!m.pos) bits.push(" · ", el("span", { class: "warn" }, "no position"));
	if (m.loc.known === false) bits.push(el("div", { class: "muted" }, "This firmware is older than YO5-2026-12-03-4: messages from here go on the APRS frequency, not the group's."));
	if (state.error) bits.push(el("div", { class: "bad" }, state.error));
	return el("div", { class: "status" }, ...bits);
}

// --- messages

function threads() {
	const by = new Map();
	for (const m of state.messages) {
		const k = otherOf(m);
		const t = by.get(k) || { call: k, last: 0, text: "", unread: 0 };
		if (m.t >= t.last) { t.last = m.t; t.text = (m.mine ? "You: " : "") + m.text; }
		if (!m.mine && m.t > (state.read[k] || 0) && k !== state.chat) t.unread++;
		by.set(k, t);
	}
	return [...by.values()].sort((a, b) => b.last - a.last);
}

function quickText(q) {
	if (q === "My position") return state.me.pos ? `My position: ${state.me.pos.lat.toFixed(5)} ${state.me.pos.lon.toFixed(5)} ${maidenhead(state.me.pos.lat, state.me.pos.lon)}` : "";
	return q.replace("{call}", state.me.call ? state.me.call.replace(/-\d+$/, "") : "");
}

function messagesTab() {
	const list = threads();
	if (!state.chat && list.length) state.chat = list[0].call;
	const open = (call) => { state.chat = call; store.set("chat", call); state.read[call] = Date.now(); store.set("read", state.read); render(); };
	const newForm = el("form", { class: "new", onsubmit: (e) => { e.preventDefault(); const c = state.newTo.trim().toUpperCase(); if (c) { state.newTo = ""; open(c); } } },
		el("input", { placeholder: "New: callsign", value: state.newTo, "data-keep": "newTo", oninput: (e) => { state.newTo = e.target.value; } }),
		el("button", { class: "btn btn-quiet" }, "Open"));
	const side = el("div", { class: "threads" }, newForm,
		list.length ? list.map((t) => el("button", { class: `thread${t.call === state.chat ? " on" : ""}`, onclick: () => open(t.call) },
			el("b", {}, el("span", {}, t.call, t.unread ? el("span", { class: "n" }, t.unread) : null), el("small", {}, clock(t.last))),
			el("small", {}, t.text)))
			: el("div", { class: "empty" }, "No messages yet."));
	return el("div", {}, el("div", { class: "chat" }, side, conversation(state.chat)),
		el("p", { class: "note" }, "The radio sends the message itself and waits for the answer. To a member heard on the Locator's group frequency it goes there and stays off the internet; to anyone else it goes on the APRS frequency."));
}

function conversation(call) {
	if (!call) return el("div", { class: "conv" }, el("div", { class: "empty" }, "Pick a conversation, or open a new one with a callsign."));
	state.read[call] = Date.now();
	const st = state.stations.get(call);
	const member = st?.group && state.me.loc.active && st.group === state.me.loc.group;
	const head = el("header", {}, el("div", {}, el("h3", {}, call, member ? el("span", { class: "tag" }, `group ${st.group}`) : null),
		el("small", {}, st ? ["Last heard ", ago(st.last), st.pos && state.me.pos ? ` · ${distText(rangeTo(state.me.pos, st.pos).dist, state.unit)} ${compass16(rangeTo(state.me.pos, st.pos).deg)}` : ""] : "Not heard yet")));
	const msgs = state.messages.filter((m) => otherOf(m) === call);
	const body = el("div", { class: "msgs" });
	let day = "";
	for (const m of msgs) {
		const d = dayText(m.t);
		if (d !== day) { day = d; body.append(el("div", { class: "day" }, d)); }
		const del = el("button", { title: "Delete from this page", onclick: () => { state.messages = state.messages.filter((x) => x !== m); saveMessages(); render(); } }, "🗑");
		const stateText = m.mine ? ` · ${m.state}${m.via === "group" ? " on the group frequency" : m.via === "aprs" ? " on APRS" : ""}` : "";
		body.append(el("div", { class: `msg${m.mine ? " mine" : ""}` }, el("div", { class: "bubble" }, m.text),
			el("div", { class: "meta" }, `${clock(m.t)}${stateText}`, del)));
	}
	if (!msgs.length) body.append(el("div", { class: "empty" }, `No messages with ${call} yet.`));
	requestAnimationFrame(() => { body.scrollTop = body.scrollHeight; });
	const quick = state.editQuick
		? el("div", { class: "quick" }, el("textarea", { "data-keep": "quickEdit" }, state.quick.join("\n")),
			el("button", { class: "btn", onclick: (e) => { state.quick = e.target.parentNode.querySelector("textarea").value.split("\n").map((s) => s.trim()).filter(Boolean); store.set("quick", state.quick); state.editQuick = false; render(); } }, "Save"),
			el("button", { class: "link", onclick: () => { state.quick = QUICK_DEFAULT; store.set("quick", state.quick); state.editQuick = false; render(); } }, "Defaults"),
			el("span", { class: "muted" }, "One per line. {call} is your callsign; \"My position\" adds where you are."))
		: el("div", { class: "quick" }, state.quick.map((q) => el("button", { class: "chip", onclick: () => {
			const t = quickText(q);
			if (!t) return toast("The radio has no position yet.");
			state.draft = (state.draft ? `${state.draft} ` : "") + t;
			state.draft = state.draft.slice(0, MSG_MAX);
			render();
			document.querySelector('[data-keep="draft"]')?.focus();
		} }, q.replace("{call}", state.me.call || "CALL"))), el("span", { class: "sp" }), el("button", { class: "link", onclick: () => { state.editQuick = true; render(); } }, "Edit"));
	const count = el("span", { class: "count" }, `${state.draft.length}/${MSG_MAX}`);
	const can = !!(state.link || state.demo);
	const compose = el("form", { class: "compose", onsubmit: (e) => { e.preventDefault(); send(call, state.draft); } },
		el("input", { placeholder: can ? "Type a message" : "Connect the radio to send", maxlength: MSG_MAX, value: state.draft, "data-keep": "draft", disabled: !can,
			oninput: (e) => { state.draft = e.target.value.replace(/[^\x20-\x7e]/g, ""); if (state.draft !== e.target.value) e.target.value = state.draft; count.textContent = `${state.draft.length}/${MSG_MAX}`; } }),
		count, el("button", { class: "btn btn-primary", disabled: !can || !!state.outgoing }, "Send"));
	return el("div", { class: "conv" }, head, body, quick, compose);
}

// --- map

function visibleStations() {
	const now = Date.now();
	return [...state.stations.values()]
		.filter((s) => s.pos && (!state.window || now - s.last <= state.window))
		.filter((s) => state.scope !== "group" || (s.group && s.group === state.me.loc.group))
		.map((s) => ({ ...s, range: state.me.pos ? rangeTo(state.me.pos, s.pos) : null, old: now - s.pos.t > STALE_MS }))
		.sort((a, b) => b.last - a.last);
}

function drawRadar(cv, list, range) {
	const css = getComputedStyle(document.body);
	const color = (v, d) => css.getPropertyValue(v).trim() || d;
	const fg = color("--text", "#222"), muted = color("--muted", "#666"), border = color("--border", "#ccc"), accent = color("--accent", "#c50"), link = color("--link", "#36c"), ok = color("--ok", "#1a7");
	const size = Math.round((cv.clientWidth || 480) * (window.devicePixelRatio || 1));
	cv.width = cv.height = size;
	const g = cv.getContext("2d");
	const k = Math.max(size / 480, 0.9 * (window.devicePixelRatio || 1));	// text stays readable on a small radar
	const c = size / 2, r = c - 36 * k;
	g.clearRect(0, 0, size, size);
	g.textBaseline = "middle";
	if (!state.me.pos) {
		g.fillStyle = muted;
		g.font = `${14 * k}px system-ui, sans-serif`;
		g.textAlign = "center";
		g.fillText(state.link || state.demo ? "The radio has no position yet" : "Connect the radio, or try Demo", c, c);
		return;
	}
	// rings, cross hairs, labels on the north-east diagonal
	g.strokeStyle = border;
	g.lineWidth = 1.2 * k;
	g.beginPath();
	g.moveTo(c - r, c); g.lineTo(c + r, c); g.moveTo(c, c - r); g.lineTo(c, c + r);
	g.stroke();
	g.font = `${12 * k}px system-ui, sans-serif`;
	g.textAlign = "left";
	for (const f of [0.25, 0.5, 0.75, 1]) {
		g.beginPath();
		g.arc(c, c, r * f, 0, 2 * Math.PI);
		g.stroke();
		g.fillStyle = muted;
		g.fillText(ringText(range * f, state.unit), c + r * f * 0.72 + 4 * k, c - r * f * 0.72 - 6 * k);
	}
	g.fillStyle = accent;
	g.font = `bold ${16 * k}px system-ui, sans-serif`;
	g.textAlign = "center";
	g.fillText("N", c, c - r - 18 * k);
	const xy = (p) => {
		const q = rangeTo(state.me.pos, p);
		const d = Math.min(q.dist / range, 1) * r;
		return [c + d * Math.sin(q.deg * Math.PI / 180), c - d * Math.cos(q.deg * Math.PI / 180), q.dist > range];
	};
	// tracks
	if (state.paths) {
		g.strokeStyle = link;
		g.lineWidth = 1.5 * k;
		g.globalAlpha = 0.45;
		for (const s of list) {
			const pts = s.track.filter((p) => !state.window || Date.now() - p.t <= state.window);
			if (pts.length < 2) continue;
			g.beginPath();
			pts.forEach((p, i) => { const [x, y] = xy(p); if (i) g.lineTo(x, y); else g.moveTo(x, y); });
			g.stroke();
		}
		g.globalAlpha = 1;
	}
	// us
	g.strokeStyle = link;
	g.lineWidth = 2 * k;
	g.beginPath();
	g.arc(c, c, 7 * k, 0, 2 * Math.PI);
	g.moveTo(c - 12 * k, c); g.lineTo(c + 12 * k, c); g.moveTo(c, c - 12 * k); g.lineTo(c, c + 12 * k);
	g.stroke();
	// stations
	for (const s of [...list].reverse()) {
		const [x, y, beyond] = xy(s.pos);
		const member = s.group && s.group === state.me.loc.group;
		g.globalAlpha = s.old ? 0.45 : 1;
		if (beyond) {
			g.strokeStyle = member ? ok : fg;
			g.beginPath();
			g.arc(x, y, 6 * k, 0, 2 * Math.PI);
			g.stroke();
		} else {
			g.font = `${18 * k}px system-ui, sans-serif`;
			g.textAlign = "center";
			g.fillText(symbolOf(s.symbol)[0], x, y);
		}
		g.font = `bold ${13 * k}px system-ui, sans-serif`;
		g.fillStyle = member ? ok : fg;
		// the label away from the center, and inward near the rim, where it would leave the picture
		const right = x >= c ? x < c + r * 0.7 : x < c - r * 0.7;
		g.textAlign = right ? "left" : "right";
		g.fillText(s.call, x + (right ? 14 : -14) * k, y);
		g.fillStyle = fg;
	}
	g.globalAlpha = 1;
}

function mapTab() {
	const list = visibleStations();
	const ranged = list.filter((s) => s.range);
	const far = Math.max(0, ...ranged.map((s) => s.range.dist));
	const range = state.zoom || radarRange(far);
	const step = (dir) => {
		const i = RANGES.indexOf(range);
		const j = Math.max(0, Math.min(RANGES.length - 1, (i < 0 ? RANGES.findIndex((x) => x >= range) : i) + dir));
		state.zoom = RANGES[j];
		store.set("zoom", state.zoom);
		render();
	};
	const set = (k, v) => () => { state[k] = v; store.set(k, v); render(); };
	const pos = state.me.pos;
	const head = el("div", { class: "maphead" },
		el("span", { class: "pos" }, pos ? `${pos.lat.toFixed(4)}, ${pos.lon.toFixed(4)} · ${maidenhead(pos.lat, pos.lon)}` : "No position"),
		state.me.loc.active ? el("span", { class: "muted" }, `Locator group ${state.me.loc.group}`) : null);
	const ctrls = el("div", { class: "ctrls" },
		el("span", { class: "zoom" }, el("button", { class: "link", title: "Closer", onclick: () => step(-1) }, "−"),
			el("b", { title: "Back to Auto", onclick: set("zoom", 0), style: "cursor:pointer" }, `${state.zoom ? "" : "Auto · "}${ringText(range, state.unit)}`),
			el("button", { class: "link", title: "Farther", onclick: () => step(1) }, "+")),
		el("span", { class: "seg" }, el("button", { class: state.unit === "km" ? "on" : "", onclick: set("unit", "km") }, "km"), el("button", { class: state.unit === "mi" ? "on" : "", onclick: set("unit", "mi") }, "mi")),
		el("select", { onchange: (e) => { state.window = Number(e.target.value); store.set("window", state.window); render(); } },
			WINDOWS.map(([ms, label]) => el("option", { value: ms, selected: state.window === ms }, label))),
		el("select", { onchange: (e) => { state.scope = e.target.value; store.set("scope", state.scope); render(); } },
			el("option", { value: "all", selected: state.scope === "all" }, "Every station"),
			el("option", { value: "group", selected: state.scope === "group" }, state.me.loc.group ? `Group ${state.me.loc.group} only` : "Locator group only")),
		el("label", {}, el("input", { type: "checkbox", checked: state.paths, onchange: (e) => { state.paths = e.target.checked; store.set("paths", state.paths); render(); } }), " Show paths"),
		el("button", { class: "link", onclick: () => { state.stations.clear(); render(); } }, "Clear"));
	const cv = el("canvas", { width: 480, height: 480, "aria-label": "Radar map of the stations heard" });
	cv.addEventListener("wheel", (e) => { e.preventDefault(); step(e.deltaY > 0 ? 1 : -1); }, { passive: false });
	requestAnimationFrame(() => drawRadar(cv, ranged, range));
	const rows = list.map((s) => {
		const [pic, name] = symbolOf(s.symbol);
		const member = s.group && s.group === state.me.loc.group;
		return el("div", { class: `st${s.old ? " old" : ""}` },
			el("div", {}, el("b", {}, s.call, " ", pic), s.group ? el("span", { class: "tag", style: member ? "" : "background:var(--code-bg);color:var(--muted)" }, `group ${s.group}`) : null,
				el("small", {}, name, s.range ? ` · ${distText(s.range.dist, state.unit)} ${compass16(s.range.deg)}` : "", s.speedKmh ? ` · ${state.unit === "mi" ? Math.round(s.speedKmh / 1.609) + " mph" : s.speedKmh + " km/h"}` : ""),
				s.comment && !/^(\/A=\S+)?LOC:\d+$/.test(s.comment) ? el("small", {}, s.comment) : null),
			el("div", { class: "r" }, ago(s.last), el("br"),
				el("button", { class: "link", onclick: () => { state.chat = s.call; store.set("chat", s.call); setView("messages"); } }, "Message"),
				el("a", { href: `https://www.openstreetmap.org/?mlat=${s.pos.lat.toFixed(5)}&mlon=${s.pos.lon.toFixed(5)}#map=15/${s.pos.lat.toFixed(5)}/${s.pos.lon.toFixed(5)}`, target: "_blank", rel: "noopener" }, "Map")));
	});
	return el("div", {}, head, ctrls, el("div", { class: "mapgrid" }, cv,
		el("div", { class: "stations" }, el("h4", {}, `STATIONS ${list.length}`), rows.length ? rows : el("div", { class: "empty" }, "No station with a position heard yet."))));
}

function trafficTab() {
	const rows = state.traffic.map((p) => el("tr", {},
		el("td", {}, new Date(p.t).toLocaleTimeString()), el("td", {}, p.kind),
		el("td", { class: "mono" }, `${p.src}>${[p.dst, ...p.path].join(",")}:${p.info}`)));
	return rows.length ? el("table", {}, el("thead", {}, el("tr", {}, ...["Time", "Kind", "Packet"].map((h) => el("th", {}, h)))), el("tbody", {}, rows))
		: el("div", { class: "empty" }, "No packet heard yet.");
}

// --- the page

let root, shell = false;
const TITLES = { messages: "Messages", map: "Map", traffic: "Traffic" };
function render() {
	if (!root) return;
	// what has the focus keeps it, with its selection, across the redraw
	const a = document.activeElement;
	const keep = a?.dataset?.keep;
	const sel = keep && "selectionStart" in a ? [a.selectionStart, a.selectionEnd] : null;
	const connected = !!state.link;
	const unread = threads().reduce((n, t) => n + t.unread, 0);
	const n = { messages: unread, map: visibleStations().length, traffic: state.traffic.length };
	const tab = (id, label) => el("button", { class: state.tab === id ? "on" : "", onclick: () => setView(id) }, label, n[id] ? el("span", { class: "n" }, n[id]) : null);
	const conn = el("span", { class: "conn" },
		el("span", { class: `dot${connected ? " on" : state.demo ? " demo" : ""}` }),
		connected ? el("button", { class: "btn", onclick: disconnect }, "Disconnect") : el("button", { class: "btn btn-primary", onclick: connect }, "Connect radio"),
		!connected && (state.demo ? el("button", { class: "btn btn-quiet", onclick: () => { stopDemo(); render(); } }, "Stop demo")
			: el("button", { class: "btn btn-quiet", onclick: startDemo }, "Demo")));
	root.replaceChildren(...[
		el("div", { class: "top" }, el("h2", {}, shell ? TITLES[state.tab] : "Live"), conn),
		statusLine(),
		state.toast ? el("div", { class: "status warn" }, state.toast) : null,
		shell ? null : el("div", { class: "tabs", role: "tablist" }, tab("messages", "Messages"), tab("map", "Map"), tab("traffic", "Traffic")),
		state.tab === "map" ? mapTab() : state.tab === "traffic" ? trafficTab() : messagesTab()].filter(Boolean));
	if (keep) {
		const e = root.querySelector(`[data-keep="${keep}"]`);
		if (e) { e.focus(); if (sel) e.setSelectionRange(...sel); }
	}
	// for a page around this one (a side panel with these views): which is open, the counts, the connection
	document.dispatchEvent(new CustomEvent("rflive", { detail: { view: state.tab, counts: n, connected, demo: !!state.demo, call: state.me.call } }));
}

// Open one of the views (messages, map, traffic)
export function setView(view) {
	if (!TITLES[view]) return;
	state.tab = view;
	store.set("tab", view);
	render();
}

// container: where the page goes. shell: a page around it picks the view (no tabs of its own)
export function mountLive(container, { view, shell: inShell = false } = {}) {
	if (!document.getElementById("live-css")) document.head.append(el("style", { id: "live-css" }, CSS));
	shell = inShell;
	if (view) state.tab = view;
	if (!TITLES[state.tab]) state.tab = "messages";
	root = el("div", { class: `live${shell ? " in-shell" : ""}` });
	container.replaceChildren(root);
	render();
	// the "ago" texts move on without a redraw (a redraw closes an open list)
	setInterval(() => { for (const e of root.querySelectorAll("[data-t]")) e.textContent = agoText(Date.now() - Number(e.dataset.t)); }, 5000);
	window.addEventListener("beforeunload", () => { if (state.link) disconnect(); });
	window.rfLive = { setView, disconnect, connected: () => !!state.link };
}

const mount = document.getElementById("live-root");
if (mount) mountLive(mount, { view: mount.dataset.view, shell: mount.dataset.shell === "1" });
