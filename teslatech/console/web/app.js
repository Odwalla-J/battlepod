// The console kiosk: the five games, the chosen game, the pods' health and
// the settings. Live state comes from the engine (console/main.py) over
// /api/events; every action is a POST to it.
import { createStage } from "./stage.js";

const $ = (s, el = document) => el.querySelector(s);
const $$ = (s, el = document) => [...el.querySelectorAll(s)];
const esc = s => String(s ?? "").replace(/[&<>"]/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));

const BLURB = {
  redplanet: "Hover-racing on Mars. Thread the canals, steal the line, boost past the pack and survive to the flag.",
  rp4: "The 2012 Tesla edition: eleven tracks, twenty-six racers, day and night, and the Martian Death Race.",
  bt3: "The Tesla 3.0 classic: 'Mech against 'Mech in the original pods, on the original cockpit.",
  firestorm: "BattleTech: Firestorm as it shipped: the MechWarrior 4 era pod game, five MFDs and all.",
  ultimate: "Firestorm rebuilt: high-definition worlds, new lighting and shadows, and the Mercenaries 'Mechs.",
};
const STATE = { idle: "Idle", selected: "Awaiting setup", setup: "Set up - stand by", launching: "Launching",
  ingame: "In game", ended: "Match over" };

let S = null;                   // the engine's state, as last pushed
// The centre's pods, 1..N (Settings: up to 16; 4 by default). Their grids
// take up to 8 a row.
const podNums = () => Array.from({ length: (S && S.pod_count) || 4 }, (_, i) => i + 1);
function podColumns() {
  const n = podNums().length;
  document.documentElement.style.setProperty("--pod-cols", String(n <= 8 ? n : 8));
  document.body.classList.toggle("pods-many", n > 8);          // two rows along the bottom
  document.documentElement.style.setProperty("--pod-card-cols", String(Math.min(n, 6)));    // the Pods screen's cards
}
let screen = "home", focus = 0, service = false;
const stage = createStage($("#stage"));

// ------------------------------------------------------------ talking to the engine
async function api(path, body) {
  const r = await fetch(path, body === undefined ? {} : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(j.error || ("HTTP " + r.status));
  return j;
}
async function act(path, body, ok) {
  try { const r = await api(path, body); if (ok || r.message) toast(r.message || ok); return r; }
  catch (e) { toast(e.message, true); }
}
function toast(msg, bad) {
  const t = $("#toast");
  t.textContent = msg; t.className = bad ? "bad" : ""; t.hidden = false;
  clearTimeout(toast.t); toast.t = setTimeout(() => (t.hidden = true), bad ? 5000 : 2600);
}
function modal(html, onclose) {
  $("#modal-body").innerHTML = html; $("#modal").hidden = false;
  modal.onclose = onclose;
}
function closeModal() { $("#modal").hidden = true; if (modal.onclose) modal.onclose(); modal.onclose = null; }
$("#modal-x").onclick = closeModal;
$("#modal").addEventListener("pointerdown", e => { if (e.target.id === "modal") closeModal(); });
function confirmBox(title, text, yes, danger) {
  return new Promise(res => {
    modal(`<h3>${esc(title)}</h3><p>${esc(text)}</p><div class="row" style="margin-top:22px">
      <button class="big ${danger ? "danger" : "primary"}" id="c-yes">${esc(yes)}</button><button class="big ghost" id="c-no">Cancel</button></div>`,
      () => res(false));
    $("#c-yes").onclick = () => { modal.onclose = null; closeModal(); res(true); };
    $("#c-no").onclick = closeModal;
  });
}

// The start: a few lines of a boot sequence while the first state arrives.
(function boot() {
  const el = document.getElementById("boot");
  const lines = ["BIOS SHADOW .......... OK", "MEMORY TEST  640K ..... OK", "LOADING COMMAND CONSOLE",
    "POD LINK ............. SCANNING", "TACTICAL DISPLAY ..... ONLINE", "", "READY."];
  let i = 0;
  const step = () => {
    if (i < lines.length) { el.textContent += lines[i++] + "\n"; setTimeout(step, 110); }
    else setTimeout(() => { el.classList.add("gone"); setTimeout(() => el.remove(), 400); }, 250);
  };
  el.addEventListener("click", () => (i = lines.length));
  step();
})();

const es = new EventSource("/api/events");
es.onmessage = e => { const first = !S; S = JSON.parse(e.data); podColumns(); if (first) start(); render(); };

// ------------------------------------------------------------ screens
function go(name) {
  screen = name;
  $$(".screen").forEach(s => s.classList.toggle("on", s.id === name));
  $$("#nav button").forEach(b => b.classList.toggle("on", b.dataset.go === name || ((name === "game" || name === "setup") && b.dataset.go === "home")));
  stage.place(name === "home" || name === "game" ? 0.3 : 0.5);
  document.body.classList.toggle("dim", name === "pods" || name === "settings" || name === "setup");
  if (name === "settings") loadPrinters();
  render();
}
$$("#nav button").forEach(b => (b.onclick = () => go(b.dataset.go === "home" && S && S.game ? "game" : b.dataset.go)));

function game(id) { return S.games.find(g => g.id === id); }
function rgb(g) { return g ? g.colour.join(", ") : "106, 168, 224"; }

function start() {
  stage.setModels(S.models);
  focus = Math.max(0, S.games.findIndex(g => g.id === S.game));
  const h = location.hash.slice(1);         // #pods, #settings: a screen to open on (for testing)
  go(["home", "game", "pods", "settings"].includes(h) ? h : S.game ? "game" : "home");
  if (h === "setup" && S.game) openSetup();
}

function render() {
  if (!S) return;
  const cur = S.game && game(S.game);
  document.documentElement.style.setProperty("--accent", cur ? `rgb(${rgb(cur)})` : "#6aa8e0");
  document.documentElement.style.setProperty("--accent-rgb", rgb(cur));
  $("#now-game").innerHTML = cur ? `Now playing &nbsp;<b>${esc(cur.name)}</b>` : "No game chosen";
  // what the stage shows: the focused game at home, else the chosen one
  stage.show(screen === "home" ? S.games[focus] : cur || S.games[focus]);
  renderPodbar();
  if (screen === "home") renderHome();
  if (screen === "game") renderGame();
  if (screen === "pods") renderPods();
  if (screen === "settings") {
    $("#version").textContent = S.version;
    if (S.volume && document.activeElement !== vol) { vol.value = S.volume.centre; $("#vol-all-v").textContent = S.volume.centre; }
    renderUpdates();
    if (document.activeElement !== $("#camera")) $("#camera").value = S.camera ? "1" : "0";
  if (!$("#pod-count").options.length)
    $("#pod-count").innerHTML = Array.from({ length: S.max_pods || 16 }, (_, i) => `<option>${i + 1}</option>`).join("");
  if (document.activeElement !== $("#pod-count")) $("#pod-count").value = String(S.pod_count || 4);
    const sv = S.server || {}, ro = sv.roster || {};
    const since = t => t ? new Date(t * 1000).toLocaleString([], { dateStyle: "short", timeStyle: "short" }) : "";
    const ok = sv.online === true || (sv.online == null && ro.source === "server");
    $("#server-status").innerHTML = `<div><span class="dot ${ok ? "ok" : "warn"}" style="display:inline-block;vertical-align:middle;margin-right:10px"></span>
      ${ok ? "Connected" : sv.online === false ? "Not answering" + (ro.at ? ": seating from the copy of " + esc(since(ro.at)) : "") : "Checking..."}</div>
      <div style="color:var(--muted);font-size:15px">${esc(sv.url || "")}</div>
      <div>${sv.queue ? `<b style="color:var(--warn)">${sv.queue} match result${sv.queue === 1 ? "" : "s"} waiting to upload</b>` : "Every result uploaded"}</div>`;
  }
  renderStray();
  const anyWarn = S.pods.some(p => !p.online || p.warnings.length);
  $("#nav-pods-warn").hidden = !anyWarn;
}

// Pods in a game the console is not running (it restarted mid-match): one button puts them right.
function renderStray() {
  let bar = $("#stray");
  const st = S.stray || [];
  if (!st.length) { if (bar) bar.remove(); return; }
  if (!bar) {
    bar = document.createElement("div");
    bar.id = "stray";
    bar.className = "panel stray";
    document.body.appendChild(bar);
  }
  const html = `<h2>Attention</h2><p>Pod${st.length > 1 ? "s" : ""} ${st.join(", ")} ${st.length > 1 ? "are" : "is"} still in a game this console is not running.</p>
    <button class="big primary" id="stray-reset">Back to the splash</button>`;
  if (bar.dataset.html !== html) {
    bar.dataset.html = html; bar.innerHTML = html;
    $("#stray-reset").onclick = () => act("/api/pods/reset", {});
  }
}

// ---- home: the five games
function renderHome() {
  const ol = $("#games");
  if (ol.children.length !== S.games.length) {
    ol.innerHTML = S.games.map((g, i) => `<li class="game" data-i="${i}" data-n="${String(i + 1).padStart(2, "0")}" style="--c: rgb(${rgb(g)}); --crgb: ${rgb(g)}">
      <div class="name">${esc(g.name)}</div><div class="kind">${g.kind === "race" ? "Racing" : "'Mech combat"}</div>
      <div class="more"><p>${esc(BLURB[g.id] || "")}</p><button class="big primary" data-play="${g.id}">Play ${esc(g.name)}</button></div></li>`).join("");
    $$(".game", ol).forEach(li => {
      li.addEventListener("pointerenter", () => setFocus(+li.dataset.i));
      li.addEventListener("click", e => { if (!e.target.dataset.play) setFocus(+li.dataset.i); });
    });
    $$("[data-play]", ol).forEach(b => (b.onclick = () => choose(b.dataset.play)));
  }
  $$(".game", ol).forEach((li, i) => {
    li.classList.toggle("focus", i === focus);
    li.classList.toggle("current", S.games[i].id === S.game);
    const b = $("[data-play]", li);
    b.textContent = S.games[i].id === S.game ? "Back to " + S.games[i].name : "Play " + S.games[i].name;
  });
}
function setFocus(i) {
  if (i === focus) return;
  focus = (i + S.games.length) % S.games.length;
  render();
}
async function choose(id) {
  if (id !== S.game) {
    const r = await act("/api/select", { game: id });
    if (!r) return;
    S.game = id;
  }
  go("game");
}

// ---- the chosen game
function renderGame() {
  const g = game(S.game);
  if (!g) { go("home"); return; }
  $("#game-name").textContent = g.name;
  $("#game-blurb").textContent = BLURB[g.id] || "";
  renderMatch(g);
  $("#game-pods").innerHTML = podNums().map(n => {
    const p = S.pods.find(p => p.num === n);
    const [cls, txt] = podLook(p, g);
    return `<li><span class="dot ${cls}"></span><span class="n">POD ${n}</span><span class="s">${esc(txt)}</span></li>`;
  }).join("");
}
$("#change-game").onclick = () => go("home");
$("#clear-game").onclick = async () => {
  if (await confirmBox("No game", "Every pod goes back to its idle screen.", "No game")) {
    await act("/api/select", { game: null }); S.game = null; go("home");
  }
};

// ---- the match on the game screen: set up, launch, follow, results
const PHASE = { starting: "Starting the games", connecting: "Starting the games", loading: "Loading the track",
  launching: "Launching", running: "Racing", ended: "Over" };
let countdownAt = null;     // [seconds left, when the engine said so]
function fmtTime(s) { return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0"); }

function seatsList(m) {
  const sc = SETUP && SETUP.game === m.game ? SETUP.schema : null;
  const name = (key, v) => {
    const f = sc && sc.seat.find(f => f.key === key);
    const o = f && f.options.find(o => o[0] === v);
    return o ? o[1] : v;
  };
  return `<ul class="match-seats">${podNums().map(n => {
    const s = m.seats[n];
    return `<li><b>POD ${n}</b>${s ? `${esc(s.pilot)} &middot; <span style="color:var(--muted)">${esc(name("vehicle", s.vehicle))}, ${esc(s.color || "")}</span>` : `<span style="color:var(--dim)">empty</span>`}</li>`;
  }).join("")}</ul>`;
}
function board(rows, final, columns) {
  const cols = Object.entries(columns || { score: "Score" });
  const ride = (game(S.game) || {}).kind === "race" ? "Racer" : "'Mech";
  return `<table class="board"><tr><th>${final ? "Place" : "#"}</th><th>Pod</th><th>Pilot</th><th>${ride}</th>${cols.map(([k, l]) => `<th style="text-align:right">${esc(l)}</th>`).join("")}${final ? "<th></th>" : ""}</tr>
    ${rows.map(r => `<tr class="${r.place === 1 ? "first" : ""} ${r.cpu ? "cpu" : ""}"><td class="place">${r.place ?? ""}</td><td>${esc(r.pod)}</td><td>${esc(r.pilot)}</td><td>${esc(r.vehicle)}</td>
      ${cols.map(([k]) => `<td class="num">${r[k] ?? ""}</td>`).join("")}
      ${final ? (r.cpu ? "<td></td>" : `<td><button class="small" data-print="${rows.indexOf(r)}">Print</button></td>`) : ""}</tr>`).join("")}</table>`;
}
function renderMatch(g) {
  const el = $("#match-panel"), m = S.match && S.match.game === g.id ? S.match : null;
  const busy = m && (m.status === "launching" || m.status === "running");
  $("#game-nav").hidden = !!busy;
  let html;
  if (!S.playable.includes(g.id))
    html = `<div class="panel muted-panel"><h2>Match setup</h2><p>The pods show ${esc(g.name)}'s splash. Setting its matches up from here comes next.</p></div>`;
  else if (!m)
    html = `<div class="panel"><h2>Next match</h2><p style="color:#b9c3cd;font-size:18px;margin:0 0 16px">Seat the pilots and set the race up.</p>
      <button class="big primary" data-m="setup">Set up a match</button></div>`;
  else if (m.status === "setup") {
    const r = m.run || (m.prep_error ? { phase: "failed", error: m.prep_error, log: [] } : null), prep = r && r.phase !== "ready" ? r : null;
    const head = !r || r.phase === "ready" ? "Ready to launch" : r.phase === "failed" ? "Not ready" : "Getting the pods ready";
    html = `<div class="panel"><h2>${head}</h2>${seatsList(m)}
      ${prep ? (prep.error ? `<p class="err">${esc(prep.error)}</p>` : `<div class="phase">Starting the game on the pods&hellip;</div>`)
        + `<pre class="runlog">${esc((prep.log || []).join("\n"))}</pre>` : ""}
      <div class="row"><button class="big primary" data-m="launch" ${prep ? "disabled" : ""}>Launch</button>
      ${prep && prep.error ? `<button class="big" data-m="resend">Try again</button>` : ""}<button class="big ghost" data-m="setup">Change setup</button></div></div>`;
  }
  else if (m.status === "launching") {
    const r = m.run || {};
    html = `<div class="panel"><h2>Launching</h2><div class="phase">${esc(PHASE[r.phase] || "Starting")}&hellip;</div>
      ${r.error ? `<p class="err">${esc(r.error)}</p>` : ""}<pre class="runlog">${esc((r.log || []).join("\n"))}</pre>
      <button class="big danger" data-m="end">Stop</button></div>`;
  } else if (m.status === "running") {
    const r = m.run || {};
    countdownAt = r.remaining != null ? [r.remaining, Date.now()] : null;
    html = `<div class="panel"><h2>${(game(m.game) || {}).kind === "race" ? "Racing" : "In battle"}</h2><div class="countdown" id="countdown">${r.remaining != null ? fmtTime(r.remaining) : ""}</div>
      ${r.live_scores === false ? `<p class="note" style="margin:0 0 10px">This game gives its scores when the match ends: the line-up until then.</p>` : ""}
      ${board(r.standings || [], false, m.columns)}<button class="big danger" data-m="end">End match</button></div>`;
  } else {
    const res = m.results || {};
    html = `<div class="panel"><h2>Results</h2>${res.error ? `<p class="err">${esc(res.error)}</p>` : ""}
      ${res.error ? board((res.standings || []).map(x => ({ pod: x.pod, pilot: x.pilot, vehicle: x.vehicle, cpu: x.cpu })), false, m.columns)
        : board(res.standings || [], true, m.columns)}
      <div class="row"><button class="big primary" data-m="again">New match</button><button class="big ghost" data-m="setup">Change setup</button></div></div>`;
  }
  if (el.dataset.html !== html) {
    el.dataset.html = html; el.innerHTML = html;
    $$("[data-m]", el).forEach(b => (b.onclick = () => matchAction(b.dataset.m)));
    $$("[data-print]", el).forEach(b => (b.onclick = () => printPreview(+b.dataset.print)));
  }
}
setInterval(() => {
  const c = $("#countdown");
  if (c && countdownAt) c.textContent = fmtTime(Math.max(0, Math.round(countdownAt[0] - (Date.now() - countdownAt[1]) / 1000)));
}, 500);

// A player's receipt: its preview, and Print.
async function printPreview(i) {
  const pr = await api("/api/printers").catch(() => ({}));
  const row = ((S.match.results || {}).standings || [])[i] || {};
  modal(`<h3>Receipt: ${esc(row.pilot)}</h3>
    <div style="display:flex;gap:28px;align-items:flex-start">
      <img src="/api/receipt.png?i=${i}&t=${Date.now()}" style="width:300px;background:#fff;border-radius:6px">
      <div style="min-width:260px">
        <p>${pr.chosen ? `Prints on <b>${esc(pr.chosen)}</b>.` : "No receipt printer chosen yet: Settings, Receipt printer."}</p>
        <div class="row"><button class="big primary" id="do-print" ${pr.chosen ? "" : "disabled"}>Print</button></div>
      </div></div>`);
  $("#do-print").onclick = async () => { if (await act("/api/print", { i }, "Printing the receipt")) closeModal(); };
}

async function matchAction(a) {
  if (a === "setup") return openSetup();
  if (a === "launch") return act("/api/match/launch", {});
  if (a === "again") return act("/api/match/again", {});
  if (a === "resend") return act("/api/match/again", {});
  if (a === "end" && await confirmBox("End the match", "The race stops now, and the results are what the scores are.", "End the match", true))
    act("/api/match/end", {});
}

// ---- the setup screen
let SETUP = null, ROSTER = [];
async function openSetup() {
  let su, pl;
  try { [su, pl] = await Promise.all([api("/api/setup/" + S.game), api("/api/pilots")]); }
  catch (e) { toast(e.message, true); return; }
  SETUP = su; ROSTER = pl.pilots || [];
  if (pl.server && pl.server.roster && pl.server.roster.source !== "server")
    toast("The pilots server is not answering: seating from the console's copy", true);
  const cur = S.match && S.match.game === S.game ? S.match : null;
  SETUP.draft = { settings: Object.assign({}, cur ? cur.settings : su.settings), seats: {} };
  for (const n of podNums()) {
    const d = su.seats[n].defaults, prev = cur ? cur.seats[n] : su.seats[n].last;
    SETUP.draft.seats[n] = Object.assign({}, d, prev || {}, prev ? {} : { pilot: "" });
  }
  buildSetup();
  go("setup");
}
function choiceSelect(f, v, attrs, opts) {
  return `<select ${attrs}>${(opts || f.options).map(o => `<option value="${esc(o[0])}" ${String(o[0]) === String(v) ? "selected" : ""}>${esc(o[1])}</option>`).join("")}</select>`;
}
// A field's choices: those that go with another's value (filter_by: a map that has the mode).
function optionsOf(f, settings) {
  if (!f.filter_by) return f.options;
  const by = settings[f.filter_by];
  return f.options.filter(o => !o[3] || o[3].includes(String(by)));
}
function picOf(f, v) { const o = f.options.find(o => o[0] === v); return o && o[2] ? o[2] : ""; }
function buildSetup() {
  const sc = SETUP.schema, d = SETUP.draft, g = game(S.game);
  $("#setup-title").textContent = g.name;
  $("#setup-fields").innerHTML = sc.settings.map(f => {
    const v = d.settings[f.key];
    if (f.type === "toggle")
      return `<label class="field toggle"><input type="checkbox" data-set="${f.key}" ${v === "1" ? "checked" : ""}> ${esc(f.label)}${f.help ? ` <small>- ${esc(f.help)}</small>` : ""}</label>`;
    const pic = picOf(f, v), opts = optionsOf(f, d.settings);
    if (opts.length && !opts.some(o => String(o[0]) === String(v))) d.settings[f.key] = opts[0][0];
    const help = f.help && typeof f.help === "object" ? f.help[v] : null;
    return `<label class="field"><span>${esc(f.label)}</span>${choiceSelect(f, d.settings[f.key], `data-set="${f.key}"`, opts)}${help ? `<small>${esc(help)}</small>` : ""}
      ${f.options.some(o => o[2]) ? `<div class="map-frame"><img class="map-pic" data-pic="${f.key}" src="${esc(pic)}" ${pic ? "" : "hidden"} onerror="this.hidden=true"></div>` : ""}</label>`;
  }).join("");
  $$("[data-set]").forEach(el => el.addEventListener("change", () => {
    d.settings[el.dataset.set] = el.type === "checkbox" ? (el.checked ? "1" : "0") : el.value;
    if (sc.settings.some(f => f.filter_by === el.dataset.set || (f.help && typeof f.help === "object" && f.key === el.dataset.set)))
      return buildSetup();          // the maps of this mode, its description
    const img = $(`[data-pic="${el.dataset.set}"]`);
    if (img) { const p = picOf(sc.settings.find(f => f.key === el.dataset.set), el.value); img.hidden = !p; if (p) img.src = p; }
  }));
  $("#setup-seats").innerHTML = podNums().map(n => {
    const st = d.seats[n], p = S.pods.find(p => p.num === n), [cls, txt] = podLook(p, g);
    const vf = sc.seat.find(f => f.key === "vehicle"), others = sc.seat.filter(f => f.key !== "vehicle");
    return `<div class="seat ${st.pilot ? "" : "empty"}" data-n="${n}">
      <div class="seat-head"><span class="num">${n}</span><span class="dot ${cls}"></span><span class="podstate">${esc(txt)}</span></div>
      <div class="pilot-pick"><input type="text" placeholder="Pilot: search, or type a guest's name" value="${esc(st.pilot)}" maxlength="${sc.name_len || 20}" spellcheck="false" autocomplete="off">
        <button class="clear" title="Empty this pod">&times;</button><div class="suggest" hidden></div></div>
      <div class="seat-fields">
        ${vf ? `<div class="ride"><label class="field"><span>${esc(vf.label)}</span>${choiceSelect(vf, st.vehicle, `data-seat="vehicle"`)}</label>
          <img class="ride-pic" src="${esc(picOf(vf, st.vehicle))}" onerror="this.style.visibility='hidden'" onload="this.style.visibility=''"></div>` : ""}
        ${others.map(f => `<label class="field"><span>${esc(f.label)}</span>${choiceSelect(f, st[f.key], `data-seat="${f.key}"`)}</label>`).join("")}
      </div></div>`;
  }).join("");
  $$("#setup-seats .seat").forEach(card => wireSeat(card, +card.dataset.n));
}
function wireSeat(card, n) {
  const d = SETUP.draft, st = d.seats[n], input = $("input", card), box = $(".suggest", card), sc = SETUP.schema;
  const setPilot = (name, pilot) => {
    st.pilot = name; st.pilot_id = pilot ? pilot.id : null;
    const prim = pilot && pilot.garages && pilot.garages[S.game];
    if (prim) for (const f of sc.seat) if (prim[f.key] !== undefined) st[f.key] = prim[f.key];
    input.value = name; box.hidden = true; card.classList.toggle("empty", !name);
    if (prim) buildSetup();
  };
  const show = () => {
    const q = input.value.trim().toLowerCase();
    const taken = new Set(Object.entries(d.seats).filter(([k, v]) => +k !== n && v.pilot).map(([k, v]) => v.pilot.toLowerCase()));
    const hits = ROSTER.filter(p => !taken.has(p.name.toLowerCase()) && (!q || p.name.toLowerCase().includes(q))).slice(0, 8);
    const exact = ROSTER.some(p => p.name.toLowerCase() === q);
    box.innerHTML = hits.map((p, i) => `<div data-i="${ROSTER.indexOf(p)}" class="${i === 0 ? "on" : ""}">${esc(p.name)}</div>`).join("")
      + (q && !exact ? `<div data-guest="1" class="guest">Seat &ldquo;${esc(input.value.trim())}&rdquo; as a guest</div>` : "");
    box.hidden = !box.children.length;
    $$("div", box).forEach(el => el.addEventListener("pointerdown", e => {
      e.preventDefault();
      if (el.dataset.guest) setPilot(input.value.trim().slice(0, 20), null);
      else setPilot(ROSTER[+el.dataset.i].name, ROSTER[+el.dataset.i]);
    }));
  };
  input.addEventListener("focus", show);
  input.addEventListener("input", () => { st.pilot = input.value.trim(); st.pilot_id = null; card.classList.toggle("empty", !st.pilot); show(); });
  input.addEventListener("blur", () => setTimeout(() => (box.hidden = true), 120));
  input.addEventListener("keydown", e => {
    if (e.key === "Enter") { const f = $("div", box); if (f) f.dispatchEvent(new Event("pointerdown")); input.blur(); }
    if (e.key === "Escape") { box.hidden = true; input.blur(); }
  });
  $(".clear", card).onclick = () => setPilot("", null);
  $$("[data-seat]", card).forEach(el => el.addEventListener("change", () => {
    st[el.dataset.seat] = el.value;
    if (el.dataset.seat === "vehicle") $(".ride-pic", card).src = picOf(sc.seat.find(f => f.key === "vehicle"), el.value);
  }));
}
$("#setup-cancel").onclick = () => go("game");
$("#setup-send").onclick = async () => {
  const d = SETUP.draft, seats = {};
  for (const n of podNums()) seats[n] = d.seats[n].pilot ? d.seats[n] : null;
  const r = await act("/api/match/setup", { settings: d.settings, seats });
  if (r) go("game");
};

// A pod's dot and words.
function podLook(p, g) {
  if (!p) return ["bad", "Not found"];
  if (!p.online) return ["bad", "Offline"];
  if (!p.service) return ["warn", "Out of service"];
  let txt = STATE[p.state] || p.state;
  if (g && p.game !== g.id && p.state !== "idle") txt += " (" + ((game(p.game) || {}).name || "another game") + ")";
  if (p.pilot) txt += " - " + p.pilot;
  return [p.warnings.length ? "warn" : "ok", txt];
}

// ---- the pods along the bottom
function renderPodbar() {
  const bar = $("#podbar");
  if (bar.children.length !== podNums().length) {
    bar.innerHTML = podNums().map(n => `<div class="podtab" data-n="${n}"><span class="num">${n}</span>
      <div class="what"><div class="st"></div><div class="sub"></div></div><span class="dot"></span></div>`).join("");
    $$(".podtab", bar).forEach(t => (t.onclick = () => go("pods")));
  }
  $$(".podtab", bar).forEach(t => {
    const p = S.pods.find(p => p.num === +t.dataset.n);
    const [cls, txt] = podLook(p, game(S.game));
    t.classList.toggle("offline", !p || !p.online);
    $(".dot", t).className = "dot " + cls + (cls === "ok" ? " pulse" : "");
    $(".st", t).textContent = txt;
    $(".sub", t).textContent = !p ? "Waiting for it to report" : p.warnings.length ? p.warnings.join("; ") : p.online ? "All good" : `Last seen ${ago(p.seen)}`;
  });
}
function ago(s) { return s < 90 ? s + " s ago" : s < 5400 ? Math.round(s / 60) + " min ago" : Math.round(s / 3600) + " h ago"; }

// ---- the pods' health
function renderPods() {
  const grid = $("#pod-grid");
  if (document.activeElement && document.activeElement.dataset && document.activeElement.dataset.podvol) return;   // (a level being set)
  grid.innerHTML = podNums().map(n => {
    const p = S.pods.find(p => p.num === n);
    if (!p) return `<div class="podcard empty"><div>Pod ${n}<br><small>not found on the network</small></div></div>`;
    const [cls, txt] = podLook(p, game(S.game));
    const pill = !p.online ? `<span class="pill bad">Offline</span>` : !p.service ? `<span class="pill warn">Out of service</span>`
      : p.warnings.length ? `<span class="pill warn">Check</span>` : `<span class="pill ok">Online</span>`;
    return `<div class="podcard ${p.online ? "" : "offline"} ${p.warnings.length ? "warn" : ""}" data-key="${esc(p.key)}">
      <div class="head"><span class="num">${n}</span><span class="dot ${cls}"></span>${pill}</div>
      <div class="state">${esc(txt)}</div>
      <div class="meta">${esc(p.name)} &middot; ${esc(p.address)}<br>Version ${esc(p.version)} &middot; ${p.controllers} controller(s) &middot; ${p.screens} screen(s)${p.errors ? ` &middot; <b style="color:var(--warn)">${p.errors} error(s)</b>` : ""}</div>
      ${p.warnings.length ? `<ul class="warnings">${p.warnings.map(w => `<li>${esc(w)}</li>`).join("")}</ul>` : ""}
      <label class="slider" style="font-size:15px">Volume <input type="range" min="0" max="100" data-podvol="${n}"
        value="${S.volume ? S.volume.pods[n] : 100}"><b>${S.volume ? S.volume.pods[n] : 100}</b></label>
      <div class="acts">
        <button class="small" data-a="identify">Identify</button>
        <button class="small" data-a="tests">Display test</button>
        <button class="small" data-a="inputs">Input test</button>
        <button class="small" data-a="details">Details</button>
        <button class="small" data-a="log">Log</button>
        <button class="small" data-a="settings">Settings</button>
        <button class="small" data-a="service">${p.service ? "Take out of service" : "Put in service"}</button>
        ${p.version && S.updates && S.updates.version && p.version !== S.updates.version ? `<button class="small" data-a="update">Update to ${esc(S.updates.version)}</button>` : ""}
        <button class="small" data-a="restart-app">Restart app</button>
        <button class="small danger" data-a="restart-pc">Restart PC</button>
        <button class="small danger" data-a="shutdown-pc">Shut down</button>
      </div></div>`;
  }).join("");
  $$(".podcard[data-key]", grid).forEach(c => $$("[data-a]", c).forEach(b => (b.onclick = () => podAction(c.dataset.key, b.dataset.a))));
  $$("[data-podvol]", grid).forEach(r => {
    r.oninput = () => { r.nextElementSibling.textContent = r.value; };
    r.onchange = () => act("/api/volume", { pod: +r.dataset.podvol, level: +r.value });
  });
  // pods without a number (just installed), or numbered twice
  const extra = S.pods.filter(p => p.online && (!p.num || p.warnings.some(w => w.startsWith("two pods"))));
  $("#pod-extra").innerHTML = extra.map(p => `<div class="panel" data-key="${esc(p.key)}">
    <span class="pill warn">${p.num ? "Pod " + p.num + " twice" : "New pod"}</span>
    <span style="font-size:19px">${esc(p.name)} at ${esc(p.address)}</span>
    <span style="color:var(--muted)">Make this pod number:</span>
    ${podNums().map(n => `<button class="small" data-num="${n}">${n}</button>`).join("")}
    <button class="small" data-a="identify">Identify</button></div>`).join("");
  $$("#pod-extra .panel").forEach(el => {
    $$("[data-num]", el).forEach(b => (b.onclick = () => act(`/api/pod/${encodeURIComponent(el.dataset.key)}/config`, { number: +b.dataset.num }, "Pod number set")));
    $("[data-a]", el).onclick = () => podAction(el.dataset.key, "identify");
  });
}

async function podAction(key, a) {
  const k = encodeURIComponent(key), p = S.pods.find(p => p.key === key), name = p && p.num ? "Pod " + p.num : "The pod";
  if (a === "identify") return act(`/api/pod/${k}/identify`, { seconds: 8 }, name + " shows its number on every screen");
  if (a === "service") return act(`/api/pod/${k}/service`, { in: !p.service });
  if (a === "restart-app") return act(`/api/pod/${k}/app`, { action: "restart" }, name + " is restarting its program");
  if (a === "update") return act(`/api/pod/${k}/update`, {}, name + " is updating");
  if (a === "restart-pc") {
    if (await confirmBox("Restart " + name, "The PC restarts and is back on its screens in a minute or two.", "Restart", true))
      act(`/api/pod/${k}/power`, { action: "restart" }, name + " is restarting");
    return;
  }
  if (a === "shutdown-pc") {
    if (await confirmBox("Shut down " + name, "It stays off until its power is switched off and on again.", "Shut down", true))
      act(`/api/pod/${k}/power`, { action: "shutdown" }, name + " is shutting down");
    return;
  }
  if (a === "tests") {
    modal(`<h3>${esc(name)}: display test</h3><p>A pattern on every screen of the pod, the plasma sign too. It ends by itself after 30 seconds.</p>
      <div class="row">${["bars", "grid", "white", "red", "green", "blue"].map(t => `<button class="big ghost" data-t="${t}">${t[0].toUpperCase() + t.slice(1)}</button>`).join("")}
      <button class="big" data-t="off">Off</button></div>`);
    $$("[data-t]").forEach(b => (b.onclick = () => act(`/api/pod/${k}/test`, { pattern: b.dataset.t, seconds: 30 })));
    return;
  }
  if (a === "log") {
    const r = await act(`/api/pod/${k}/log?n=200`);
    if (r) modal(`<h3>${esc(name)}: log</h3><pre>${esc(r.lines.join("\n"))}</pre>`);
    return;
  }
  if (a === "details") {
    const r = await act(`/api/pod/${k}/status`);
    if (!r) return;
    const h = r.health || {};
    const row = (k2, v) => `<dt>${esc(k2)}</dt><dd>${v}</dd>`;
    modal(`<h3>${esc(name)}: details</h3><dl class="kv">
      ${row("Computer", esc(r.name))}${row("Version", esc(r.version))}
      ${row("State", esc(STATE[r.state] || r.state) + (r.game ? " - " + esc((game(r.game) || {}).name || r.game) : ""))}
      ${row("Screens", (h.screens || []).map(s => esc(s.role)).join(", ") + " (" + (h.monitors || []).map(m => m.w + "x" + m.h).join(", ") + ")")}
      ${row("Controllers", (h.controllers || []).map(c => esc(c.name) + " <small>" + esc(c.ids) + "</small>").join("<br>") || "none")}
      ${row("RIO board", h.rio ? esc(h.rio.port) + (h.rio.present ? " - present" : " - <b style='color:var(--bad)'>missing</b>") : "not set")}
      ${row("Plasma sign", h.plasma && h.plasma.port ? esc(h.plasma.port + " (" + h.plasma.kind + ")") + (h.plasma.error ? " - " + esc(h.plasma.error) : "") : "none found")}
      ${row("Serial ports", esc((h.com_ports || []).join(", ") || "none"))}
      ${row("Free disk", h.disk_free_gb + " GB")}
      ${row("Up", ago(h.uptime || 0).replace(" ago", "") + " (its program " + ago(h.app_uptime || 0).replace(" ago", "") + ")")}
      ${row("Console seen at", esc(r.console || "-"))}</dl>`);
    return;
  }
  if (a === "settings") {
    const r = await act(`/api/pod/${k}/settings`);
    if (!r) return;
    const v = r.values, sel = (id, opts, cur) => `<select id="${id}">${opts.map(([o, l]) => `<option value="${esc(o)}" ${String(o) === String(cur) ? "selected" : ""}>${esc(l)}</option>`).join("")}</select>`;
    const ports = r.com_ports || [];
    const roleName = { "": "As its size says", main: "Main view", mfd: "MFD card (1280x480)", radar: "Radar", aux: "Other (dark)", off: "Not used" };
    modal(`<h3>${esc(name)}: settings</h3>
      <div class="settings-form" style="display:grid;grid-template-columns:1fr 1fr;gap:14px 22px;min-width:720px">
        <label class="field"><span>Pod's name</span><input type="text" id="ps-name" maxlength="40" value="${esc(v.pod.name)}" placeholder="the PC's name"></label>
        <label class="field"><span>Radar turned</span>${sel("ps-rotate", [["0", "Not turned"], ["90", "90 degrees"], ["270", "270 degrees"]], v.radar.rotate)}</label>
        ${r.monitors.map(m => `<label class="field"><span>Monitor ${m.n} (${m.w}x${m.h}${m.primary ? ", primary" : ""})</span>
          ${sel("ps-mon" + m.n, r.roles.map(x => [x, roleName[x]]), v.screens["monitor" + m.n])}</label>`).join("")}
        <label class="field"><span>MFDs on the card (head:channel)</span><input type="text" id="ps-tiles" value="${esc(v.mfd.tiles)}"></label>
        <label class="field"><span>Plasma sign</span>${sel("ps-plasma", [["auto", "Find its board" + (r.plasma_boards.length ? " (" + r.plasma_boards.join(", ") + ")" : " (none found)")], ["0", "None"], ...ports.map(p => [p, p])], v.plasma.port)}</label>
        <label class="field"><span>Plasma sign's kind</span>${sel("ps-kind", [["auto", "As its board says"], ["bitmap", "The Tesla pods' own sign"], ["rects", "An rp2040-plasma board"]], v.plasma.kind)}</label>
        <label class="field"><span>RIO board</span>${sel("ps-rio", [["", "None (the controls by USB)"], ...ports.map(p => [p, p])], v.controls.rio)}</label>
        <label class="field"><span>Ultimate's graphics</span>${sel("ps-gfx", [["fast", "Fast (no sun shadows; for 1 GB cards)"], ["shadows", "Sun shadows"], ["shadows_ao", "Sun shadows and ambient occlusion (slower)"], ["full", "Full (the release's look; slowest on 1 GB cards)"], ["strong", "Strong card (twice the size, 4x MSAA)"]], (v.graphics || {}).ultimate || "fast")}</label>
      </div>
      <p class="note">Saving restarts the pod's program (a few seconds) to use them.</p>
      <div class="row" style="margin-top:14px"><button class="big primary" id="ps-save">Save</button><button class="big ghost" id="ps-cancel">Cancel</button></div>`);
    $("#ps-cancel").onclick = closeModal;
    $("#ps-save").onclick = async () => {
      const screens = {};
      r.monitors.forEach(m => (screens["monitor" + m.n] = $("#ps-mon" + m.n).value));
      const out = await act(`/api/pod/${k}/settings`, { values: { pod: { name: $("#ps-name").value }, screens,
        radar: { rotate: $("#ps-rotate").value }, mfd: { tiles: $("#ps-tiles").value },
        plasma: { port: $("#ps-plasma").value, kind: $("#ps-kind").value }, controls: { rio: $("#ps-rio").value },
        graphics: { ultimate: $("#ps-gfx").value } } });
      if (out) { closeModal(); toast(out.changed && out.changed.length ? name + " restarts with its new settings" : "Nothing changed"); }
    };
    return;
  }
  if (a === "inputs") {
    let live = true;
    modal(`<h3>${esc(name)}: input test</h3><p>Move every control: each axis and button shows here as the pod reads it.</p><div id="joys">Reading...</div>`, () => (live = false));
    const tick = async () => {
      if (!live) return;
      try {
        const r = await api(`/api/pod/${k}/inputs`);
        $("#joys").innerHTML = r.controllers.length ? r.controllers.map(c => `<div class="joy"><h4>${esc(c.name)} <small style="color:var(--muted)">${esc(c.ids)}</small></h4>
          <div class="axes">${Object.entries(c.axes).map(([a2, v]) => `<span>${a2}</span><div class="bar"><i style="width:${v / 10}%"></i></div><span>${v}</span>`).join("")}</div>
          <div class="buttons">${Array.from({ length: c.nbuttons }, (_, i) => `<span class="${c.buttons.includes(i + 1) ? "on" : ""}">${i + 1}</span>`).join("")}
          ${c.hat !== null ? `<span class="on" style="width:auto;padding:0 10px">hat ${c.hat / 100}&deg;</span>` : ""}</div></div>`).join("")
          : `<p>No controllers: is the pod's stick and throttle plugged in?</p>`;
      } catch (e) { $("#joys").textContent = e.message; }
      setTimeout(tick, 150);
    };
    tick();
  }
}

// ---- settings
const vol = $("#vol-all");
let volTimer = null;
vol.oninput = () => {
  $("#vol-all-v").textContent = vol.value;
  clearTimeout(volTimer);
  volTimer = setTimeout(() => act("/api/volume", { centre: +vol.value }), 250);    // (the pods follow)
};
// Updates: a package on a USB stick; the pods first, then this console.
function renderUpdates() {
  const u = S.updates || {}, j = u.job || {}, f = u.found;
  const pods = S.pods.filter(p => p.num).map(p => {
    const st = j.pods && j.pods[p.num];
    const up = p.updating && p.updating.step;
    return `<div>Pod ${p.num}: <b>${esc(p.version || "?")}</b>${!p.online ? " (offline)" : ""}${st ? " &middot; " + esc(st) : up ? " &middot; " + esc(up) : ""}</div>`;
  }).join("");
  const busy = ["copying", "pods", "console"].includes(j.step);
  const step = { copying: "Copying it onto the console", pods: "The pods are updating", console: "The console restarts into it",
    done: "Done", failed: "Failed: " + (j.error || "") }[j.step] || "";
  const html = `<div style="font-family:var(--mono);font-size:15px;line-height:1.6">
      <div>This console: <b>${esc(u.version || S.version)}</b></div>${pods}</div>
    ${f ? `<p style="margin:12px 0 6px">Version <b>${esc(f.version)}</b> on the USB stick${f.notes ? ": " + esc(f.notes) : ""}</p>
      <button class="big primary" id="update-install" ${busy ? "disabled" : ""}>Install version ${esc(f.version)}</button>`
      : `<p class="note">Plug in a USB stick with an update to install it here and on the pods.</p>`}
    ${step ? `<p class="${j.step === "failed" ? "err" : ""}" style="margin-top:10px">${esc(step)}${busy ? "&hellip;" : ""}</p>` : ""}`;
  const el = $("#updates");
  if (el.dataset.html !== html) {
    el.dataset.html = html; el.innerHTML = html;
    const b = $("#update-install");
    if (b) b.onclick = async () => {
      if (await confirmBox("Install version " + f.version, "The pods update first (each restarts, about a minute), then this console restarts into it. Not during a match.", "Install", false))
        act("/api/update/install", {});
    };
  }
}

async function loadPrinters() {
  const pr = await api("/api/printers").catch(() => ({ printers: [] }));
  $("#printer").innerHTML = `<option value="">None</option>` + (pr.printers || []).map(n =>
    `<option ${n === pr.chosen ? "selected" : ""}>${esc(n)}</option>`).join("");
  $("#paper").value = String(pr.width || 576);
}
$("#printer").onchange = () => act("/api/printer", { name: $("#printer").value }, "Receipt printer set");
$("#pod-count").onchange = () => act("/api/centre/pods", { pods: +$("#pod-count").value },
  `The centre has ${$("#pod-count").value} pods`);
$("#camera").onchange = () => act("/api/spectator/camera", { on: $("#camera").value === "1" },
  $("#camera").value === "1" ? "The camera joins from the next setup" : "No camera from the next setup");
$("#paper").onchange = () => act("/api/printer", { width: $("#paper").value }, "Paper width set");

$("#shutdown-centre").onclick = async () => {
  if (await confirmBox("Shut down the centre", "Every pod shuts down, then this console. Switch the power off once the screens are dark.", "Shut down everything", true))
    act("/api/centre/shutdown", {});
};
$("#restart-console").onclick = () => act("/api/console/app", { action: "restart" }, "Restarting the console");
$("#exit-windows").onclick = async () => {
  if (await confirmBox("Exit to Windows", "The console closes and the Windows desktop opens. Restart the PC to come back.", "Exit to Windows", true))
    act("/api/console/app", { action: "exit" });
};

// ---- keys: arrows and Enter choose a game; Ctrl+Alt+Shift+F12 opens the service settings
addEventListener("keydown", e => {
  if (e.ctrlKey && e.altKey && e.shiftKey && e.key === "F12") {
    service = !service; $("#service-panel").hidden = !service; go("settings"); e.preventDefault(); return;
  }
  if (!$("#modal").hidden) { if (e.key === "Escape") closeModal(); return; }
  if (screen === "setup") { if (e.key === "Escape" && document.activeElement.tagName !== "INPUT") go("game"); return; }
  if (screen === "home") {
    if (e.key === "ArrowDown") setFocus(focus + 1);
    else if (e.key === "ArrowUp") setFocus(focus - 1);
    else if (e.key === "Enter") choose(S.games[focus].id);
  } else if (e.key === "Escape" && screen !== "home") go(S.game ? "game" : "home");
});
addEventListener("contextmenu", e => e.preventDefault());

// ---- the clock
const clock = () => ($("#clock").textContent = new Date().toLocaleTimeString([], { hour: "numeric", minute: "2-digit" }));
clock(); setInterval(clock, 10000);
