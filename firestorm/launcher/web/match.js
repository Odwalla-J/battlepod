// The Match page: the operator's console. Pilots from the roster (the Mech Bay's), bots, a game mode
// and a map, run on the console itself (GET /api/match, /api/match/state; POST /api/match/launch,
// /api/match/end - launcher/console.py, which uses the console's own natives through the shim).
"use strict";
{   // (a block of its own: its names stay out of the other scripts' way)
// Its own helpers: it runs in the launcher's Match tab (app.js loaded) and on its own, full screen, in
// match.html - the match console's window.
const $ = (sel, el = document) => el.querySelector(sel);
const api = (path, body) => fetch(path, body === undefined ? {} : {
  method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body),
}).then(r => r.json());
const status = (t, bad) => typeof window.status === "function" ? window.status(t, bad) : mxNote(t);
const STANDALONE = !!document.getElementById("mx-window-root");
function mxNote(t) { const el = $("#mx-status"); if (el) el.textContent = t; }
const MX_MARKUP = `
      <div class="mx">
        <div class="mx-col mx-roster card">
          <div class="card-head"><h3>Pilots</h3><span class="hint" id="mx-rcount"></span></div>
          <input id="mx-search" class="mx-search" placeholder="Find a pilot..." autocomplete="off">
          <div id="mx-roster" class="mx-list"></div>
          <p class="hint">Click a pilot to put them in the next free pod. Pilots and their 'Mechs come from the Mech Bay.</p>
        </div>
        <div class="mx-col mx-lineup card">
          <div class="card-head"><h3>Line-up</h3><span class="mx-count" id="mx-count"></span></div>
          <div id="mx-lines" class="mx-list"></div>
          <div class="mx-botbar">
            <select id="mx-skill" title="Bot skill"></select>
            <button class="btn" id="mx-addbot" title="Add one bot with a random 'Mech">+ Bot</button>
            <button class="btn" id="mx-fill" title="Fill the match with bots">Fill to</button>
            <select id="mx-fillto" title="Players in the match"></select>
            <button class="btn ghost" id="mx-clearbots">Clear bots</button>
          </div>
        </div>
        <div class="mx-col mx-mission">
          <div class="card">
            <div class="card-head"><h3>Game mode</h3></div>
            <div id="mx-modes" class="mx-modes"></div>
          </div>
          <div class="card">
            <div class="card-head"><h3>Map</h3><span class="hint" id="mx-mapname"></span></div>
            <div id="mx-maps" class="mx-maps"></div>
          </div>
          <div class="card mx-opts">
            <div class="card-head"><h3>Conditions</h3></div>
            <div class="mx-optgrid">
              <label>Time of day<select id="mx-o-night"><option value="0">Day</option><option value="1">Night</option></select></label>
              <label>Time limit<select id="mx-o-time"></select></label>
              <label>Visibility<select id="mx-o-vis"><option value="0">Default</option><option value="1">Clear</option><option value="2">Light fog</option><option value="3">Heavy fog</option><option value="4">Pea soup</option></select></label>
              <label>Weather<select id="mx-o-weather"><option value="0">Off</option><option value="1">On</option></select></label>
              <label>Radar<select id="mx-o-radar"><option value="0">Novice</option><option value="1">Normal</option><option value="2">Team only</option><option value="3">No radar</option></select></label>
            </div>
            <div class="mx-checks">
              <label class="check"><input type="checkbox" id="mx-o-heat"> Heat management</label>
              <label class="check"><input type="checkbox" id="mx-o-ff"> Friendly fire</label>
              <label class="check"><input type="checkbox" id="mx-o-splash"> Splash damage</label>
              <label class="check"><input type="checkbox" id="mx-o-ammo"> Limited ammo</label>
              <label class="check"><input type="checkbox" id="mx-o-print" checked> Print the battle report</label>
            </div>
          </div>
        </div>
      </div>
      <div class="mx-launchbar">
        <div class="mx-status" id="mx-status">Connecting to the console...</div>
        <button class="btn ghost" id="mx-end" hidden>End mission</button>
        <button class="big mx-load" id="mx-load" title="Set the match up and load it on the pods; LAUNCH starts it">LOAD</button>
        <button class="big mx-launch" id="mx-launch">LAUNCH</button>
      </div>
`;
(STANDALONE ? $("#mx-window-root") : $("#mx-root")).innerHTML = MX_MARKUP;
const MX = { cat: null, roster: [], images: {}, pods: [], state: null, lines: [], mode: 0, map: "", loaded: false };
const MX_TIMES = [1, 2, 3, 4, 5, 7, 9, 10, 12, 15, 30];
const TEAM_COLOURS = ["#2f6bff", "#e23b2e", "#f0c419", "#2fb34a", "#9b4dff", "#5fc8ff", "#ff8c1a", "#555"];
const mxOn = () => STANDALONE || $("#page-match").classList.contains("on");
const esc = s => String(s == null ? "" : s).replace(/[&<>"]/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));

function mxSave() {
  try {
    localStorage.setItem("mx", JSON.stringify({ mode: MX.mode, map: MX.map, opts: mxOpts(),
      bots: MX.lines.filter(l => l.kind === "bot") }));
  } catch (e) { /* (a private window) */ }
}
function mxRestore() {
  try { return JSON.parse(localStorage.getItem("mx") || "{}"); } catch (e) { return {}; }
}

function mechIndex(chassis, variant) {
  const m = MX.cat.mechs.find(x => x.chassis === chassis && (x.variant || "") === (variant || ""));
  return m ? m.index : MX.cat.mechs.findIndex(x => x.chassis === chassis);
}
function mechName(i) { const m = MX.cat.mechs[i]; return m ? m.name.replace(/\s+/g, " ") : "?"; }
function mechChassis(i) { const m = MX.cat.mechs[i]; return m ? m.chassis : ""; }
function mechImg(chassis) { const p = MX.images[chassis]; return p ? "/game/" + p : ""; }
function randomMech() {
  const ch = [...new Set(MX.cat.mechs.map(m => m.chassis))];
  const c = ch[Math.floor(Math.random() * ch.length)];
  const mine = MX.cat.mechs.filter(m => m.chassis === c);
  return mine[Math.floor(Math.random() * mine.length)].index;
}
function modeOf(id) { return MX.cat.modes.find(m => m.id === id); }
function isTeam() { const m = modeOf(MX.mode); return !!(m && m.team); }
function pilotOf(id) { return MX.roster.find(p => p.id === id); }
function pilotMech(p, slot) {
  const s = p.mechs && p.mechs[slot];
  return s || { chassis: p.chassis, variant: p.variant, camo: p.camo, unit: p.unit };
}

async function loadMatch() {
  const r = await api("/api/match").catch(() => null);
  if (!r || !r.catalog) { $("#mx-status").innerHTML = '<span class="err">The match console is not available.</span>'; return; }
  MX.cat = r.catalog; MX.roster = r.roster || []; MX.images = r.images || {}; MX.pods = r.pods || [];
  if (!MX.loaded) {
    const saved = mxRestore();
    MX.mode = modeOf(saved.mode) ? saved.mode : (MX.cat.modes[0] || {}).id;
    MX.map = saved.map || "";
    MX.lines = MX.pods.map((p, i) => ({ kind: "pod", pod: i, profile: null, slot: 0, team: i % 2 }));
    // whoever is seated in a pod already, there
    Object.entries(r.seats || {}).forEach(([ip, s]) => {
      const i = MX.pods.findIndex(p => p.ip === ip), l = MX.lines[i];
      if (l && s.profile && pilotOf(s.profile)) { l.profile = s.profile; l.slot = pilotOf(s.profile).primary || 0; }
    });
    (saved.bots || []).forEach(b => MX.lines.push({ kind: "bot", skill: b.skill || 3, mech: b.mech, team: b.team || 0 }));
    mxSetOpts(saved.opts || {});
    $("#mx-skill").innerHTML = MX.cat.bots.map(b => `<option value="${b.skill}"${b.skill === 3 ? " selected" : ""}>${esc(b.name)}</option>`).join("");
    $("#mx-fillto").innerHTML = Array.from({ length: MX.cat.max_players - 1 }, (_, i) => i + 2)
      .map(n => `<option value="${n}"${n === 8 ? " selected" : ""}>${n} players</option>`).join("");
    $("#mx-o-time").innerHTML = MX_TIMES.map(t => `<option value="${t}"${t === 10 ? " selected" : ""}>${t} min</option>`).join("");
    if (saved.opts && saved.opts.time_limit) $("#mx-o-time").value = saved.opts.time_limit;
    MX.loaded = true;
  }
  if (!mapsFor(MX.mode).some(m => m.file === MX.map)) MX.map = (mapsFor(MX.mode)[0] || {}).file || "";
  mxRender();
  mxPoll();
}

function mapsFor(mode) { return MX.cat.maps.filter(m => String(mode) in m.modes); }

function mxOpts() {
  const v = id => +$(id).value, c = id => $(id).checked ? 1 : 0;
  return { night: v("#mx-o-night"), time_limit: v("#mx-o-time"), visibility: v("#mx-o-vis"), weather: v("#mx-o-weather"),
    radar: v("#mx-o-radar"), heat: c("#mx-o-heat"), friendly_fire: c("#mx-o-ff") ? 100 : 0, splash: c("#mx-o-splash"),
    unlimited_ammo: c("#mx-o-ammo") ? 0 : 1, print: c("#mx-o-print") };
}
function mxSetOpts(o) {
  const set = (id, v) => { if (v !== undefined) $(id).value = v; };
  set("#mx-o-night", o.night); set("#mx-o-vis", o.visibility); set("#mx-o-weather", o.weather); set("#mx-o-radar", o.radar);
  if (o.heat !== undefined) $("#mx-o-heat").checked = !!o.heat;
  if (o.friendly_fire !== undefined) $("#mx-o-ff").checked = o.friendly_fire > 0;
  if (o.splash !== undefined) $("#mx-o-splash").checked = !!o.splash;
  if (o.unlimited_ammo !== undefined) $("#mx-o-ammo").checked = !o.unlimited_ammo;
  if (o.print !== undefined) $("#mx-o-print").checked = !!o.print;
}

function mechOptions(sel) {
  let out = "", last = "";
  MX.cat.mechs.forEach(m => {
    if (m.chassis !== last) { out += (last ? "</optgroup>" : "") + `<optgroup label="${esc(m.chassis)}">`; last = m.chassis; }
    out += `<option value="${m.index}"${m.index === sel ? " selected" : ""}>${esc(m.name.replace(/\s+/g, " "))}</option>`;
  });
  return out + "</optgroup>";
}

function teamBox(l, i) {
  if (!isTeam()) return "";
  return `<select data-team="${i}" title="Team">${MX.cat.teams.slice(0, 8).map((t, k) =>
    `<option value="${k}"${k === l.team ? " selected" : ""}>${esc(t)}</option>`).join("")}</select>
    <span class="mx-team" style="background:${TEAM_COLOURS[l.team] || "#555"}"></span>`;
}

function mxRender() {
  if (!MX.cat) return;
  const inMatch = new Set(MX.lines.filter(l => l.kind === "pod" && l.profile).map(l => l.profile));
  // the roster
  const q = $("#mx-search").value.trim().toLowerCase();
  const roster = MX.roster.filter(p => !q || p.name.toLowerCase().includes(q)).sort((a, b) => a.name.localeCompare(b.name));
  $("#mx-rcount").textContent = MX.roster.length + " pilots";
  $("#mx-roster").innerHTML = roster.map(p => {
    const m = pilotMech(p, p.primary || 0);
    return `<div class="mx-pilot${inMatch.has(p.id) ? " in" : ""}" data-pilot="${esc(p.id)}" title="${inMatch.has(p.id) ? "In the line-up" : "Put in the next free pod"}">
      <img src="${mechImg(m.chassis)}" alt="" onerror="this.style.visibility='hidden'">
      <div class="grow"><div class="nm">${esc(p.name)}</div><div class="sub">${esc((m.variant || m.chassis || "").replace(/\s+/g, " "))}</div></div></div>`;
  }).join("") || '<p class="hint">No pilots yet: they sign up in the Mech Bay (Pilots page).</p>';
  // the line-up
  const n = MX.lines.filter(l => l.kind === "bot" || l.profile).length;
  $("#mx-count").textContent = `${n} / ${MX.cat.max_players}`;
  $("#mx-lines").innerHTML = MX.lines.map((l, i) => {
    if (l.kind === "pod") {
      const pod = MX.pods[l.pod] || {}, live = podLive(l.pod), p = l.profile && pilotOf(l.profile);
      const tag = `<div class="mx-tag">POD ${l.pod + 1}</div>`;
      if (!p) return `<div class="mx-line pod empty">${tag}<div class="grow"><div class="nm">${esc(pod.slot || pod.ip || "")}</div>
        <div class="sub">${live}: no pilot - click one on the left</div></div>${teamBox(l, i)}</div>`;
      const m = pilotMech(p, l.slot), slots = (p.mechs || []).map((s, k) => s ? [k, s] : null).filter(Boolean);
      const slotSel = slots.length > 1 ? `<select data-slot="${i}" title="Which of their 'Mechs">${slots.map(([k, s]) =>
        `<option value="${k}"${k === l.slot ? " selected" : ""}>${esc((s.nickname || s.variant || s.chassis).replace(/\s+/g, " "))}</option>`).join("")}</select>` : "";
      return `<div class="mx-line pod">${tag}<img class="mech" src="${mechImg(m.chassis)}" alt="" onerror="this.style.visibility='hidden'">
        <div class="grow"><div class="nm">${esc(p.name)}</div><div class="sub">${esc((m.variant || m.chassis).replace(/\s+/g, " "))} - ${live}</div></div>
        ${slotSel}${teamBox(l, i)}<button class="x" data-unseat="${i}" title="Take out of the pod">&times;</button></div>`;
    }
    return `<div class="mx-line bot"><div class="mx-tag">BOT</div><img class="mech" src="${mechImg(mechChassis(l.mech))}" alt="" onerror="this.style.visibility='hidden'">
      <div class="grow"><select data-skill="${i}" title="Skill">${MX.cat.bots.map(b =>
        `<option value="${b.skill}"${b.skill === l.skill ? " selected" : ""}>${esc(b.name)}</option>`).join("")}</select></div>
      <select data-mech="${i}" title="'Mech">${mechOptions(l.mech)}</select>
      <button class="dice" data-reroll="${i}" title="Another random 'Mech">&#9861;</button>
      ${teamBox(l, i)}<button class="x" data-remove="${i}" title="Remove">&times;</button></div>`;
  }).join("");
  // modes and maps
  $("#mx-modes").innerHTML = MX.cat.modes.map(m => `<button class="mx-mode${m.id === MX.mode ? " on" : ""}" data-mode="${m.id}">
    <div class="nm">${esc(m.name)}</div><div class="sub">${esc(m.desc)} ${m.maps} maps.</div></button>`).join("");
  const ms = mapsFor(MX.mode);
  $("#mx-maps").innerHTML = ms.map(m => `<div class="mx-map${m.file === MX.map ? " on" : ""}" data-map="${esc(m.file)}" title="${esc(m.name)}">
    <div class="pic" style="background-image:url('/api/match/thumb/${encodeURIComponent(m.file)}.png')"></div>
    <div class="nm">${esc(m.name)}</div></div>`).join("");
  const cur = ms.find(m => m.file === MX.map);
  $("#mx-mapname").textContent = cur ? cur.name + (cur.modes[MX.mode] ? " - " + cur.modes[MX.mode] : "") : "";
  mxStatus();
}

const POD_STATE = { 1: "ready", 2: "loading", 3: "in a mission", 4: "finishing" };
function podLive(i) {
  const s = MX.state && MX.state.pod && MX.state.pod[i];
  if (!MX.state || !MX.state.reachable) return "console not running";
  if (!s) return "not in the console's list";
  if (!(s.launcher === 1 && s.game_link === 1)) return "not connected";
  return POD_STATE[s.game_state] || "starting";
}

function mxStatus() {
  const st = MX.state, el = $("#mx-status"), btn = $("#mx-launch"), load = $("#mx-load"), end = $("#mx-end");
  if (!st) { el.textContent = "Connecting to the console..."; btn.disabled = load.disabled = true; return; }
  const job = st.job || {}, pods = st.pod || [];
  // LOADed: the pods at their pre-match screens (2), waiting for LAUNCH
  const loaded = job.step === "loaded" && pods.some(p => p.game_state === 2) && !pods.some(p => p.game_state === 3);
  const running = !loaded && pods.some(p => p.game_state === 2 || p.game_state === 3);
  const busy = ["setting up", "loading", "launching", "unloading"].includes(job.step);
  end.hidden = busy || !(running || loaded);
  end.textContent = loaded ? "Unload" : "End mission";
  btn.disabled = !st.reachable || busy || running;
  load.disabled = !st.reachable || busy || running || loaded;
  if (!st.reachable) {
    el.innerHTML = /no match API/.test(st.error || "") ? `<span class="err">${esc(st.error)}</span>`
      : '<span class="err">The console is not running.</span> Start it from Play (Firestorm &amp; Ultimate), then come back.';
    return;
  }
  if (job.step === "failed") { el.innerHTML = `<span class="err">Could not start: ${esc(job.error)}</span>`; return; }
  if (busy) { el.innerHTML = `<span class="warn">${{ "setting up": "Setting up the match...", loading: "Loading the pods...", launching: "Launching...", unloading: "Unloading: restarting the pods' game..." }[job.step]}</span>`; return; }
  if (loaded) {
    const n = pods.filter(p => p.game_state === 2).length;
    el.innerHTML = `<span class="live">Loaded</span> on ${n} pod${n === 1 ? "" : "s"}: LAUNCH starts the match` +
      (MX.loadedSig && MX.loadedSig !== mxSig() ? ' <span class="warn">- the setup changed since LOAD: the pods have the loaded one (Unload to load again)</span>' : "");
    return;
  }
  if (running) {
    const t = Math.max(...(st.pod || []).map(p => p.game_time || 0));
    el.innerHTML = `<span class="live">In a mission</span>${t > 0 ? ` - ${Math.floor(t / 60)}:${String(t % 60).padStart(2, "0")} left` : ""}`;
    return;
  }
  const ready = (st.pod || []).filter((p, i) => p.game_state === 1 && MX.lines.some(l => l.kind === "pod" && l.pod === i && l.profile)).length;
  const bots = MX.lines.filter(l => l.kind === "bot").length;
  el.innerHTML = ready ? `Ready: ${ready} pilot${ready > 1 ? "s" : ""}, ${bots} bot${bots === 1 ? "" : "s"}` :
    '<span class="warn">Put a pilot in a ready pod.</span>';
}

async function mxPoll() {
  const s = await api("/api/match/state").catch(e => ({ reachable: false, error: String(e && e.message || e), pod: [], players: [], job: {} }));
  if (s) { MX.state = s; if (mxOn()) { mxRender(); } }
}
setInterval(() => { if (mxOn() && !document.hidden && MX.loaded) mxPoll(); }, 2000);

// ---- what the operator does
function seatPilot(id) {
  if (MX.lines.some(l => l.kind === "pod" && l.profile === id)) return;
  const free = MX.lines.find(l => l.kind === "pod" && !l.profile && podLive(l.pod) === "ready")
    || MX.lines.find(l => l.kind === "pod" && !l.profile);
  if (!free) { status("Every pod has a pilot: take one out first.", true); return; }
  free.profile = id; free.slot = pilotOf(id).primary || 0;
  mxRender();
}
function addBot(skill) {
  const n = MX.lines.filter(l => l.kind === "bot" || l.profile).length;
  if (n >= MX.cat.max_players) return false;
  const teams = isTeam() ? [0, 1].map(t => MX.lines.filter(l => (l.kind === "bot" || l.profile) && l.team === t).length) : [0, 0];
  MX.lines.push({ kind: "bot", skill: +skill, mech: randomMech(), team: teams[0] <= teams[1] ? 0 : 1 });
  return true;
}

$(STANDALONE ? "#mx-window-root" : "#page-match").addEventListener("click", e => {
  const t = e.target.closest("[data-pilot],[data-mode],[data-map],[data-remove],[data-unseat],[data-reroll]");
  if (!t) return;
  if (t.dataset.pilot) seatPilot(t.dataset.pilot);
  else if (t.dataset.mode) { MX.mode = +t.dataset.mode; if (!mapsFor(MX.mode).some(m => m.file === MX.map)) MX.map = (mapsFor(MX.mode)[0] || {}).file || ""; }
  else if (t.dataset.map) MX.map = t.dataset.map;
  else if (t.dataset.remove) MX.lines.splice(+t.dataset.remove, 1);
  else if (t.dataset.unseat) MX.lines[+t.dataset.unseat].profile = null;
  else if (t.dataset.reroll) MX.lines[+t.dataset.reroll].mech = randomMech();
  mxSave(); mxRender();
});
$(STANDALONE ? "#mx-window-root" : "#page-match").addEventListener("change", e => {
  const t = e.target, d = t.dataset;
  if (d.skill) MX.lines[+d.skill].skill = +t.value;
  else if (d.mech) MX.lines[+d.mech].mech = +t.value;
  else if (d.team) MX.lines[+d.team].team = +t.value;
  else if (d.slot) MX.lines[+d.slot].slot = +t.value;
  else if (!t.id.startsWith("mx-o-")) return;
  mxSave(); mxRender();
});
$("#mx-search").addEventListener("input", mxRender);
$("#mx-addbot").addEventListener("click", () => { if (!addBot($("#mx-skill").value)) status("The match is full.", true); mxSave(); mxRender(); });
$("#mx-fill").addEventListener("click", () => {
  const to = +$("#mx-fillto").value;
  while (MX.lines.filter(l => l.kind === "bot" || l.profile).length < to && addBot($("#mx-skill").value)) ;
  mxSave(); mxRender();
});
$("#mx-clearbots").addEventListener("click", () => { MX.lines = MX.lines.filter(l => l.kind !== "bot"); mxSave(); mxRender(); });

// the match as the console gets it
function mxMatch() {
  const lines = MX.lines.map(l => {
    if (l.kind === "pod") {
      if (!l.profile) return null;
      const p = pilotOf(l.profile), m = pilotMech(p, l.slot);
      return { kind: "pod", pod: l.pod, profile: p.id, pilot: p.name, mech: mechIndex(m.chassis, m.variant),
        camo: m.camo, unit: m.unit, team: l.team };
    }
    return { kind: "bot", skill: l.skill, mech: l.mech, team: l.team };
  }).filter(Boolean);
  return { mode: MX.mode, map: MX.map, options: mxOpts(), lines };
}
const mxSig = () => JSON.stringify(mxMatch());
async function mxGo(path, body) {
  $("#mx-launch").disabled = $("#mx-load").disabled = true;
  const r = await api(path, body).catch(e => ({ error: String(e) }));
  if (r.error) $("#mx-status").innerHTML = `<span class="err">${esc(r.error)}</span>`;
  mxSave();
  mxPoll();
  return r;
}
$("#mx-load").addEventListener("click", async () => {
  const m = mxMatch(), r = await mxGo("/api/match/load", m);
  if (!r.error) MX.loadedSig = JSON.stringify(m);
});
$("#mx-launch").addEventListener("click", async () => {
  const st = MX.state || {}, job = st.job || {};
  // LOADed already: LAUNCH that; else load and launch in one
  if (job.step === "loaded") return mxGo("/api/match/launch", { loaded: true });
  MX.loadedSig = null;
  mxGo("/api/match/launch", mxMatch());
});
$("#mx-end").addEventListener("click", async () => {
  const loaded = ((MX.state || {}).job || {}).step === "loaded";
  if (!confirm(loaded ? "Unload the match from every pod?" : "End the mission on every pod?")) return;
  MX.loadedSig = null;
  await api("/api/match/end", {}).catch(() => null);
  mxPoll();
});
if (STANDALONE) loadMatch();
else {
  window.addEventListener("hashchange", () => { if (location.hash === "#match") loadMatch(); });
  if (location.hash === "#match") loadMatch();
  $("#mx-window").addEventListener("click", () => api("/api/match/window", {}));
}
}
