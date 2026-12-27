// The console's pages: game selection, match setup, the match, its results, the pods and the settings,
// laid out at 960x540 and scaled to the screen. Live state comes from the engine (console/main.py) over
// /api/events; every action is a POST to it.
"use strict";

const $ = (q, el = document) => el.querySelector(q), $$ = (q, el = document) => [...el.querySelectorAll(q)];
const esc = s => String(s ?? "").replace(/[&<>"']/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
const cap = s => String(s ?? "").replace(/^[a-z]/, c => c.toUpperCase());        // (the engine's messages start small)
const STAGE = $("#s");
const fit = () => (STAGE.style.transform = `translate(-50%,-50%) scale(${Math.min(innerWidth / 960, innerHeight / 540)})`);
addEventListener("resize", fit); fit();

// What the five games are (their names and kinds come from the engine).
const ABOUT = {
  redplanet: { v: "Original", t: "Hover-racing on Mars. Thread the canals, steal the line, boost past the pack and survive to the flag." },
  rp4: { v: "4.0", t: "The 2012 Tesla edition: eleven tracks, twenty-six racers, day and night, and the Martian Death Race." },
  bt3: { v: "3.0", t: "The Tesla 3.0 classic: 'Mech against 'Mech in the original pods, on the original cockpit." },
  firestorm: { v: "5.07", t: "BattleTech: Firestorm as it shipped: the MechWarrior 4 era pod game, five MFDs and all." },
  ultimate: { v: "Rebuilt", t: "Firestorm rebuilt: high-definition worlds, new lighting and shadows, and the Mercenaries 'Mechs." },
};
const GARAGE = { redplanet: "Red Planet", rp4: "Red Planet 4.0", bt3: "BattleTech 3.0", firestorm: "Firestorm" };
const STATE = { idle: "Idle", selected: "Awaiting setup", setup: "Set up, standing by", launching: "Launching", ingame: "In match", ended: "Match over" };
const TEAM_DECAL = [4, 5, 3, 6, 7, 10, 0, 11];       // the decal a team flies (the launcher's TEAM_DECALS, from 1; 0: no picture)
const TEAM_COLOR = ["#2f6bff", "#e23b2e", "#f0c419", "#2fb34a", "#9b4dff", "#5fc8ff", "#ff8c1a", "#555"];

let S = null;                       // the engine's state, as last pushed
let page = "", sel = 0;             // the page shown; the game picked on the games page
const SCHEMA = {};                  // game -> its setup's schema, once asked

// ------------------------------------------------------------ talking to the engine
async function api(path, body) {
  const r = await fetch(path, body === undefined ? {} : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(j.error || "HTTP " + r.status);
  return j;
}
async function act(path, body, ok) {
  try { const r = await api(path, body); if (ok || r.message) say(ok || r.message); return r; }
  catch (e) { say(e.message, "dead"); return null; }
}

// ------------------------------------------------------------ the information box, the dialog, the lists
let hint = "", said = null, lost = false;
function say(text, cls = "ok") {
  said = { text: cap(text), cls }; clearTimeout(say.t); hint = "";
  say.t = setTimeout(() => { said = null; info(); }, cls === "dead" ? 9000 : 5000); info();
}
function info() {
  const st = (S && S.stray) || [];
  put($("#info"), lost ? `<span class="dead">The console's program is not answering. Waiting for it...</span>`
    : said ? `<span class="${said.cls}">${esc(said.text)}</span>` : hint ? esc(hint)
    : st.length ? `<span class="dead">Pod${st.length > 1 ? "s" : ""} ${st.join(", ")} ${st.length > 1 ? "are" : "is"} still in a game this console is not running.</span>${steel("stray", "Reset the Pods", "")}`
    : !S ? "Starting..." : (PAGES[page].info || (() => ""))());
}
document.addEventListener("mouseover", e => {
  const b = e.target.closest("[data-h]"), h = b ? b.dataset.h : "";
  if (h !== hint) { hint = h; info(); }
});
let answer = null;
function ask(title, html, yes, { sure = true, wire } = {}) {
  closeAsk(false);
  $("#dlg h3").textContent = title; $("#yes").textContent = yes;
  $("#dlgtext").innerHTML = (sure ? `<b class="sure">Are you sure?</b>` : "") + html;
  $("#shade").style.display = "block"; if (wire) wire($("#dlgtext"));
  return new Promise(r => (answer = r));
}
function closeAsk(v) { $("#shade").style.display = "none"; const a = answer; answer = null; if (a) a(v); }
$("#yes").onclick = () => closeAsk(true); $("#no").onclick = () => closeAsk(false);

// Put html in an element if it changed - unless one of its fields is being worked on.
function put(el, html, force) {
  if (!el || el._html === html) return;
  const f = document.activeElement;
  if (!force && f && el !== f && el.contains(f) && /INPUT|SELECT/.test(f.tagName)) return;
  const t = el.scrollTop; el._html = html; el.innerHTML = html; el.scrollTop = t;
}
const at = (x, y, w, h) => `left:${x}px;top:${y}px;${w ? `width:${w}px;` : ""}${h ? `height:${h}px;` : ""}`;
const steel = (act, text, style, { on, off, red, h, arg } = {}) =>
  `<button class="a m b ${on ? "on" : ""} ${red ? "red" : ""}" data-do="${act}" ${arg !== undefined ? `data-arg="${esc(arg)}"` : ""} ${off ? "disabled" : ""} ${h ? `data-h="${esc(h)}"` : ""} style="${style}"><span>${esc(text)}</span></button>`;
const strip = (act, text, off, h) => `<button class="a m" id="go" data-do="${act}" ${off ? "disabled" : ""} ${h ? `data-h="${esc(h)}"` : ""}>${esc(text)}</button>`;
const list = (opts, v, attrs, style) => `<div class="a sel" style="${style}"><select ${attrs}>${opts.map(o => `<option value="${esc(o[0])}" ${String(o[0]) === String(v) ? "selected" : ""}>${esc(o[1])}</option>`).join("")}</select></div>`;
const lamp = (c, style = "") => `<div class="a st" style="${style}"><svg width="15" height="15" fill="none" stroke-width="2" stroke="${{ ok: "#2c2", wait: "#ffd21a", dead: "#ff4a20", off: "#777" }[c]}">${{
  dead: '<path d="M3 3l9 9M12 3l-9 9"/>', wait: '<path d="M7.5 3v6M7.5 11v2"/>', off: '<circle cx="7.5" cy="7.5" r="4.5"/><path d="M4 11l7-7"/>', ok: '<circle cx="7.5" cy="7.5" r="4.5"/>' }[c]}</svg></div>`;
const tabs = (names, on, hints, y = 38) => names.map((t, i) => `<button class="a m tab ${t === on ? "on" : ""}" data-do="tab" data-arg="${t}" data-h="${esc(hints[t] || "")}" style="${at(18 + 116 * i, y, 113)}">${t}</button>`).join("");
const hd = (x, y, t, w) => `<div class="hd" style="${at(x, y, w)}${w ? "text-align:right" : ""}">${esc(t)}</div>`;

// ------------------------------------------------------------ what the state says
const game = id => S.games.find(g => g.id === id);
const podNums = () => Array.from({ length: S.pod_count || 4 }, (_, i) => i + 1);
const podAt = n => S.pods.find(p => p.num === n && p.online) || S.pods.find(p => p.num === n);
const busy = () => !!S.match && (S.match.status === "launching" || S.match.status === "running");
const optName = (f, v) => { const o = f && f.options.find(o => String(o[0]) === String(v)); return o ? o[1] : v ?? ""; };
const ago = s => s < 90 ? s + " s" : s < 5400 ? Math.round(s / 60) + " min" : Math.round(s / 3600) + " h";
const mmss = s => Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0");
// A pod's lamp, a word for it, and what it is doing.
function podLook(p) {
  if (!p) return ["dead", "Not found", "Not on the network"];
  if (!p.online) return ["dead", "Offline", "Last seen " + ago(p.seen) + " ago"];
  if (!p.service) return ["off", "Out of service", ""];
  let t = STATE[p.state] || p.state || "";
  if (p.updating && p.updating.step) t = "Updating: " + p.updating.step;
  else if (p.pilot) t += ": " + p.pilot;
  return p.warnings.length ? ["wait", "Check", t] : ["ok", "Online", t];
}
async function schemaOf(id) {
  if (!SCHEMA[id]) SCHEMA[id] = (await api("/api/setup/" + id)).schema;
  return SCHEMA[id];
}
const hasLivery = sc => !!sc && sc.seat.some(f => f.key === "camo");
const isTeamGame = (sc, settings) => !!sc && sc.settings.some(f => f.teams && f.teams.includes(String(settings[f.key])));
const skinPic = n => `/art/mw4/livery/camo_${String(n).padStart(2, "0")}.jpg`, decalPic = n => `/art/mw4/livery/unit_${String(n).padStart(2, "0")}.png`;
// A skin and a decal as pictures: a team's its own, a pilot's the ones chosen.
const liveryOf = (seat, team) => team ? [skinPic(+seat.team + 1), TEAM_DECAL[+seat.team] ? decalPic(TEAM_DECAL[+seat.team]) : "", TEAM_COLOR[+seat.team]] : [skinPic(seat.camo), decalPic(seat.unit), "#000"];

// ------------------------------------------------------------ going from page to page
const PAGES = {}, DO = {}, CHANGE = {};        // each page's parts; what buttons and fields do
function go(name) {
  if (PAGES[page] && PAGES[page].leave) PAGES[page].leave();
  if (document.activeElement) document.activeElement.blur();
  page = name; hint = ""; said = null; closePick();
  STAGE.dataset.page = name;
  for (const id of ["page", "acts"]) { const el = $("#" + id); el._html = null; el.innerHTML = ""; }
  $("#page").innerHTML = PAGES[name].html || "";
  if (PAGES[name].enter) PAGES[name].enter();
  render();
}
function render(force) {
  if (!S || !page) return;
  const P = PAGES[page], m = S.match;
  $("#title").textContent = P.title();
  const main = busy() ? ["Match", "match", "The match that is running."] : ["Games", "games", "Choose the game the pods play."];
  const warn = S.pods.some(p => p.num && p.num <= S.pod_count && (!p.online || p.warnings.length)) || S.pods.some(p => p.online && !p.num);
  put($("#nav"), [main, [warn ? "Pods  !" : "Pods", "pods", "The pods: their health, sound, screens and controls."], ["Settings", "settings", "The console's own settings."]]
    .map(([n, p, h], i) => steel("go", n, at(566, 452 + 27 * i, 150), { on: page === p, h, arg: p })).join(""));
  P.draw(force);
  info();
}
DO.go = p => go(p);
DO.stray = () => act("/api/pods/reset", {});

let seen = null;                    // the match's status when last drawn
function pushed(j) {
  const first = !S; S = j; lost = false;
  const st = S.match ? S.match.status : null;
  if (S.match && !SCHEMA[S.match.game]) schemaOf(S.match.game).then(() => render()).catch(() => {});
  if (first) {
    sel = Math.max(0, S.games.findIndex(g => g.id === S.game));
    const h = location.hash.slice(1);                          // #pods, #settings: a page to open on (for testing)
    seen = st;
    if (busy()) return go("match");
    if (h === "setup" && S.game) return openSetup();
    return go(PAGES[h] ? h : st === "ended" ? "results" : "games");
  }
  if (st !== seen) {
    const was = seen; seen = st;
    if ($("#dlg h3").textContent === "End the Match") closeAsk(false);       // (it ended by itself)
    if (st === "launching" && ["games", "setup", "results"].includes(page)) return go("match");
    if (page === "match" && st === "ended") return go("results");
    if (page === "match" && !busy()) return go("games");
    if (page === "results" && st !== "ended" && was === "ended") return st === "setup" ? openSetup() : go("games");
  }
  render();
}
const es = new EventSource("/api/events");
es.onmessage = e => pushed(JSON.parse(e.data));
es.onerror = () => { lost = true; info(); };

document.addEventListener("click", e => {
  const b = e.target.closest("[data-do]");
  if (!e.target.closest("#pick") && !(b && b.dataset.do.startsWith("pick")) && e.target.tagName !== "INPUT") closePick();
  if (b && !b.disabled && DO[b.dataset.do]) DO[b.dataset.do](b.dataset.arg, b);
});
document.addEventListener("change", e => {
  const d = e.target.dataset, v = e.target.type === "checkbox" ? (e.target.checked ? "1" : "0") : e.target.value;
  if (e.target.tagName === "SELECT" || e.target.type === "range") e.target.blur();
  if (d.ch && CHANGE[d.ch]) CHANGE[d.ch](v, d.arg, e.target);
});
document.addEventListener("contextmenu", e => e.preventDefault());
document.addEventListener("dragstart", e => e.preventDefault());
document.addEventListener("error", e => { if (e.target.tagName === "IMG") e.target.style.visibility = "hidden"; }, true);
document.addEventListener("keydown", e => {
  if (e.ctrlKey && e.altKey && e.shiftKey && e.key === "F12") { service = !service; setTab.settings = service ? "Service" : "Center"; go("settings"); e.preventDefault(); return; }
  if ($("#shade").style.display === "block") { if (e.key === "Escape") closeAsk(false); return; }
  if (e.key === "Escape") { if ($("#pick").style.display === "block") return closePick(); if (page !== "games") go(busy() ? "match" : "games"); return; }
  if (page !== "games" || /INPUT|SELECT/.test(document.activeElement.tagName)) return;
  if (e.key === "ArrowDown" || e.key === "ArrowUp") { sel = (sel + (e.key === "ArrowDown" ? 1 : S.games.length - 1)) % S.games.length; render(); e.preventDefault(); }
  if (e.key === "Enter" && document.activeElement.tagName !== "BUTTON") DO.select();
});

// ------------------------------------------------------------ game selection
const CRAFT = '<path d="M4 34L22 24L44 24L62 34L44 40H22Z"/><path d="M24 24L29 16H37L42 24M4 34V42M62 34V42M12 46H54"/><circle cx="33" cy="33" r="4"/>';
const MECH = '<path d="M24 14H42V28H24ZM12 12H22V20H12ZM44 12H54V20H44ZM14 20V34H20V20M46 20V34H52V20M27 28L22 40L25 51H18M39 28L44 40L41 51H48M29 19H37"/>';
PAGES.games = {
  title: () => "Game Selection",
  html: `<div class="a green" id="gpods"><h2>Pods</h2><div id="list" class="scroll"></div><div id="playing"></div></div>
    <div class="a" id="view"><i></i><svg width="517" height="259" fill="none" stroke="#ffb040" stroke-width="1.5"><path d="M8 24L24 8H470L509 47V100h-7v10h7v10h-7v10h7v10h-7v10h7V212L470 251H8Z"/><path d="M8 18V8H18Z"/></svg></div>
    <div class="a" id="about"></div><div id="gbtns"></div>`,
  info: () => esc(ABOUT[S.games[sel].id].t),
  draw() {
    const g = S.games[sel], cur = game(S.game), here = g.id === S.game;
    $("#gpods").classList.toggle("many", podNums().length > 4);
    put($("#list"), podNums().map(n => { const [c, w, t] = podLook(podAt(n)); return `<div class="pod">${lamp(c)}<b>Pod ${n}</b><span class="${c === "off" ? "" : c}">${esc(c === "ok" ? t : w)}</span></div>`; }).join(""));
    put($("#playing"), `Now playing<b>${cur ? esc(cur.name) : "None"}</b>`);
    put($("#view i"), `<b>${esc(g.name)}</b><img src="/art/console/cards/${g.id}.jpg" alt="">`);
    put($("#about"), `<h2>Game Information</h2>` + [["Type", g.kind === "race" ? "Racing" : "'Mech combat"], ["Garage", GARAGE[g.garage] || g.garage], ["Version", ABOUT[g.id].v]]
      .map(([k, v], i) => `<div style="left:${8 + 170 * i}px">${k}<b>${esc(v)}</b></div>`).join(""));
    put($("#gbtns"), S.games.map((g, i) => `<button class="a m g ${i === sel ? "on" : ""}" data-do="game" data-arg="${i}" data-h="${esc(ABOUT[g.id].t)}" style="top:${40 + i * 74}px"><svg width="66" height="56" fill="none" stroke="#ffd9a0" stroke-width="2">${g.kind === "race" ? CRAFT : MECH}</svg><span>${esc(g.name).replace(": ", ":<br>")}</span></button>`).join(""));
    put($("#acts"), steel("nogame", "No Game", at(724, 452, 212), { off: !S.game, h: "Takes the game off the pods. They go back to idle." })
      + strip("select", here ? "SET UP" : "SELECT", here && !S.playable.includes(g.id), here ? "Seat the pilots and set the match up." : `Puts ${g.name} on every pod.`));
  },
};
DO.game = i => { sel = +i; render(); };
DO.select = async () => {
  const g = S.games[sel];
  if (g.id === S.game) return openSetup();
  if (await act("/api/select", { game: g.id }, `${g.name} is on the pods. Press SET UP to seat the pilots.`)) { S.game = g.id; S.match = null; seen = null; render(); }
};
DO.nogame = async () => {
  if (await ask("No Game", "Every pod goes back to its idle screen.", "No Game") && await act("/api/select", { game: null }, "The pods are idle.")) { S.game = null; S.match = null; seen = null; render(); }
};

// ------------------------------------------------------------ match setup
let U = null;                       // the setup: { game, schema, defaults, last, roster, d: { settings, seats, bots }, sent, tab }
const MISSION = ["mode", "map", "env", "time", "night", "visibility", "weather", "time_limit", "minutes", "radar"];
async function openSetup() {
  let su, pl;
  try { [su, pl] = await Promise.all([api("/api/setup/" + S.game), api("/api/pilots")]); }
  catch (e) { return say(e.message, "dead"); }
  SCHEMA[su.game] = su.schema;
  const m = S.match && S.match.game === S.game ? S.match : null, d = { settings: {}, seats: {}, bots: [] };
  for (const f of su.schema.settings) d.settings[f.key] = String((m ? m.settings[f.key] : null) ?? su.settings[f.key] ?? f.default);
  for (const n of podNums()) {
    const prev = m ? m.seats[n] : su.seats[n].last;
    d.seats[n] = Object.assign({ pilot: "" }, su.seats[n].defaults, prev || {});
  }
  if (su.schema.bots) d.bots = ((m ? m.settings.bots : su.bots) || []).map(b => ({ ...b }));
  U = { game: S.game, schema: su.schema, su, roster: pl.pilots || [], d, sent: !!m && m.status === "setup", tab: "Mission" };
  U.copy = !!(pl.server && pl.server.roster && pl.server.roster.source !== "server");
  go("setup");
}
const seated = () => podNums().filter(n => U.d.seats[n].pilot);
// A field's choices: those that go with another's value (filter_by: a map that has the mode).
const optionsOf = f => !f.filter_by ? f.options : f.options.filter(o => !o[3] || o[3].includes(String(U.d.settings[f.filter_by])));
function setupError() {
  const on = seated(), names = on.map(n => U.d.seats[n].pilot.toLowerCase()), twice = on.find((n, i) => names.indexOf(names[i]) < i);
  if (!on.length) return "No pilots listed";
  if (twice) return "Duplicated player names: " + U.d.seats[twice].pilot;
  const out = on.find(n => { const p = podAt(n); return !p || !p.online || !p.service; });
  if (out) return `Pod ${out} is not ready: offline or out of service`;
  return on.length + U.d.bots.length > 16 ? "Too many players: 16 at most" : "";
}
// Where a sent setup stands: load (not sent), loading, failed, ready.
function setupState() {
  const m = S.match;
  if (!U.sent || !m || m.game !== U.game || m.status !== "setup") return "load";
  if (m.prep_error || (m.run && m.run.phase === "failed")) return "failed";
  return !m.run || m.run.phase === "ready" ? "ready" : "loading";
}
function changed() { U.sent = false; render(true); }
function swatch(act, arg, pic, title, cls, bg) {
  return `<button class="a ${cls}" data-do="${act}" data-arg="${arg}" data-h="${esc(title)}" style="background-color:${bg || "#000"};${pic ? `background-image:url(${pic})` : ""}"></button>`;
}
PAGES.setup = {
  title: () => (game(U.game) || {}).name || "",
  html: `<div id="heads"></div><div id="rows" class="scroll"></div><div id="stabs"></div><div class="a pane setup" id="pane"></div><div id="under"></div>`,
  info() {
    const err = setupError(), st = setupState(), m = S.match, s = U.schema.settings, d = U.d.settings;
    if (st === "failed") return `<span class="dead">${esc(cap(m.prep_error || m.run.error))}</span>`;
    if (st === "loading") return `<span class="wait">Loading the pods...</span><br>${esc((m.run.log || []).slice(-3).join("\n")).replace(/\n/g, "<br>")}`;
    if (st === "ready") return "All pods loaded. Press LAUNCH when the pilots are seated.";
    const copy = U.copy ? `<br><span class="wait">The pilots server is not answering: seating from the console's copy.</span>` : "";
    if (err) return `<span class="dead">${esc(err)}</span>${copy}`;
    const map = s.find(f => f.key === "map"), len = s.find(f => f.key === "time_limit" || f.key === "minutes"), mode = s.find(f => f.key === "mode");
    return `Ready to load: ${esc(mode ? optName(mode, d.mode) + " on " : "")}${esc(optName(map, d.map))}, ${esc(optName(len, d[len.key]))}.<br>Pods without a pilot stay out of the match.${copy}`;
  },
  draw(force) {
    const sc = U.schema, d = U.d, team = isTeamGame(sc, d.settings), liv = hasLivery(sc), veh = sc.seat.find(f => f.key === "vehicle");
    const rest = sc.seat.filter(f => f !== veh && !(liv && ["camo", "unit", "team"].includes(f.key))), state = setupState();
    put($("#heads"), hd(48, 43, "Pilot") + hd(300, 43, veh.label) + (liv ? team ? hd(436, 43, "Team") : hd(436, 43, "Skin") + hd(494, 43, "Decal") : rest.length ? hd(436, 43, rest.map(f => f.label).join(" / ")) : ""));
    const livery = (seat, key) => {
      if (!liv) return "";
      const [a, b, c] = liveryOf(seat, team);
      return team ? swatch("pickteam", key, a, "Team: " + optName(sc.seat.find(f => f.key === "team"), seat.team), "sw", c) + swatch("pickteam", key, b, "The team's decal", "dc")
        : key[0] === "b" ? "" : swatch("pickskin", key, a, "Skin " + seat.camo, "sw") + swatch("pickdecal", key, b, "Decal " + seat.unit, "dc");
    };
    const row = (i, inner, off) => `<div class="row ${off ? "off" : ""}" style="top:${i * 43}px">${inner}</div>`;
    const pods = podNums().map((n, i) => {
      const s = d.seats[n], p = podAt(n), [c, w, t] = podLook(p), on = !!s.pilot, good = p && p.online && p.service;
      const say = !good ? [c, w] : !on ? [c, c === "wait" ? "Check" : ""] : state === "loading" ? ["wait", "Loading..."] : state === "ready" ? ["ok", "Loaded"] : state === "failed" ? ["wait", "Not loaded"] : [c, c === "ok" ? "Idle" : p.warnings[0] || t];
      const pic = (veh.options.find(o => String(o[0]) === String(s.vehicle)) || [])[2];
      return row(i, lamp(good && !on && c === "ok" ? "off" : say[0]) + `<div class="a m" style="left:48px;top:4px;font-size:8.5px;width:60px">Pod ${n}</div>
        <input class="a" style="${at(110, 1, 160)}" placeholder="Pilot" data-pilot="${n}" value="${esc(s.pilot)}" maxlength="${sc.name_len || 20}" spellcheck="false" autocomplete="off">
        <div class="a msg ${say[0] === "off" ? "" : say[0]}" title="${esc(say[1])}" style="width:236px;white-space:nowrap;overflow:hidden">${esc(say[1])}</div>
        <button class="a r" data-do="random" data-arg="${n}" data-h="A ${esc(veh.label.replace("'", ""))} at random.">R</button>${list(veh.options, s.vehicle, `data-ch="vehicle" data-arg="${n}"`, at(300, 1, 126))}
        ${pic && on ? `<img class="a ride" src="${esc(pic)}" alt="">` : ""}${on ? livery(s, "p" + n) : ""}
        ${rest.map((f, k) => list(f.options, s[f.key], `data-ch="seat" data-arg="${n},${f.key}"`, at(436, 1 + 20 * k, 98))).join("")}`, !on);
    });
    const bs = sc.bots, bots = [];
    if (bs) for (let k = 0; k < Math.min(bs.max, Math.max(8 - pods.length, d.bots.length + 1)); k++) {
      const b = d.bots[k];
      if (!b && k > d.bots.length && pods.length + k >= 8) break;
      bots.push(row(pods.length + k, `<div class="a st"><svg width="15" height="15" fill="none" stroke="${b ? "#ccc" : "#555"}"><path d="M3 3h9v6H3zM2 12h11"/></svg></div>
        ${list([["", "No bot"], ...bs.skills.map(o => [o[0], "Bot: " + o[1]])], b ? b.skill : "", `data-ch="bot" data-arg="${k}"`, at(48, 1, 222)).replace("a sel", "a sel type")}
        ${b ? `<button class="a r" data-do="random" data-arg="b${k}" data-h="A 'Mech at random.">R</button>` : ""}${list([["", "Any"], ...veh.options], b ? b.vehicle : "", `data-ch="botvehicle" data-arg="${k}"`, at(300, 1, 126))}${b && team ? livery(b, "b" + k) : ""}`, !b));
    }
    put($("#rows"), pods.concat(bots).join(""), force);

    const opts = sc.settings.filter(f => f.type === "toggle" || !MISSION.includes(f.key)), names = opts.length ? ["Mission", "Options"] : ["Mission"];
    put($("#stabs"), names.map((t, i) => `<button class="a m tab ${t === U.tab ? "on" : ""}" data-do="stab" data-arg="${t}" style="left:${566 + 118 * i}px">${t}</button>`).join(""));
    let y = 12, help = "", html = "";
    for (const f of sc.settings.filter(f => opts.includes(f) === (U.tab === "Options"))) {
      const v = d.settings[f.key];
      if (f.type === "toggle") {
        html += `<button class="a chk ${v === "1" ? "on" : ""}" data-do="toggle" data-arg="${f.key}" style="${at(14, y + 3)}" data-h="${esc(f.help || "")}"></button><label data-do="toggle" data-arg="${f.key}" style="${at(36, y + 3)}">${esc(f.label)}</label>`;
      } else {
        const wide = U.tab === "Options";
        html += `<label style="${at(12, y + 3)}">${esc(f.label)}</label>` + list(optionsOf(f), v, `data-ch="set" data-arg="${f.key}"`, at(wide ? 124 : 100, y, wide ? 234 : y > 144 ? 258 : 112));
        if (f.help && f.help[v]) help = f.help[v];
        if (f.key === "map") {
          const pic = (f.options.find(o => String(o[0]) === String(v)) || [])[2];
          html += `<div class="a thumb"><img ${pic ? "" : 'class="card"'} src="${esc(pic || `/art/console/cards/${U.game}.jpg`)}" alt=""></div><div class="a m" style="${at(226, 150, 132)}text-align:center;font-size:8.5px;color:#ff7a10">${esc(optName(f, v))}</div>`;
        }
      }
      y += 26;
    }
    if (help) html += `<div class="a" style="${at(12, Math.max(y + 12, 206), 346)}border-top:1px solid #56604f;padding-top:9px;line-height:16px;color:#cfd4c8">${esc(help)}</div>`;
    put($("#pane"), html, force);

    const n = seated().length + d.bots.length + (sc.bots ? 0 : +d.settings.bots || 0);
    put($("#under"), (sc.bots ? `<div class="a" style="left:22px;top:423px">Camera ship</div>${list([["1", "Spectator screen"], ["0", "None"]], S.camera ? "1" : "0", 'data-ch="camera"', at(110, 420, 150))}` : "")
      + `<div class="a m" style="left:380px;top:423px;font-size:8.5px">Players: ${n}</div>`, force);
    const err = setupError(), last = Object.values(U.su.seats).some(s => s.last);
    put($("#acts"), steel("pickall", veh.label === "Racer" ? "Pick Racers" : "Pick Mechs", at(566, 422, 150), { h: "One at random for everybody." })
      + steel("default", "Default", at(724, 422, 104), { h: "The game's own settings. The pilots stay." }) + steel("recall", "Recall", at(832, 422, 104), { off: !last, h: "The last setup sent to the pods." })
      + steel("go", "Reprint", at(724, 452, 212), { arg: "results", off: !(S.match && S.match.status === "ended"), h: "The last match's results and receipts." })
      + { load: strip("load", "LOAD", !!err, "Sends the setup to the pods."), loading: strip("load", "LOADING...", true), ready: strip("launch", "LAUNCH", false, "Starts the match on every seated pod."), failed: strip("again", "TRY AGAIN") }[state], force);
  },
  leave: () => closePick(),
};
DO.stab = t => { U.tab = t; render(true); };
DO.toggle = k => { U.d.settings[k] = U.d.settings[k] === "1" ? "0" : "1"; changed(); };
const anyRide = () => { const o = U.schema.seat.find(f => f.key === "vehicle").options; return String(o[Math.floor(Math.random() * o.length)][0]); };
const seatOf = key => key[0] === "b" ? U.d.bots[+key.slice(1)] : U.d.seats[key.replace("p", "")];
DO.random = key => { seatOf(key).vehicle = anyRide(); changed(); };
DO.pickall = () => { seated().forEach(n => (U.d.seats[n].vehicle = anyRide())); U.d.bots.forEach(b => (b.vehicle = anyRide())); changed(); };
DO.default = () => {
  for (const f of U.schema.settings) U.d.settings[f.key] = f.default;
  for (const n of podNums()) Object.assign(U.d.seats[n], U.su.seats[n].defaults);
  U.d.bots = []; changed();
};
DO.recall = () => {
  Object.assign(U.d.settings, U.su.settings); U.d.bots = (U.su.bots || []).map(b => ({ ...b }));
  for (const n of podNums()) U.d.seats[n] = Object.assign({ pilot: "" }, U.su.seats[n].defaults, U.su.seats[n].last || {});
  changed();
};
CHANGE.set = (v, k) => {
  U.d.settings[k] = v;
  for (const f of U.schema.settings) if (f.filter_by) { const o = optionsOf(f); if (o.length && !o.some(x => String(x[0]) === U.d.settings[f.key])) U.d.settings[f.key] = String(o[0][0]); }
  changed();
};
CHANGE.vehicle = (v, n) => { U.d.seats[n].vehicle = v; changed(); };
CHANGE.seat = (v, a) => { const [n, k] = a.split(","); U.d.seats[n][k] = v; changed(); };
CHANGE.bot = (v, k) => {
  k = +k;
  if (!v) U.d.bots.splice(k, 1);
  else if (U.d.bots[k]) U.d.bots[k].skill = v;
  else U.d.bots.push({ skill: v, vehicle: "", team: String((seated().length + U.d.bots.length) % 2) });
  changed();
};
CHANGE.botvehicle = (v, k) => { U.d.bots[+k].vehicle = v; changed(); };
CHANGE.camera = v => act("/api/spectator/camera", { on: v === "1" }, v === "1" ? "The camera joins from the next setup." : "No camera from the next setup.");
DO.load = async () => {
  const d = U.d, seats = {};
  for (const n of podNums()) seats[n] = d.seats[n].pilot ? d.seats[n] : null;
  U.sent = true;
  if (await act("/api/match/setup", { settings: d.settings, seats, bots: d.bots })) said = null;      // (the page says how it goes)
  else U.sent = false;
  render(true);            // (the page says how the loading goes)
};
DO.again = async () => { U.sent = true; await act("/api/match/again", {}); render(true); };
DO.launch = () => act("/api/match/launch", {});

// The lists over the setup: skins and decals, teams, and the pilots who can be seated.
let picking = null;
function closePick() { $("#pick").style.display = "none"; picking = null; }
function openPick(el, w, html) {
  const r = el.getBoundingClientRect(), s = STAGE.getBoundingClientRect(), k = s.width / 960, P = $("#pick");
  P.style.width = w + "px"; P.innerHTML = html; P.style.display = "block";
  const x = (r.left - s.left) / k, y = (r.bottom - s.top) / k + 3, h = P.offsetHeight;
  P.style.left = Math.min(x, 950 - w) + "px"; P.style.top = (y + h > 535 ? Math.max(4, (r.top - s.top) / k - h - 3) : y) + "px";
}
function pickLivery(key, el, field, pic) {
  const seat = seatOf(key), f = U.schema.seat.find(f => f.key === field);
  openPick(el, 266, `<p class="m">Pod ${key.slice(1)}: ${esc(f.label.toLowerCase())}</p><div>${f.options.map(o => `<button data-do="picked" data-arg="${key},${field},${o[0]}" class="${String(o[0]) === String(seat[field]) ? "on" : ""}" title="${esc(o[1])}" style="background-image:url(${pic(o[0])})"></button>`).join("")}</div>`);
}
DO.pickskin = (key, el) => pickLivery(key, el, "camo", skinPic);
DO.pickdecal = (key, el) => pickLivery(key, el, "unit", decalPic);
DO.pickteam = (key, el) => openPick(el, 160, `<p class="m">Team</p><div class="list">${U.schema.seat.find(f => f.key === "team").options.map(o => `<button class="opt ${String(o[0]) === String(seatOf(key).team) ? "on" : ""}" data-do="picked" data-arg="${key},team,${o[0]}"><span style="color:${TEAM_COLOR[o[0]]}">&#9632;</span> ${esc(o[1])}</button>`).join("")}</div>`);
DO.picked = a => { const [key, field, v] = a.split(","); seatOf(key)[field] = v; closePick(); changed(); };

function pilots(input) {
  const n = input.dataset.pilot, q = input.value.trim().toLowerCase();
  const taken = new Set(podNums().filter(k => String(k) !== n).map(k => U.d.seats[k].pilot.toLowerCase()).filter(Boolean));
  const hits = U.roster.filter(p => !taken.has(p.name.toLowerCase()) && (!q || p.name.toLowerCase().includes(q)));
  picking = { n, first: q && hits.length ? U.roster.indexOf(hits[0]) : -1 };
  const html = hits.map((p, i) => `<button class="opt ${q && !i ? "on" : ""}" data-do="pilot" data-arg="${U.roster.indexOf(p)}">${esc(p.name)}</button>`).join("")
    + (q && !U.roster.some(p => p.name.toLowerCase() === q) ? `<button class="opt guest" data-do="guest">Guest: ${esc(input.value.trim())}</button>` : "")
    + (input.value ? `<button class="opt" data-do="unseat">Empty this pod</button>` : "");
  if (html) openPick(input, 160, `<div class="list">${html}</div>`); else $("#pick").style.display = "none";
}
function seat(n, name, p) {
  const s = U.d.seats[n], ride = p && p.garages && p.garages[U.game];
  s.pilot = name; s.pilot_id = p ? p.id : null;
  if (ride) for (const f of U.schema.seat) if (ride[f.key] !== undefined) s[f.key] = String(ride[f.key]);     // their own 'Mech or racer
  if (document.activeElement) document.activeElement.blur();
  closePick(); changed();
}
document.addEventListener("mousedown", e => { if (e.target.closest("#pick")) e.preventDefault(); });          // (the field keeps the keyboard)
DO.pilot = i => seat(picking.n, U.roster[+i].name, U.roster[+i]);
DO.guest = () => seat(picking.n, $(`[data-pilot="${picking.n}"]`).value.trim(), null);
DO.unseat = () => seat(picking.n, "", null);
document.addEventListener("focusin", e => { if (e.target.dataset.pilot) pilots(e.target); });
document.addEventListener("input", e => {
  const n = e.target.dataset.pilot;
  if (!n) return;
  U.d.seats[n].pilot = e.target.value.trim(); U.d.seats[n].pilot_id = null; U.sent = false;
  const p = U.roster.find(p => p.name.toLowerCase() === U.d.seats[n].pilot.toLowerCase());
  if (p) U.d.seats[n].pilot_id = p.id;                 // (a roster name typed in full is that pilot)
  pilots(e.target); render();
});
document.addEventListener("focusout", e => { if (e.target.dataset.pilot) setTimeout(() => { if (page === "setup" && !(document.activeElement && document.activeElement.dataset.pilot)) { closePick(); render(true); } }, 0); });
document.addEventListener("keydown", e => {
  if (!e.target.dataset || !e.target.dataset.pilot || !picking) return;
  if (e.key === "Enter") { const p = U.roster[picking.first], v = e.target.value.trim(); if (p) seat(picking.n, p.name, p); else seat(picking.n, v, null); }
});

// ------------------------------------------------------------ the match
let mtab = "Players", clockAt = null;
const HD = (cols, right, step, y) => Object.values(cols).map((l, i, a) => hd(right - (a.length - i) * step, y, l, step - 4)).join("");
const NUMS = (cols, r, right, step) => Object.keys(cols).map((k, i, a) => `<span class="n" style="${at(right - (a.length - i) * step, 0, step - 4).replace("top:0px;", "")}">${esc(r[k] ?? "")}</span>`).join("");
// The setup's facts a line each: the mode, the map, the weather...
function facts(m, sc, keys) {
  return !sc ? [] : keys.map(k => sc.settings.find(f => f.key === k)).filter(Boolean).map(f => [f.label, optName(f, m.settings[f.key])]);
}
PAGES.match = {
  title: () => S.match ? game(S.match.game).name : "",
  html: `<div id="tabs"></div><div class="a pane scroll" id="pane" style="left:18px;top:62px;width:673px;height:339px"></div>
    <div class="a green" id="side"><h2 id="ph"></h2><div id="clk"></div><div class="a gauge" id="bar"></div><div class="a" id="mpic"></div><dl></dl></div>`,
  info() {
    const r = S.match.run || {}, gone = Object.keys(S.match.seats).filter(n => S.match.seats[n]).filter(n => { const p = podAt(+n); return !p || !p.online; });
    return r.error ? `<span class="dead">${esc(cap(r.error))}</span>` : gone.length ? `<span class="dead">Pod ${gone.join(", ")} not answering.</span>`
      : S.match.status === "launching" ? "Launching: the pods are starting the match." : "Match running." + (r.live_scores === false ? "<br>The scores come in when the match ends." : "");
  },
  draw() {
    const m = S.match; if (!m) return;
    const r = m.run || {}, sc = SCHEMA[m.game], live = r.live_scores !== false && (r.standings || []).length && m.status === "running";
    const liv = hasLivery(sc), team = isTeamGame(sc, m.settings), veh = sc && sc.seat.find(f => f.key === "vehicle"), ride = game(m.game).kind === "race" ? "Racer" : "'Mech", col = sc && sc.seat.find(f => f.key === "color");
    put($("#tabs"), tabs(["Players", "Log"], mtab, { Players: "Who is in the match.", Log: "What the console and the pods have done." }));
    let html;
    if (mtab === "Log") html = `<pre class="log">${esc((r.log || []).join("\n"))}</pre>`;
    else if (live) {
      html = hd(90, 9, "Pod") + hd(128, 9, "Pilot") + hd(258, 9, ride) + (col ? hd(366, 9, col.label) : "") + HD(m.columns, 655, 62, 9)
        + r.standings.map((x, i, a) => { const s = m.seats[x.pod], h = a.length > 7 ? 38 : 43; return `<div class="ln ${x.cpu ? "cpu" : ""} ${x.place === 1 ? "one" : ""}" style="top:${27 + i * h}px;height:38px"><span class="pl">${x.place ?? ""}</span><b class="m" style="left:89px;font-size:9px">${esc(x.pod)}</b><span class="nm" style="left:127px">${esc(x.pilot)}</span><span class="rd" style="left:257px">${esc(x.vehicle)}</span>${col && s ? `<span style="left:365px">${esc(optName(col, s.color))}</span>` : ""}${NUMS(m.columns, x, 654, 62)}</div>`; }).join("");
    } else {
      const rows = Object.keys(m.seats).filter(n => m.seats[n]).map(n => ({ n, s: m.seats[n], p: podAt(+n) })).concat((Array.isArray(m.settings.bots) ? m.settings.bots : []).map((s, i) => ({ bot: i + 1, s })));
      html = hd(52, 9, "Pod") + hd(128, 9, "Pilot") + hd(258, 9, ride) + (liv ? team ? hd(366, 9, "Team") : hd(366, 9, "Skin") + hd(402, 9, "Decal") : col ? hd(366, 9, col.label) : "") + hd(470, 9, "Status")
        + rows.map((x, i, a) => {
          const h = a.length > 7 ? 38 : 43, in_ = m.status === "running", [c, t] = x.bot ? ["ok", "In match"] : !x.p || !x.p.online ? ["dead", "Not answering"] : x.p.state === "ingame" || in_ ? ["ok", "In match"] : ["wait", "Launching..."];
          const pic = liv && (!x.bot || team) ? liveryOf(x.s, team) : null;
          return `<div class="ln ${x.bot ? "cpu" : ""}" style="top:${27 + i * h}px;height:38px">${lamp(x.bot && !in_ ? "wait" : c, "left:16px")}<b class="m" style="left:51px;font-size:9px">${x.bot ? "CPU" : x.n}</b><span class="nm" style="left:127px">${x.bot ? "Bot " + x.bot : esc(x.s.pilot)}</span><span class="rd" style="left:257px">${x.s.vehicle ? esc(optName(veh, x.s.vehicle)) : "Any"}</span>
            ${pic ? pic.slice(0, 2).map((u, k) => `<i class="a liv" style="${at(366 + 36 * k, 4)}${k ? "" : `background-color:${pic[2]};`}${u ? `background-image:url(${u})` : ""}"></i>`).join("") : col ? `<span style="left:365px">${esc(optName(col, x.s.color))}</span>` : ""}<span class="${x.bot && !in_ ? "wait" : c}" style="left:469px">${x.bot && !in_ ? "Launching..." : t}</span></div>`;
        }).join("");
    }
    put($("#pane"), html);
    clockAt = m.status === "running" && r.remaining != null ? [r.remaining, Date.now(), r.length] : null;
    $("#ph").textContent = m.status === "launching" ? "Launching" : "Time Left"; tick();
    const map = sc && sc.settings.find(f => f.key === "map"), pic = map && (map.options.find(o => String(o[0]) === String(m.settings.map)) || [])[2];
    $("#mpic").style.backgroundImage = `url(${pic || `/art/console/cards/${m.game}.jpg`})`;
    put($("#side dl"), facts(m, sc, ["mode", "map", "env", "time", "night", "weather", "bots"]).filter(([k, v]) => v !== "Off" && v !== "None").map(([k, v]) => `<dt>${esc(k)}</dt><dd>${esc(v)}</dd>`).join(""));
    put($("#acts"), strip("end", "END MATCH", false, "Stops the match on every pod."));
  },
};
function tick() {
  if (page === "settings") return clock();
  if (page !== "match" || !$("#clk")) return;
  const left = clockAt ? Math.max(0, Math.round(clockAt[0] - (Date.now() - clockAt[1]) / 1000)) : null;
  $("#clk").textContent = left === null ? "-:--" : mmss(left); $("#clk").className = left !== null && left < 60 ? "low" : "";
  $("#bar").style.backgroundSize = (left === null ? 100 : Math.min(100, left / (clockAt[2] || left || 1) * 100)) + "% 100%";
}
setInterval(tick, 500);
DO.tab = t => { if (page === "match") mtab = t; else setTab(t); render(true); };
DO.end = async () => { if (await ask("End the Match", "It stops now on every pod, and the results are the scores so far.", "End Match")) act("/api/match/end", {}); };

// ------------------------------------------------------------ the results
let line = 0, resultsOf = "", printer = null, printed = new Set();
PAGES.results = {
  title: () => S.match ? game(S.match.game).name : "Results",
  html: `<div class="a pane scroll" id="pane" style="left:18px;top:38px;width:673px;height:363px"></div><div class="a" id="slot"></div>`,
  enter() { api("/api/printers").then(p => { printer = p.chosen || ""; render(); }).catch(() => {}); },
  info() {
    const r = S.match && S.match.results;
    return !r ? "No results yet." : r.error ? `<span class="dead">${esc(r.error)}</span>` : printer === "" ? `Match over. <span class="wait">No receipt printer chosen yet: Settings, Printer.</span>` : "Match over. Choose a pilot to see the receipt.";
  },
  draw() {
    const m = S.match, r = m && m.results; if (!r) return put($("#pane"), "");
    const rows = r.standings || [], bad = !!r.error, sc = SCHEMA[m.game], liv = hasLivery(sc), team = isTeamGame(sc, m.settings), cols = bad ? {} : m.columns, col = sc && sc.seat.find(f => f.key === "color");
    if (resultsOf !== r.id) { resultsOf = r.id; printed = new Set(); line = Math.max(0, rows.findIndex(x => !x.cpu)); }
    // Team totals: only when every player's team is known (a bot's is not in the pods' record).
    const sums = {}; let all = team;
    if (team) for (const x of rows) { const s = m.seats[x.pod]; if (!s) all = false; else sums[s.team] = (sums[s.team] || 0) + x.score; }
    const order = Object.keys(sums).sort((a, b) => sums[b] - sums[a]), tname = t => optName(sc.seat.find(f => f.key === "team"), t), top = rows[0] || {}, ts = m.seats[top.pod];
    const draw = all ? order.length > 1 && sums[order[0]] === sums[order[1]] : rows.filter(x => x.place === 1).length > 1;
    const pic = bad || draw || !liv ? null : all ? liveryOf({ team: order[0] }, true) : ts ? liveryOf(ts, team) : null;
    const liveryRow = (p, x, y) => p.slice(0, 2).map((u, k) => `<i class="a liv" style="${at(x + 36 * k, y)}${k ? "" : `background-color:${p[2]};`}${u ? `background-image:url(${u})` : ""}"></i>`).join("");
    const h = rows.length > 6 ? 35 : 41;
    put($("#pane"), `<div class="a ${pic ? "pic" : ""}" id="win">${pic ? liveryRow(pic, 14, 9) : ""}<b>${bad ? "Results" : draw ? "" : team && !all ? "First place" : "Winner"}</b><span ${bad ? 'style="color:#ff4a20"' : ""}>${bad ? "No Scores" : draw ? "A Draw" : all ? "Team " + esc(tname(order[0])) : esc(top.pilot)}</span>
        <div class="r2">${all && !bad ? order.map(t => `${esc(tname(t))}: ${sums[t]}`).join(" &nbsp; ") : esc(m.map_name)}</div></div>`
      + hd(14, 60, "Place") + hd(78, 60, "Pod") + hd(128, 60, "Pilot") + hd(258, 60, game(m.game).kind === "race" ? "Racer" : "'Mech") + (liv ? team ? hd(366, 60, "Team") : hd(366, 60, "Skin") + hd(402, 60, "Decal") : col ? hd(366, 60, col.label) : "") + HD(cols, 640, 58, 60)
      + rows.map((x, i) => { const s = m.seats[x.pod], off = x.cpu || bad; return `<button class="ln ${x.cpu ? "cpu" : ""} ${!bad && x.place === 1 ? "one" : ""} ${i === line && !bad ? "pickd" : ""}" ${off ? "disabled" : `data-do="line" data-arg="${i}" data-h="${esc(x.pilot)}: choose to see the receipt."`} style="left:0;width:671px;top:${77 + i * h}px;height:${h}px"><span class="pl">${bad ? "-" : x.place ?? ""}</span><b class="m" style="left:78px;font-size:9px">${esc(x.pod)}</b><span class="nm" style="left:128px">${esc(x.pilot)}</span><span class="rd" style="left:258px">${esc(x.vehicle)}</span>
          ${liv && s ? liveryRow(liveryOf(s, team), 366, h > 40 ? 5 : 3) : col && s ? `<span style="left:366px">${esc(optName(col, s.color))}</span>` : ""}${NUMS(cols, x, 640, 58)}${printed.has(i) ? `<svg style="left:648px" width="15" height="15" fill="none" stroke-width="2" stroke="#2c2"><path d="M3 8l3 4 6-8"/></svg>` : ""}</button>`; }).join(""));
    const mine = rows[line], can = !bad && mine && !mine.cpu;
    put($("#slot"), can ? `<img src="/api/receipt.png?i=${line}&id=${encodeURIComponent(r.id)}" alt="">` : "");
    put($("#acts"), steel("print", "Print Receipt", at(734, 375, 200), { off: !can || !printer, h: can ? `Prints ${mine.pilot}'s receipt.` : "" })
      + steel("change", "Change Setup", at(724, 452, 212), { h: "Change the pilots, the map or the options for the next match." }) + strip("again2", "PLAY AGAIN", false, "Loads the same pilots and settings again."));
  },
};
DO.line = i => { line = +i; render(); };
DO.print = async () => { const i = line; if (await act("/api/print", { i }, `Printing ${S.match.results.standings[i].pilot}'s receipt.`)) { printed.add(i); render(); } };
DO.change = () => openSetup();
DO.again2 = async () => { if (await act("/api/match/again", {}, "Loading the same match again.") && page === "results") { S.match.status = seen = "setup"; openSetup(); } };

// ------------------------------------------------------------ the pods
let pod = 1, ptab = "Status", about = null, draft = null, conf = null, pattern = "Off", poll = 0, reading = null;
const PTABS = { Status: "What the pod is and how it is doing.", Settings: "The pod's screens, boards and graphics.", Screens: "A test pattern on every screen of the pod.", Controls: "Every axis and button, live, as the pod reads them.", Log: "The last lines of the pod's log." };
const ROLE = { "": "As its size says", main: "Main view", mfd: "MFD card (1280x480)", radar: "Radar", aux: "Other (dark)", off: "Not used" };
const GFX = [["fast", "Fast (no sun shadows; for 1 GB cards)"], ["shadows", "Sun shadows"], ["shadows_ao", "Sun shadows and ambient occlusion (slower)"], ["full", "Full (the release's look; slowest on 1 GB cards)"], ["strong", "Strong card (twice the size, 4x MSAA)"]];
const extras = () => S.pods.filter(p => p.online && (!p.num || p.num > S.pod_count || p.warnings.some(w => w.startsWith("two pods"))));
const podUrl = (p, what) => `/api/pod/${encodeURIComponent(p.key)}/${what}`;
const alive = () => { const p = podAt(pod); return p && p.online ? p : null; };
// What the open tab shows, asked of the pod: once for its settings and log, again and again for the rest.
async function ask_pod() {
  clearTimeout(poll);
  const p = alive(), me = page + pod + ptab; if (page !== "pods" || !p) return;
  const same = () => page + pod + ptab === me;
  let next = 0;
  try {
    if (ptab === "Status") { const r = await api(podUrl(p, "status")); if (same()) about = { pod, r }; next = 5000; }
    if (ptab === "Settings" && (!conf || conf.pod !== pod)) { const r = await api(podUrl(p, "settings")); if (same()) conf = { pod, r }; }
    if (ptab === "Log") { const r = await api(podUrl(p, "log?n=200")); if (same()) { about = { pod, log: r.lines }; next = 5000; } }
    if (ptab === "Controls") { const r = await api(podUrl(p, "inputs")); if (same()) { reading = { pod, r }; next = 150; } }
  } catch (e) { if (same()) { reading = { pod, error: e.message }; if (ptab !== "Controls") say(e.message, "dead"); next = 3000; } }
  if (!same()) return;
  if (ptab === "Log") { const el = $("#pane"), end = !about.seenLog; render(); if (end) el.scrollTop = el.scrollHeight; } else render();
  if (next) poll = setTimeout(ask_pod, next);
}
function setTab(t) { if (page === "pods") { ptab = t; about = reading = null; draft = null; conf = null; setTimeout(ask_pod); } else setTab.settings = t; }
setTab.settings = "Center";
const values = () => { const v = conf.r.values, o = { name: v.pod.name, rotate: v.radar.rotate, tiles: v.mfd.tiles, plasma: v.plasma.port, kind: v.plasma.kind, rio: v.controls.rio, gfx: v.graphics.ultimate }; conf.r.monitors.forEach(m => (o["m" + m.n] = v.screens["monitor" + m.n] || "")); return o; };
const wait = t => `<div class="t" style="left:14px;top:16px;color:#9aa394">${esc(t)}</div>`;
const PPANE = {
  Status(p) {
    const L = (l, t, x, y, cls = "") => `<label style="${at(x, y)}">${l}</label><div class="t ${cls}" style="${at(x + 112, y - 1, 218)}white-space:nowrap;overflow:hidden" title="${esc(t)}">${esc(t)}</div>`;
    const r = about && about.r, h = (r && r.health) || {}, vol = S.volume ? S.volume.pods[pod] : 100, up = S.updates && S.updates.version;
    const old = p.version && up && p.version !== up;
    return (r ? L("Computer", r.name, 14, 14) + L("Program", "Version " + r.version, 14, 36) + L("Address", p.address, 14, 58) + L("Running for", `${ago(h.uptime || 0)} (its program ${ago(h.app_uptime || 0)})`, 14, 80) + L("Free disk", h.disk_free_gb + " GB", 14, 102)
      + L("Screens", (h.screens || []).map(s => ROLE[s.role] || s.role).join(", ") || `${(h.monitors || []).length} connected`, 352, 14) + L("Controls", (h.controllers || []).map(c => c.name).join(", ") || "None found", 352, 36, (h.controllers || []).length ? "" : "wait")
      + L("RIO board", h.rio ? h.rio.port + (h.rio.present ? ", present" : ", missing") : "Not set", 352, 58, h.rio && !h.rio.present ? "dead" : "") + L("Plasma sign", h.plasma && h.plasma.port ? h.plasma.port + ", " + h.plasma.kind + (h.plasma.error ? ": " + h.plasma.error : "") : "None found", 352, 80, h.plasma && h.plasma.error ? "dead" : "")
      + L("Errors", p.errors ? p.errors + ", see the log" : "None", 352, 102, p.errors ? "wait" : "") : wait("Asking the pod..."))
      + (old ? steel("update", "Update to " + up, at(212, 32, 130), { h: "Brings this pod to the console's version, about a minute." }) : "")
      + `<div class="hr" style="top:130px"></div><label style="left:14px;top:154px">Volume</label><input class="a" type="range" min="0" max="100" data-ch="podvol" data-live="1" data-arg="${pod}" style="${at(126, 153, 216)}" value="${vol}"><div class="t" style="left:352px;top:153px">${vol}</div><div class="t" style="left:400px;top:153px;color:#9aa394">A share of the center's volume</div>`;
  },
  Settings() {
    if (!conf || conf.pod !== pod) return wait("Asking the pod...");
    const r = conf.r, s = draft || values(), ports = (r.com_ports || []).map(c => [c, c]);
    const left = [["Pod's name", "name"], ...r.monitors.map(m => [`Monitor ${m.n}`, "m" + m.n, r.roles.map(x => [x, ROLE[x] || x]), `${m.w}x${m.h}${m.primary ? ", primary" : ""}`]), ["Radar turned", "rotate", [["0", "Not turned"], ["90", "90 degrees"], ["270", "270 degrees"]]]];
    const right = [["Plasma sign", "plasma", [["auto", "Find its board" + (r.plasma_boards.length ? ` (${r.plasma_boards.join(", ")})` : " (none found)")], ["0", "None"], ...ports]], ["Sign's kind", "kind", [["auto", "As its board says"], ["bitmap", "The Tesla pods' own sign"], ["rects", "An rp2040-plasma board"]]],
      ["RIO board", "rio", [["", "None (the controls by USB)"], ...ports]], ["MFD channels", "tiles"], ["Ultimate's look", "gfx", GFX]];
    const step = left.length > 5 ? 26 : 30, F = (x, st) => ([l, k, o, h], i) => `<label style="${at(x, 15 + i * st)}" ${h ? `data-h="${esc(l + ": " + h)}"` : ""}>${esc(l)}</label>` + (o ? list(o.some(q => String(q[0]) === String(s[k])) ? o : [[s[k], s[k]], ...o], s[k], `data-ch="podset" data-arg="${k}"`, at(x + 112, 12 + i * st, 214)) : `<input class="a" data-podset="${k}" maxlength="40" style="${at(x + 112, 12 + i * st, 214)}" value="${esc(s[k])}">`);
    return left.map(F(14, step)).join("") + right.map(F(352, 30)).join("") + `<div class="t" style="left:352px;top:166px;color:#9aa394">Saving restarts the pod's program, a few seconds.</div>`;
  },
  Screens() {
    const bg = { Bars: "linear-gradient(90deg,#fff 14%,#cc0 14% 28%,#0cc 28% 42%,#0c0 42% 57%,#c0c 57% 71%,#c00 71% 85%,#00c 85%)", Grid: "repeating-linear-gradient(0deg,#ccc 0 1px,transparent 1px 10px),repeating-linear-gradient(90deg,#ccc 0 1px,transparent 1px 10px),#000", White: "#eee", Red: "#c00", Green: "#0a0", Blue: "#00c", Off: "#0b1f1a" }[pattern];
    const sc = (n, x, y, w, h) => `<div class="a scr" style="${at(x, y, w, h)}background:${bg}">${n}</div>`;
    return ["Bars", "Grid", "White", "Red", "Green", "Blue", "Off"].map((n, i) => steel("pattern", n, at(14 + i % 2 * 112, 14 + (i >> 1) * 32, 104), { on: pattern === n, arg: n })).join("")
      + [0, 1, 2].map(i => sc("MFD " + (i + 1), 326 + i * 94, 12, 84, 46)).join("") + sc("Main view", 390, 66, 146, 82) + sc("MFD 4", 296, 84, 84, 46) + sc("MFD 5", 546, 84, 84, 46) + sc("Radar", 433, 154, 60, 34) + `<div class="t" style="left:14px;top:150px;width:240px;color:#9aa394">The plasma sign shows it too. It ends by itself after 30 seconds.</div>`;
  },
  Controls() {
    const r = reading && reading.pod === pod ? reading : null;
    if (!r) return wait("Asking the pod..."); if (r.error) return `<div class="t dead" style="left:14px;top:16px">${esc(r.error)}</div>`;
    if (!r.r.controllers.length) return `<div class="t wait" style="left:14px;top:16px">No controllers: is the pod's stick and throttle plugged in?</div>`;
    let y = 10, html = "";
    for (const c of r.r.controllers) {
      const ax = Object.entries(c.axes), n = c.nbuttons, rows = Math.max(Math.ceil(ax.length / 2) * 18, Math.ceil(n / 12) * 20);
      html += `<div class="t" style="${at(14, y)}color:#48b464">${esc(c.name)} <span style="color:#777">${esc(c.ids)}</span>${c.hat !== null && c.hat !== undefined ? ` <span class="wait">hat ${c.hat / 100}&deg;</span>` : ""}</div>`; y += 20;
      html += ax.map(([a, v], i) => `<label style="${at(14 + i % 2 * 168, y + (i >> 1) * 18)}">${esc(a)}</label><div class="a gauge" style="${at(36 + i % 2 * 168, y + 3 + (i >> 1) * 18, 96)}background-size:${v / 10}% 100%"></div><div class="t" style="${at(138 + i % 2 * 168, y - 1 + (i >> 1) * 18)}">${v}</div>`).join("");
      html += Array.from({ length: n }, (_, i) => `<div class="a scr" style="${at(360 + i % 12 * 25, y - 2 + Math.floor(i / 12) * 20, 22, 17)}border-color:#3f8f5a;background:${c.buttons.includes(i + 1) ? "#ff7a10" : "#0b1f1a"}">${i + 1}</div>`).join("");
      y += rows + 10;
    }
    return html + `<div class="a" style="top:${y}px;height:6px;width:1px"></div>`;
  },
  Log: () => about && about.log ? `<pre class="log" style="font-size:9px;line-height:14px">${esc(about.log.join("\n"))}</pre>` : wait("Asking the pod..."),
};
PAGES.pods = {
  title: () => "Pods",
  html: `<div id="bays"></div><div id="tabs"></div><div class="a pane scroll" id="pane" style="left:18px;top:204px;width:689px;height:197px"></div><div id="cmds"></div>`,
  enter() { if (pod > S.pod_count) pod = 1; about = conf = draft = reading = null; pattern = "Off"; ask_pod(); },
  leave() { clearTimeout(poll); draft = conf = null; },
  info() {
    const p = podAt(pod), [c] = podLook(p), x = extras();
    return c === "dead" ? `<span class="dead">Pod ${pod} is ${p ? "offline" : "not found on the network"}.</span>` : p.warnings.length ? `<span class="wait">Pod ${pod}: ${p.warnings.map(esc).join("<br>")}</span>`
      : (p.service ? `Pod ${pod} is well.` : `Pod ${pod} is out of service: it stays out of matches.`) + (x.length ? `<br><span class="wait">Another pod needs a number.</span>` : "");
  },
  draw(force) {
    const N = podNums().length, pg = Math.floor((pod - 1) / 4), p = podAt(pod), up = p && p.online, x = extras();
    put($("#bays"), [1, 2, 3, 4].map(i => pg * 4 + i).filter(n => n <= N).map((n, j) => {
      const q = podAt(n), [c, w, t] = podLook(q), on = n === pod, live = q && q.online, vol = S.volume ? S.volume.pods[n] : 100;
      const eq = (l, v, bad) => `<span><i>${l}</i>${live ? bad ? `<em class="wait" style="font-style:normal">${v}</em>` : v : "-"}</span>`;
      return `<button class="a bay ${on ? "on" : ""}" data-do="pod" data-arg="${n}" data-h="${esc(live && q.warnings.length ? q.warnings.join("; ") : `Pod ${n}: choose it to see and change it below.`)}" style="left:${18 + j * 236}px"><svg class="f" width="217" height="127" fill="${on ? "#10241a" : "#0b1f1a"}" stroke="${on ? "#ffb040" : "#3f8f5a"}" stroke-width="${on ? 1.6 : 1}"><path d="M4 4H199L213 18V109L199 123H4Z"/></svg><span class="no" ${n > 9 ? 'style="font-size:20px"' : ""}>${n}</span>${lamp(c)}<b class="${c === "off" ? "" : c}">${w}</b><span class="say">${esc(t)}</span>
        <div class="eq">${eq("Screens", live ? q.screens : 0, live && !q.screens)}${eq("Controls", live ? q.controllers || "None" : 0, live && !q.controllers)}${eq("Errors", live ? q.errors || "None" : 0, live && q.errors)}</div><span class="v">Volume</span><div class="gauge" style="background-size:${live ? vol : 0}% 100%"></div></button>`;
    }).join("") + (N > 4 ? steel("podpage", "Back", "left:26px;width:70px;top:15px;height:20px", { off: !pg, arg: -1 }) + `<div class="a m" style="${at(104, 20, 90)}text-align:center;font-size:8.5px;text-shadow:1px 1px #000">${pg * 4 + 1} - ${Math.min(N, pg * 4 + 4)} of ${N}</div>` + steel("podpage", "More", "left:202px;width:70px;top:15px;height:20px", { off: pg * 4 + 4 >= N, arg: 1 }) : "")
      + (x.length ? steel("newpod", x[0].num ? `Pod ${x[0].num} Needs a Number` : "New Pod Found", "left:744px;width:190px;top:15px;height:20px", { h: `${x[0].name} at ${x[0].address}: give it its number.` }) : ""));
    put($("#tabs"), tabs(Object.keys(PTABS), ptab, PTABS, 180));
    put($("#pane"), up ? PPANE[ptab](p) : `<div class="t dead" style="left:14px;top:16px;width:640px">Pod ${pod} ${p ? "does not answer" : "was not found on the network"}.<br><br><span style="color:#e4e8dc">Is its power on, and its network cable in? It joins again by itself when it is back.</span></div>`, force);
    put($("#cmds"), `<div class="a m" style="${at(734, 188, 200)}text-align:center;font-size:10px;color:#ff7a10;text-shadow:1px 1px #000">Pod ${pod}</div>` + [["identify", "Identify", "The pod shows its number on every screen."],
      ["service", p && !p.service ? "Put in Service" : "Out of Service", p && !p.service ? "The pod takes part in matches again." : "Leaves the pod out of matches until it is put back."], ["restartapp", "Restart Program", "Restarts the pod's program, a few seconds."], ["restartpc", "Restart PC", "Restarts the pod's computer, a minute or two."]]
      .map(([a, n, h], i) => steel(a, n, at(734, 212 + i * 37, 200), { off: !up, h, red: i === 3 })).join(""));
    const edit = ptab === "Settings" && !!draft;
    put($("#acts"), steel("undo", "Undo Changes", at(724, 452, 212), { off: !edit, h: "Puts the settings back as the pod has them." }) + strip("save", "SAVE", !edit || !up, "Saves the pod's settings."), force);
  },
};
DO.pod = n => { pod = +n; about = reading = draft = conf = null; pattern = "Off"; render(true); ask_pod(); };
DO.podpage = d => DO.pod(Math.min(podNums().length, (Math.floor((pod - 1) / 4) + +d) * 4 + 1));
DO.identify = () => act(podUrl(alive(), "identify"), { seconds: 8 }, `Pod ${pod} shows its number on every screen.`);
DO.service = () => { const p = alive(); act(podUrl(p, "service"), { in: !p.service }, p.service ? `Pod ${pod} is out of service.` : `Pod ${pod} is back in service.`); };
DO.restartapp = async () => { const n = pod, p = alive(); if (await ask("Restart Program", `Pod ${n} restarts its program, a few seconds.`, "Restart")) act(podUrl(p, "app"), { action: "restart" }, `Pod ${n} is restarting its program.`); };
DO.restartpc = async () => { const n = pod, p = alive(); if (await ask("Restart Pod " + n, "The PC restarts and is back on its screens in a minute or two.", "Restart")) act(podUrl(p, "power"), { action: "restart" }, `Pod ${n} is restarting.`); };
DO.update = async () => { const n = pod, p = alive(), v = S.updates.version; if (await ask("Update Pod " + n, `It takes version ${esc(v)} and restarts its program, about a minute.`, "Update")) act(podUrl(p, "update"), {}, `Pod ${n} is updating.`); };
DO.pattern = async n => { if (await act(podUrl(alive(), "test"), { pattern: n.toLowerCase(), seconds: 30 }, n === "Off" ? `Pod ${pod}: test ended.` : `Pod ${pod} shows ${n === "Bars" || n === "Grid" ? "the " + n.toLowerCase() : n.toLowerCase()} on every screen.`)) { pattern = n; clearTimeout(DO.pattern.t); DO.pattern.t = setTimeout(() => { pattern = "Off"; if (page === "pods") render(); }, 30000); render(); } };
DO.newpod = async () => {
  const x = extras()[0]; let n = String(podNums().find(n => !podAt(n)) || 1);
  const yes = await ask(x.num ? `Pod ${x.num} Needs a Number` : "New Pod", `${esc(x.name)} at ${esc(x.address)} ${x.num ? "has a number that is taken, or more than this center has" : "has no number yet"}.<br>Make it pod number<br>${list(podNums().map(i => [i, i]), n, 'id="num"', at(150, 46, 70))}${steel("idnew", "Identify", at(240, 43, 110), {})}`,
    "Set Number", { sure: false, wire: el => { $("#num", el).onchange = e => (n = e.target.value); DO.idnew = () => api(podUrl(x, "identify"), { seconds: 8 }).catch(() => {}); } });
  if (yes) act(podUrl(x, "config"), { number: +n }, `That pod is Pod ${n} now.`);
};
CHANGE.podvol = (v, n) => act("/api/volume", { pod: +n, level: +v }, `Pod ${n}: volume ${v}.`);
const edit = (k, v) => { draft = draft || values(); draft[k] = v; if (JSON.stringify(draft) === JSON.stringify(values())) draft = null; };
CHANGE.podset = (v, k) => { edit(k, v); render(true); };
document.addEventListener("input", e => {
  if (e.target.dataset.podset) { edit(e.target.dataset.podset, e.target.value); render(); }
  if (e.target.dataset.live) e.target.nextElementSibling.textContent = e.target.value;
});
DO.undo = () => { draft = null; say("Nothing changed."); render(true); };
DO.save = async () => {
  const n = pod, p = alive(), d = draft, mons = conf.r.monitors;
  if (!d || !await ask("Save Settings", `Pod ${n} restarts its program to use its new settings, a few seconds.`, "Save")) return;
  const screens = {}; mons.forEach(m => (screens["monitor" + m.n] = d["m" + m.n]));
  const r = await act(podUrl(p, "settings"), { values: { pod: { name: d.name }, screens, radar: { rotate: d.rotate }, mfd: { tiles: d.tiles }, plasma: { port: d.plasma, kind: d.kind }, controls: { rio: d.rio }, graphics: { ultimate: d.gfx } } }, `Pod ${n} restarts with its new settings.`);
  if (r) { draft = conf = null; render(true); setTimeout(ask_pod, 6000); }
};

// ------------------------------------------------------------ the settings
let service = false, prn = null;
const STABS = { Center: "The pods, the spectator's camera and the pilots server.", Sound: "The center's volume, and each pod's share of it.", Printer: "The receipt printer.", Updates: "New versions, from a USB stick.", Service: "For whoever looks after the machines." };
const fld = (l, y, h, note) => `<label style="left:16px;top:${y + 3}px">${l}</label>${h}<div class="note" style="${at(180, y + 25, 470)}">${note}</div>`, hr = y => `<div class="hr" style="top:${y}px"></div>`;
const job = () => { const j = (S.updates && S.updates.job) || {}; return { ...j, busy: ["copying", "pods", "console"].includes(j.step) }; };
const online = () => { const sv = S.server || {}; return sv.online === true || (sv.online == null && (sv.roster || {}).source === "server"); };
const SPANE = {
  Center() {
    const sv = S.server || {}, ro = sv.roster || {}, ok = online(), when = ro.at ? new Date(ro.at * 1000).toLocaleString("en-US", { dateStyle: "short", timeStyle: "short" }) : "";
    return fld("Pods in this center", 18, list(Array.from({ length: S.max_pods || 16 }, (_, i) => [i + 1, i + 1]), S.pod_count, 'data-ch="count"', at(180, 18, 200)), "Numbered from 1 up. Each pod's own number is set on the Pods page.") + hr(84)
      + fld("Spectator camera", 102, list([["0", "Off"], ["1", "On"]], S.camera ? "1" : "0", 'data-ch="camera"', at(180, 102, 200)), "Firestorm and Ultimate: the game's own camera ship on the spectator's screen. It follows the battle and shows the pilot it watches, the scores and the clock. It runs a second copy of the game on this PC. The next setup starts it.") + hr(207)
      + fld("Pilots server", 225, lamp(ok ? "ok" : sv.online === false ? "dead" : "wait", at(180, 225)) + `<div class="t ${ok ? "ok" : sv.online === false ? "dead" : "wait"}" style="left:206px;top:226px">${ok ? "Connected" : sv.online === false ? "Not answering" + (when ? ": seating from the copy of " + esc(when) : "") : "Checking..."}</div>`,
        `${esc(sv.url || "")}<br>${sv.queue ? `<span class="wait">${sv.queue} match result${sv.queue === 1 ? "" : "s"} waiting to upload.</span>` : "Every result uploaded."}<br>Pilots, their garages and stats live on the server. The console keeps a copy, and holds the results for it while it is away.`);
  },
  Sound() {
    const v = S.volume || { centre: 80, pods: {} }, two = podNums().length > 7;
    const row = (l, x, y, w, val, arg) => `<label style="${at(x, y + 2)}">${l}</label><input class="a" type="range" min="0" max="100" data-live="1" data-ch="${arg ? "podvol" : "volume"}" data-arg="${arg}" style="${at(two && arg ? x + 60 : 180, y, w)}" value="${val}"><div class="t" style="${at(two && arg ? x + 262 : 576, y + 1)}">${val}</div>`;
    return row("Center volume", 16, 20, 380, v.centre, "") + `<div class="note" style="left:180px;top:45px">Every pod's sound. Each pod's own level is a share of this.</div>` + hr(84)
      + podNums().map((n, i) => row("Pod " + n, two ? 16 + (i >> 3) * 326 : 16, 100 + (two ? i % 8 : i) * 29, two ? 190 : 380, v.pods[n] ?? 100, n)).join("");
  },
  Printer: () => !prn ? wait("Looking for printers...") : fld("Printer", 18, list([["", "None"], ...prn.printers.map(n => [n, n])], prn.chosen || "", 'data-ch="printer"', at(180, 18, 280)), "A thermal receipt printer, installed in Windows. Each player's receipt prints from the results.") + hr(84)
    + fld("Paper", 102, list([["576", "80 mm"], ["384", "58 mm"]], prn.width || 576, 'data-ch="paper"', at(180, 102, 280)), "The width of the roll."),
  Updates() {
    const u = S.updates || {}, j = job(), f = u.found, step = { copying: "Copying it onto the console...", pods: "The pods are updating...", console: "The console restarts into it...", done: "Done.", failed: "Failed: " + (j.error || "") }[j.step];
    return `<label style="left:16px;top:18px">This console</label><div class="t" style="left:180px;top:17px">Version ${esc(u.version || S.version)}</div>` + podNums().map((n, i) => {
      const p = podAt(n), w = (j.pods && j.pods[n]) || (p && p.updating && p.updating.step) || "";
      return `<label style="${at(16 + (i >> 3) * 326, 44 + i % 8 * 20)}">Pod ${n}</label><div class="t" style="${at(i >> 3 ? 420 : 180, 43 + i % 8 * 20)}">${p ? "Version " + esc(p.version || "?") : "Not found"}${p && !p.online ? ' <span class="dead">(offline)</span>' : ""}${w ? ` <span class="wait">${esc(w)}</span>` : ""}</div>`;
    }).join("") + hr(214) + (f ? `<div class="t ok" style="${at(16, 230, 630)}">Version ${esc(f.version)} is on the USB stick${f.notes ? ": " + esc(f.notes) : "."}</div>${steel("install", "Install Version " + f.version, at(16, 256, 220), { off: j.busy })}<div class="note" style="${at(16, 288, 630)}">The pods update first, each restarting, about a minute. Then this console restarts into it. Not during a match.</div>`
      : `<div class="note" style="${at(16, 230, 630)}">Plug in a USB stick with an update to install it here and on the pods.</div>`) + (step ? `<div class="t ${j.step === "failed" ? "dead" : "wait"}" style="${at(250, 261, 410)}">${esc(step)}</div>` : "");
  },
  Service: () => `<div class="t" style="${at(16, 18, 630)}">These close the console's own screen. Not during a match.</div>` + steel("restartconsole", "Restart the Console", at(16, 52, 220), { h: "Closes the console and starts it again." }) + steel("exit", "Exit to Windows", at(16, 88, 220), { red: true, h: "Closes the console and opens the Windows desktop." }),
};
PAGES.settings = {
  title: () => "Settings",
  html: `<div id="tabs"></div><div class="a pane scroll" id="pane" style="left:18px;top:62px;width:673px;height:339px"></div><div class="a green" id="stat"></div>`,
  enter() { api("/api/printers").then(p => { prn = p; render(); }).catch(() => {}); },
  leave() { if (setTab.settings === "Service") setTab.settings = "Center"; },
  info: () => "Changes here are used at once.",
  draw(force) {
    const t = setTab.settings, cur = game(S.game);
    put($("#tabs"), tabs(Object.keys(STABS).filter(k => k !== "Service" || service), t, STABS));
    put($("#pane"), SPANE[t](), force);
    const here = podNums().filter(n => { const p = podAt(n); return p && p.online; }).length;
    put($("#stat"), `<div>Center Status<b class="big" id="now"></b></div><div>Pods online<b>${here} of ${podNums().length}</b></div><div>Pilots server<b style="color:${online() ? "#35e035" : "#ff4a20"}">${online() ? "Connected" : "Not answering"}</b></div><div>Now playing<b>${cur ? esc(cur.name) : "None"}</b></div><div>Console version<b>${esc(S.version)}</b></div>`);
    clock();
  },
};
function clock() { const c = $("#now"); if (c) c.textContent = new Date().toLocaleTimeString("en-US", { hour: "numeric", minute: "2-digit" }); }
CHANGE.count = v => act("/api/centre/pods", { pods: +v }, `The center has ${v} pod${v === "1" ? "" : "s"}.`);
CHANGE.volume = v => act("/api/volume", { centre: +v }, `Center volume ${v}.`);
CHANGE.printer = async v => { if (await act("/api/printer", { name: v }, v ? "Receipt printer set." : "No receipt printer.")) prn.chosen = printer = v; render(true); };
CHANGE.paper = async v => { if (await act("/api/printer", { width: v }, "Paper width set.")) prn.width = +v; render(true); };
DO.install = async () => { const v = S.updates.found.version; if (await ask("Install Version " + v, "The pods update first, then this console restarts into it.", "Install")) act("/api/update/install", {}, "Installing..."); };
DO.restartconsole = async () => { if (await ask("Restart the Console", "The console closes and starts again, a few seconds.", "Restart")) act("/api/console/app", { action: "restart" }, "Restarting the console."); };
DO.exit = async () => { if (await ask("Exit to Windows", "The console closes and the Windows desktop opens. Restart the PC to come back.", "Exit")) act("/api/console/app", { action: "exit" }, "Closing the console."); };
