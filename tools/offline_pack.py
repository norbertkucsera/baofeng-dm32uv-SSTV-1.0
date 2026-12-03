#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
One offline HTML file for one radio: the built site's flasher and codeplug editor and the Live page (messages, map,
traffic over the cable), in a web app with a side panel, with prebuilt firmware inside for every on/off combination
of the Tools features (tools/offline_variants.sh builds them). Nothing it does reaches the RadioFoundry servers: the
pages' data and the build service are answered from the file.

    tools/offline_pack.py --board BOARD --site SITE_DIR --variants VARIANTS_DIR --esbuild ESBUILD --out OUT.html --name NAME

SITE_DIR is the built site (site/build.py), VARIANTS_DIR/<key>/ holds each build's release .bin and .json (key: one
digit per entry of TOOLS, 1 on; all ones the full build), ESBUILD an esbuild binary for the page bundles.
"""
import argparse, base64, gzip, html, json, os, re, subprocess, sys

ap = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
ap.add_argument("--board", required=True, help="the board id (boards/<id>)")
ap.add_argument("--site", required=True, help="the built site directory")
ap.add_argument("--variants", required=True, help="the variant builds (tools/offline_variants.sh)")
ap.add_argument("--esbuild", required=True, help="an esbuild binary")
ap.add_argument("--out", required=True, help="the HTML file to write")
ap.add_argument("--name", required=True, help="the name shown in the side panel, e.g. the version")
a = ap.parse_args()
site, variants_dir, esbuild, out, name, board = a.site, a.variants, a.esbuild, a.out, a.name, a.board
TOOLS = ["SSTV", "FOX", "PARROT", "LOCATOR"]
js = os.path.join(site, "static", "js")

def bundle(name, entry_modules):
    entry = os.path.join(js, f"_local_{name}.js")
    with open(entry, "w") as f:
        for m in entry_modules:
            f.write(f'import "./{m}";\n')
    outf = os.path.join(os.path.dirname(out), f"_bundle_{name}.js")
    subprocess.run([esbuild, entry, "--bundle", "--format=iife", "--target=chrome110", "--minify",
                    "--legal-comments=none", f"--outfile={outf}", "--log-level=warning"], check=True)
    os.remove(entry)
    code = open(outf, "rb").read()
    os.remove(outf)
    return base64.b64encode(code).decode()

def page(path):
    s = open(os.path.join(site, path), encoding="utf-8").read()
    body_tag = re.search(r"<body([^>]*)>", s)
    attrs = dict(re.findall(r'([\w-]+)="([^"]*)"', body_tag.group(1)))
    body = s[body_tag.end():s.rindex("</body>")]
    # module and vendor scripts come from the bundle; the i18n catalog stays
    body = re.sub(r'<script type="module"[^>]*></script>', "", body)
    body = re.sub(r'<script src="[^"]*"></script>', "", body)
    i18n = re.search(r'<script type="application/json" id="i18n">(.*?)</script>', s, re.S).group(1)
    body = body.replace(re.search(r'<script type="application/json" id="i18n">.*?</script>', body, re.S).group(0), "") \
        if 'id="i18n"' in body else body
    return attrs, body, i18n

def css(*paths):
    return "\n".join(open(os.path.join(site, p), encoding="utf-8").read() for p in paths)

flash_attrs, flash_body, flash_i18n = page("flash/index.html")
cp_attrs, cp_body, cp_i18n = page("codeplug/index.html")
styles = css("static/css/tokens.css", "static/css/site.css", "static/vendor/tom-select/tom-select.default.css")
tomselect = open(os.path.join(site, "static/vendor/tom-select/tom-select.complete.min.js"), "rb").read()

data = {}
for n in os.listdir(os.path.join(site, "data")):
    if n.endswith(".json"):
        data[n] = json.load(open(os.path.join(site, "data", n), encoding="utf-8"))
data["site.json"]["reports"] = {"sentry_dsn": ""}
data["board"] = board	# no error reports leave this file

def data_uri(rel):
    path = os.path.join(site, rel.split("?")[0])
    mime = "image/svg+xml" if path.endswith(".svg") else "image/png"
    return f"data:{mime};base64," + base64.b64encode(open(path, "rb").read()).decode()

# The pictures the two pages show for this radio, inside the file (the rest of the site's pictures aren't)
for r in data["radios.json"]["radios"]:
    if r.get("id") == board:
        for k in ("image", "frame_image"):
            if r.get(k):
                r[k] = data_uri(r[k])
icon = data_uri("static/img/icon.svg")
flash_body = re.sub(r'src="\.\./static/img/icon\.svg[^"]*"', f'src="{icon}"', flash_body)
cp_body = re.sub(r'src="\.\./static/img/icon\.svg[^"]*"', f'src="{icon}"', cp_body)

index, blobs = {}, []
for key in sorted(os.listdir(variants_dir)):
    d = os.path.join(variants_dir, key)
    if not (os.path.isdir(d) and re.fullmatch(r"[01]{%d}" % len(TOOLS), key)):
        continue
    m = json.load(open(os.path.join(d, [n for n in os.listdir(d) if n.endswith(".json")][0])))
    if key != "1" * len(TOOLS):
        m["variant"] = "custom"
    img = open(os.path.join(d, m["image"]["file"]), "rb").read()
    index[key] = m
    blobs.append((key, base64.b64encode(gzip.compress(img, 9, mtime=0)).decode()))
missing = [format(i, "04b") for i in range(16) if format(i, "04b") not in index]
if missing:
    sys.exit("missing variants: %s" % missing)
manifest = index["1" * len(TOOLS)]

b_flash = bundle("flash", ["site.js", "flasher/app.js"])
b_cp = bundle("codeplug", ["site.js", "editor/app.js"])
b_live = bundle("live", ["live/app.js"])
live_body = '<div id="live-root" data-shell="1"></div>'

def tpl(body, i18n):
    # the page's body as text (base64): nothing in it can end this file's own elements
    return base64.b64encode((body + '\n<script type="application/json" id="i18n">' + i18n + "</script>").encode()).decode()

boot = r"""
(function () {
	const $ = (id) => document.getElementById(id);
	const b64 = (id) => Uint8Array.from(atob($(id).textContent.trim()), (c) => c.charCodeAt(0));
	const text = (id) => new TextDecoder().decode(b64(id));
	const DATA = JSON.parse(text("emb-data"));
	const INDEX = JSON.parse(text("emb-index"));	// {key: manifest}, key one digit per TOOLS entry
	const TOOLS = ["SSTV", "FOX", "PARROT", "LOCATOR"];
	const BOARD = DATA.board;
	const radio = DATA["radios.json"].radios.find((r) => r.id === BOARD);
	// The image for a build request: the full build with any choice of the Tools features. Anything else (another
	// variant, a feature of another group, another radio) can't be built in this file
	const pick = (body) => {
		if (!body || body.board !== BOARD) return null;
		const rest = (l) => l.filter((n) => !TOOLS.includes(n) && !/^LANG_DEFAULT_/.test(n)).sort().join(",");
		if (rest(body.features || []) !== rest(radio.config.full)) return null;
		return TOOLS.map((n) => (body.features.includes(n) ? "1" : "0")).join("");
	};
	const gunzip = async (bytes) => new Uint8Array(await new Response(new Blob([bytes]).stream().pipeThrough(new DecompressionStream("gzip"))).arrayBuffer());
	const OFFLINE_ONLY = "This offline file holds the Full build with any choice of the Tools features (SSTV, Fox hunt, Parrot, Locator). Leave the other groups as Full, or build the changed firmware yourself.";
	const done = (key) => ({ id: "local-" + key, status: "done", manifest: "local-" + key + "/manifest.json", image: "local-" + key + "/image.bin" });
	const API = "https://api.radiofoundry.org/v1/";
	const realFetch = window.fetch.bind(window);
	const json = (v, status = 200) => new Response(JSON.stringify(v), { status, headers: { "Content-Type": "application/json" } });
	// Everything the pages ask the network for is answered here: the site's data, and the build service with our image.
	// Nothing goes to the RadioFoundry servers (no build service, no flash log, no error reports)
	window.fetch = async (input, init) => {
		const url = typeof input === "string" ? input : input instanceof URL ? input.href : input.url;
		const d = url.match(/(?:^|\/)data\/([\w.-]+\.json)(?:\?|$)/);
		if (d && DATA[d[1]]) return json(DATA[d[1]]);
		if (url.startsWith(API)) {
			const p = url.slice(API.length).split("?")[0];
			const method = (init && init.method) || "GET";
			if (p === "builds" && method === "POST") {
				let body = null;
				try { body = JSON.parse(init.body); } catch (e) { /* none */ }
				const key = pick(body);
				return json(key && INDEX[key] ? done(key) : { id: "local-none", status: "failed", error: OFFLINE_ONLY });
			}
			const b = p.match(/^builds\/local-([01]+)$/);
			if (b && INDEX[b[1]]) return json(done(b[1]));
			const f = p.match(/^local-([01]+)\/(manifest\.json|image\.bin)$/);
			if (f && INDEX[f[1]]) {
				if (f[2] === "manifest.json") return json(INDEX[f[1]]);
				return new Response(await gunzip(b64("img-" + f[1])), { headers: { "Content-Type": "application/octet-stream" } });
			}
			if (p.startsWith("flashes")) return json({ id: "local" });
			return json({ error: "offline" }, 404);
		}
		if (/sentry/.test(url)) throw new TypeError("offline");
		return realFetch(input, init);
	};
	// The side panel's views: three of the Live page (one bundle, switched in place) and the two site pages (each its
	// own bundle: switching to or from one loads the file again, after the Live page let go of the radio)
	const LIVE = ["messages", "map", "traffic"];
	const route = (h) => { const v = h.replace(/^#/, ""); return v === "live" ? "messages" : [...LIVE, "codeplug", "flash"].includes(v) ? v : "messages"; };
	const view = route(location.hash);
	const which = LIVE.includes(view) ? "live" : view;
	const mark = (v) => { for (const a of document.querySelectorAll("#side a[data-view]")) a.classList.toggle("on", a.dataset.view === v); };
	mark(view);
	for (const a of document.querySelectorAll("#side a[data-view]")) a.addEventListener("click", async (e) => {
		e.preventDefault();
		const to = a.dataset.view;
		if (which === "live" && LIVE.includes(to)) {
			history.replaceState(null, "", "#" + to);
			window.rfLive?.setView(to);
			return;
		}
		if (to === view) return;
		if (window.rfLive?.connected()) await window.rfLive.disconnect();
		location.hash = to;
		location.reload();
	});
	document.addEventListener("rflive", (e) => {
		const d = e.detail;
		mark(d.view);
		if (location.hash !== "#" + d.view) history.replaceState(null, "", "#" + d.view);
		for (const [k, n] of Object.entries(d.counts)) {
			const b = document.querySelector(`#side a[data-view="${k}"] .badge`);
			if (b) { b.textContent = n > 99 ? "99+" : n || ""; b.hidden = !n; }
		}
		const c = $("side-conn");
		c.className = "conn" + (d.connected ? " on" : d.demo ? " demo" : "");
		c.querySelector("span").textContent = d.connected ? `Radio ${d.call || "connected"}` : d.demo ? "Demo" : "No radio";
	});
	const themes = ["auto", "light", "dark"];
	const theme = () => { try { return localStorage.getItem("rfoundry-theme") || "auto"; } catch { return "auto"; } };
	const showTheme = () => { $("side-theme").textContent = { auto: "◐ Auto", light: "☀ Light", dark: "☾ Dark" }[theme()]; };
	showTheme();
	$("side-theme").addEventListener("click", () => {
		const t = themes[(themes.indexOf(theme()) + 1) % 3];
		try { if (t === "auto") localStorage.removeItem("rfoundry-theme"); else localStorage.setItem("rfoundry-theme", t); } catch { /* private window */ }
		if (t === "auto") delete document.documentElement.dataset.theme; else document.documentElement.dataset.theme = t;
		showTheme();
	});
	if (which === "live") document.body.classList.add("live-view");
	const attrs = JSON.parse(text("attrs-" + which));
	for (const [k, v] of Object.entries(attrs)) document.body.setAttribute(k, v);
	document.body.setAttribute("data-root", "");	// "" + a picture's data: URI stays a URI
	document.body.setAttribute("data-home", "");
	$("local-page").innerHTML = text("tpl-" + which);
	if (which === "live") $("live-root").dataset.view = view;
	const run = (id) => {
		const s = document.createElement("script");
		s.textContent = text(id);
		document.body.appendChild(s);
	};
	if (which === "codeplug") run("emb-tomselect");
	run("bundle-" + which);
})();
"""

bar_css = """
html,body{height:100%}
body{margin:0;background:var(--bg)}
#app{display:grid;grid-template-columns:228px minmax(0,1fr);min-height:100vh}
#side{position:sticky;top:0;height:100vh;box-sizing:border-box;display:flex;flex-direction:column;gap:2px;padding:14px 10px;background:var(--surface);border-right:1px solid var(--border);font:500 15px/1.3 var(--font-sans);overflow:auto}
#side .brand{display:flex;align-items:center;gap:.6rem;padding:.2rem .5rem 1.1rem;color:var(--text);font-weight:700;font-size:16px}
#side .brand img{width:30px;height:30px}
#side .brand small{display:block;font-weight:500;font-size:11px;color:var(--muted)}
#side .grp{margin:.9rem .7rem .3rem;font-size:11px;letter-spacing:.08em;text-transform:uppercase;color:var(--faint)}
#side a{position:relative;display:flex;align-items:center;gap:.8rem;padding:.6rem .7rem;border-radius:9px;color:var(--muted);text-decoration:none}
#side a:hover{background:var(--code-bg);color:var(--text)}
#side a.on{background:var(--accent-soft);color:var(--accent)}
#side a.on::before{content:"";position:absolute;left:-10px;top:9px;bottom:9px;width:3px;border-radius:0 3px 3px 0;background:var(--accent)}
#side svg{width:22px;height:22px;flex:none;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round}
#side .badge{margin-left:auto;min-width:1.4em;padding:0 .4em;border-radius:1em;background:var(--accent);color:var(--accent-text);font-size:11px;line-height:1.6;text-align:center}
#side .foot{margin-top:auto;padding:.8rem .6rem 0;border-top:1px solid var(--border);font-size:12px;color:var(--muted);display:flex;flex-direction:column;gap:.55rem}
#side .conn{display:flex;align-items:center;gap:.5rem;font-size:13px;color:var(--text)}
#side .conn i{width:9px;height:9px;border-radius:50%;background:var(--faint)}
#side .conn.on i{background:var(--ok)}
#side .conn.demo i{background:var(--warn)}
#side button.theme{align-self:flex-start;background:none;border:1px solid var(--border);border-radius:7px;color:var(--muted);font:inherit;padding:.2rem .55rem;cursor:pointer}
#local-page{min-width:0}
.site-header,.site-footer,.lang-hint{display:none!important}
@media (max-width:760px){#app{grid-template-columns:62px minmax(0,1fr)}#side{padding:12px 6px}#side .lbl,#side .grp,#side .brand div,#side .foot small,#side .conn span,#side .badge{display:none}#side a{justify-content:center;padding:.65rem 0}#side .brand{justify-content:center;padding:.2rem 0 1rem}}
"""

def blob(id_, b64s):
    return f'<script type="text/plain" id="{id_}">{b64s}</script>\n'

enc = lambda s: base64.b64encode(s.encode() if isinstance(s, str) else s).decode()
doc = f"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>RadioFoundry {html.escape(name)}</title>
<script>try{{var t=localStorage.getItem("rfoundry-theme");if(t)document.documentElement.dataset.theme=t}}catch(e){{}}</script>
<style>{styles}</style>
<style>{bar_css}</style>
</head>
<body>
<div id="app"><nav id="side" aria-label="RadioFoundry"><div class="brand"><img src="{icon}" alt=""><div>RadioFoundry<small>{html.escape(name)}</small></div></div><div class="grp">Station</div><a href="#messages" data-view="messages" title="Messages"><svg viewBox="0 0 24 24"><path d="M4 5h16v11H9l-5 4z"/><path d="M8 9h8M8 12h5"/></svg><span class="lbl">Messages</span><span class="badge" hidden></span></a><a href="#map" data-view="map" title="Map"><svg viewBox="0 0 24 24"><path d="M3 6.5 9 4l6 2.5L21 4v13.5L15 20l-6-2.5L3 20z"/><path d="M9 4v13.5M15 6.5V20"/></svg><span class="lbl">Map</span><span class="badge" hidden></span></a><a href="#traffic" data-view="traffic" title="Traffic"><svg viewBox="0 0 24 24"><path d="M3 12h4l3-7 4 14 3-7h4"/></svg><span class="lbl">Traffic</span><span class="badge" hidden></span></a><div class="grp">Radio</div><a href="#codeplug" data-view="codeplug" title="Codeplug"><svg viewBox="0 0 24 24"><path d="M4 6h10M18 6h2M4 12h4M12 12h8M4 18h12M20 18h0"/><circle cx="16" cy="6" r="2"/><circle cx="10" cy="12" r="2"/><circle cx="18" cy="18" r="2"/></svg><span class="lbl">Codeplug</span><span class="badge" hidden></span></a><a href="#flash" data-view="flash" title="Install firmware"><svg viewBox="0 0 24 24"><path d="M12 3v11M8 10l4 4 4-4"/><path d="M5 16v4h14v-4"/></svg><span class="lbl">Install firmware</span><span class="badge" hidden></span></a><div class="foot"><div class="conn" id="side-conn"><i></i><span>No radio</span></div><small>Offline. Firmware {html.escape(manifest["version"])} ({html.escape(manifest["git"])}) is inside this file, with any choice of the Tools features. Chrome or Edge.</small><button class="theme" id="side-theme" type="button" title="Light or dark"></button></div></nav><main id="local-page"></main></div>
{blob("emb-data", enc(json.dumps(data)))}{blob("emb-index", enc(json.dumps(index)))}{"".join(blob("img-" + k, v) for k, v in blobs)}{blob("emb-tomselect", enc(tomselect))}{blob("attrs-flash", enc(json.dumps(flash_attrs)))}{blob("attrs-codeplug", enc(json.dumps(cp_attrs)))}{blob("tpl-flash", tpl(flash_body, flash_i18n))}{blob("tpl-codeplug", tpl(cp_body, cp_i18n))}{blob("attrs-live", enc(json.dumps({})))}{blob("tpl-live", tpl(live_body, "{}"))}{blob("bundle-live", b_live)}{blob("bundle-flash", b_flash)}{blob("bundle-codeplug", b_cp)}<script>{boot}</script>
</body>
</html>
"""
open(out, "w", encoding="utf-8").write(doc)
print(out, len(doc) // 1024, "KB")
