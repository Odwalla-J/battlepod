// The Mech Bay (desktop): sign in, five slots, a primary, the 'Mech in 3D (mechbay.py's API; core.js the
// parts the phone's page, mobile.js, shares). On a TeslaTech server, a garage for each game (the bar in the header).
import {
  $, SLOTS, esc, session, setToken, tokenFromAddress, api, liveryPic, mechName, variantLabel, specOf, newMech, liveryName,
  fillChassisSelect, fillVariantSelect, swatches, statsHtml, loadout, createViewer,
} from "./core.js";

let pilot = null, cat = null, sel = 0, draft = null;
// The garages a TeslaTech server keeps (GET games): Firestorm's is the bay's own; each other game's is five
// rides with that game's settings. bay: the garage shown; garage: its slots, primary (null for Firestorm's).
let games = null, bay = "firestorm", garage = null, gdraft = null;
// a viewer's own convenience (may be refused: a private window)
const pref = {
  get(k, d) { try { const v = localStorage.getItem("mechbay-" + k); return v == null ? d : v; } catch (e) { return d; } },
  set(k, v) { try { localStorage.setItem("mechbay-" + k, v); } catch (e) { /* this visit only */ } },
};

// ---------------------------------------------------------------- signing in
let creating = false;
function signinMode(c) {
  creating = c;
  $("#si-pin2-row").hidden = !c;
  $("#si-go").textContent = c ? "Create pilot" : "Sign in";
  $("#si-new").textContent = c ? "I have a pilot" : "New pilot";
  $("#si-hint").hidden = c;
  $("#si-msg").textContent = "";
}
async function signin() {
  const name = $("#si-name").value.trim(), pin = $("#si-pin").value.trim();
  if (creating && pin !== $("#si-pin2").value.trim()) { $("#si-msg").textContent = "the two PINs differ"; return; }
  $("#si-go").disabled = true;
  try {
    const j = await api("POST", creating ? "pilots" : "signin", { name, pin });
    setToken(j.token);
    pilot = j.pilot; enterBay();
  } catch (e) { $("#si-msg").textContent = e.message; }
  $("#si-go").disabled = false;
}
function signedOut(msg) {
  setToken(""); pilot = null;
  $("#bay").hidden = true; $("#signin").hidden = false;
  $("#si-pin").value = ""; $("#si-msg").textContent = msg || "";
}
session.onSignedOut = signedOut;
$("#si-go").onclick = signin;
$("#si-new").onclick = () => signinMode(!creating);
for (const id of ["#si-name", "#si-pin", "#si-pin2"]) $(id).addEventListener("keydown", (e) => { if (e.key === "Enter") signin(); });
$("#signout").onclick = async () => { try { await api("POST", "signout"); } catch (e) {} signedOut(); };

// ---------------------------------------------------------------- the bay
async function enterBay() {
  if (!cat) cat = await api("GET", "catalog");
  if (!games) {
    try { games = (await api("GET", "games")).games; } catch (e) { games = []; }     // the launcher's bay has none
    bay = games.some((g) => g.id === pref.get("game", "firestorm")) ? pref.get("game", "firestorm") : "firestorm";
  }
  garage = bay === "firestorm" ? null : await api("GET", "garage?game=" + bay).catch(() => null);
  if (!garage) bay = "firestorm";
  $("#signin").hidden = true; $("#bay").hidden = false;
  $("#pilot-name").textContent = pilot.name;
  fillChassisSelect($("#ed-chassis"), cat);
  renderGames();
  viewer.resize();
  pickAny(primaryOf());
}
const primaryOf = () => (garage ? garage.primary : pilot.primary) || 0;
const pickAny = (i) => (garage ? pickRide(i) : pickSlot(i));

// ---------------------------------------------------------------- the games' garages
const gameOf = (id) => (games || []).find((g) => g.id === id);
function renderGames() {
  const bar = $("#games-bar");
  bar.hidden = !games || games.length < 2;
  $("#editor").hidden = !!garage; $("#g-editor").hidden = !garage;
  if (bar.hidden) return;
  bar.innerHTML = games.map((g) => `<button type="button" data-game="${g.id}" class="${g.id === bay ? "on" : ""}"
    aria-pressed="${g.id === bay}">${esc(g.name.replace("BattleTech: ", ""))}</button>`).join("");
  for (const b of bar.querySelectorAll("button")) b.onclick = () => switchGame(b.dataset.game);
}
async function switchGame(id) {
  if (id === bay) return;
  let g = null;
  if (id !== "firestorm") {
    try { g = await api("GET", "garage?game=" + id); } catch (e) {
      const el = garage ? $("#g-msg") : $("#ed-msg");
      el.className = "msg"; el.textContent = e.message;
      return;
    }
  }
  bay = id; garage = g; pref.set("game", id);
  $("#g-img").hidden = true;
  renderGames();
  pickAny(primaryOf());
}
const optOf = (f, v) => f.options.find((o) => String(o[0]) === String(v));
const optName = (f, v) => { const o = optOf(f, v); return o ? o[1] : v; };
function rideTitle(g, r) {
  if (!r) return ["empty bay", ""];
  const [first, ...rest] = g.fields;
  return [r.nickname || optName(first, r[first.key]), (r.nickname ? optName(first, r[first.key]) + " · " : "") +
    rest.map((f) => optName(f, r[f.key])).filter((x) => x && x !== "None").join(", ")];
}
function newRide(g) { const r = {}; for (const f of g.fields) r[f.key] = String(f.default); r.nickname = ""; return r; }
function pickRide(i) {
  sel = i;
  const r = garage.slots[i];
  gdraft = r ? { ...r } : newRide(gameOf(bay));
  renderSlots(); renderRide();
}
function renderRide() {
  const g = gameOf(bay), r = garage.slots[sel];
  $("#g-slot").textContent = "Slot " + (sel + 1);
  $("#g-primary").hidden = !(r && garage.primary === sel);
  $("#g-fields").innerHTML = g.fields.map((f) => fieldHtml(g, f)).join("");
  for (const s of document.querySelectorAll("#g-fields select[data-f]")) s.onchange = () => { gdraft[s.dataset.f] = s.value; showRide(); };
  for (const s of document.querySelectorAll("#g-fields select[data-chassis]")) s.onchange = () => {
    // another chassis: its Prime, or its first variant
    const f = g.fields.find((x) => x.key === s.dataset.chassis), md = g.models.vehicles;
    const mine = f.options.filter((o) => md[o[0]].chassis === s.value);
    gdraft[f.key] = String((mine.find((o) => /prime/i.test(md[o[0]].variant)) || mine[0])[0]);
    renderRide();
  };
  $("#g-nick").value = gdraft.nickname || "";
  $("#g-primary-btn").disabled = !r || garage.primary === sel;
  $("#g-clear").disabled = !r;
  $("#g-msg").textContent = ""; $("#g-msg").className = "msg";
  showRide();
}
// A field whose options the server's models group by chassis (BattleTech 3.0's 'Mechs): two lists, the
// chassis and its variants, rather than all 38 in one.
function fieldHtml(g, f) {
  const md = g.models && f === g.fields[0] && g.models.vehicles;
  const opt = (v, label, on) => `<option value="${esc(v)}" ${on ? "selected" : ""}>${esc(label)}</option>`;
  if (!md || !f.options.every((o) => md[o[0]] && md[o[0]].chassis))
    return `<label>${esc(f.label)}<select data-f="${f.key}">${f.options.map((o) =>
      opt(o[0], o[1], String(o[0]) === String(gdraft[f.key]))).join("")}</select></label>`;
  const cur = md[gdraft[f.key]] || md[f.options[0][0]];
  const chassis = [...new Set(f.options.map((o) => md[o[0]].chassis))];
  return `<label>${esc(f.label)}<select data-chassis="${f.key}">${chassis.map((c) => opt(c, c, c === cur.chassis)).join("")}</select></label>
    <label>Variant<select data-f="${f.key}">${f.options.filter((o) => md[o[0]].chassis === cur.chassis).map((o) =>
      opt(o[0], md[o[0]].variant, String(o[0]) === String(gdraft[f.key]))).join("")}</select></label>`;
}
function showRide() {
  const g = gameOf(bay), [t, sub] = rideTitle(g, gdraft), o = optOf(g.fields[0], gdraft[g.fields[0].key]), pic = o && o[2];
  $("#mech-title").textContent = t; $("#mech-sub").textContent = sub;
  // The game's own model, when the server has it (BattleTech 3.0, Red Planet), in the paint chosen; else its picture.
  const md = g.models && g.models.vehicles[gdraft[g.fields[0].key]];
  $("#view").hidden = !md;
  $("#g-img").hidden = !!md || !pic; if (pic && !md) $("#g-img").src = pic;
  podStats(g, md);
  if (!md) { viewer.clear(); return; }
  viewer.resize();
  // a model chosen by other fields too (Red Planet 4's badge): {field} in its name, the choice's letters
  const fill = (u) => u.replace(/\{(\w+)\}/g, (_, k) => String(gdraft[k] || "").toLowerCase().replace(/[^a-z0-9]/g, ""));
  const game = bay;
  colours(fill(md.colours)).then((c) => {
    if (bay !== game) return;     // switched to another game meanwhile
    const key = g.models.scheme.map((f) => gdraft[f] || "0").join("");
    viewer.showGlb(fill(md.glb), c && key ? c.schemes[key] : null);
  });
}
const colourCache = {};
function colours(url) {
  if (!colourCache[url]) colourCache[url] = fetch(url).then((r) => r.ok ? r.json() : null).catch(() => null);
  return colourCache[url];
}
// The ride's stats (the game's own records, from the server's index): a bar each against the best in the game,
// its weapons and its equipment.
function podStats(g, md) {
  const st = (md && md.stats) || [], ws = (md && md.weapons) || [], eq = (md && md.equipment) || [];
  const all = Object.values(g.models ? g.models.vehicles : {});
  const top = (label) => Math.max(1e-9, ...all.map((v) => ((v.stats || []).find((s) => s[0] === label) || [0, 0])[1]));
  const num = (v) => (Math.abs(v) >= 1000 ? Math.round(v).toLocaleString() : String(v));
  $("#stats").classList.add("pod");
  $("#stats").innerHTML = st.map(([k, v, unit]) => `<div class="stat"><span>${esc(k)}</span><div class="bar"><i style="width:${
    Math.min(100, (v / top(k)) * 100)}%"></i></div><b>${esc(num(v) + (unit ? " " + unit : ""))}</b></div>`).join("");
  const box = $("#loadout");
  box.hidden = !(ws.length || eq.length);
  box.innerHTML = (ws.length ? '<div class="lo-head">Loadout</div>' + ws.map(([n, w]) => `<div class="lo-row"><b>${n}×</b><span>${esc(w)}</span></div>`).join("") : "") +
    (eq.length ? '<div class="lo-head">Equipment</div>' + eq.map((e) => `<div class="lo-row"><b>+</b><span>${esc(e)}</span></div>`).join("") : "");
}
$("#g-nick").oninput = (e) => { gdraft.nickname = e.target.value; showRide(); };
async function saveRide(ride) {
  try {
    garage = await api("PUT", "garage", { game: bay, slot: sel, ride });
    pickRide(sel);
    $("#g-msg").className = "msg ok"; $("#g-msg").textContent = ride ? "Saved to slot " + (sel + 1) : "Slot emptied";
  } catch (e) { $("#g-msg").className = "msg"; $("#g-msg").textContent = e.message; }
}
$("#g-save").onclick = () => saveRide({ ...gdraft, nickname: (gdraft.nickname || "").trim() });
$("#g-clear").onclick = () => { if (confirm("Empty slot " + (sel + 1) + "?")) saveRide(null); };
$("#g-primary-btn").onclick = async () => {
  try {
    garage = await api("PUT", "garage/primary", { game: bay, slot: sel });
    pickRide(sel);
    $("#g-msg").className = "msg ok"; $("#g-msg").textContent = "Primary: the console seats you in this one";
  } catch (e) { $("#g-msg").className = "msg"; $("#g-msg").textContent = e.message; }
};

// ---------------------------------------------------------------- the slots
function renderSlots() {
  const box = $("#slots"); box.innerHTML = "";
  if (garage) {
    const g = gameOf(bay);
    for (let i = 0; i < SLOTS; i++) {
      const r = garage.slots[i], [t, sub] = rideTitle(g, r);
      const d = document.createElement("div");
      d.className = "slot" + (i === sel ? " on" : "") + (r ? "" : " empty");
      d.innerHTML = `<div class="n">${i + 1}</div><div><div class="name">${esc(t)}${r && garage.primary === i
        ? '<span class="star">★ PRIMARY</span>' : ""}</div><div class="var">${esc(sub)}</div></div><div></div>`;
      d.onclick = () => pickRide(i);
      box.appendChild(d);
    }
    return;
  }
  for (let i = 0; i < SLOTS; i++) {
    const m = pilot.mechs[i];
    const d = document.createElement("div");
    d.className = "slot" + (i === sel ? " on" : "") + (m ? "" : " empty");
    d.innerHTML = `<div class="n">${i + 1}</div>
      <div><div class="name"></div><div class="var"></div></div>
      <div class="liv"></div>`;
    d.querySelector(".name").textContent = m ? mechName(m) : "empty bay";
    if (m && pilot.primary === i) d.querySelector(".name").insertAdjacentHTML("beforeend", '<span class="star">★ PRIMARY</span>');
    d.querySelector(".var").textContent = m ? (m.nickname ? m.chassis + " · " : "") + variantLabel(m) : "";
    if (m) {
      const camo = liveryPic(cat, "camo", m.camo), unit = liveryPic(cat, "unit", m.unit);
      if (camo) d.querySelector(".liv").insertAdjacentHTML("beforeend", `<img src="${camo}" alt="">`);
      if (unit) d.querySelector(".liv").insertAdjacentHTML("beforeend", `<img src="${unit}" alt="">`);
    }
    d.onclick = () => pickSlot(i);
    box.appendChild(d);
  }
}

function pickSlot(i) {
  sel = i;
  const m = pilot.mechs[i];
  draft = m ? { ...m } : newMech(cat);
  $("#view").hidden = false;
  renderSlots(); renderEditor(); show(draft);
}

function renderEditor() {
  const m = pilot.mechs[sel];
  $("#ed-title").textContent = "Slot " + (sel + 1);
  $("#ed-primary").hidden = !(m && pilot.primary === sel);
  $("#ed-chassis").value = draft.chassis;
  fillVariantSelect($("#ed-variant"), cat, draft);
  swatches($("#ed-camo"), cat, cat.livery.camos, "camo", draft.camo, (i) => { draft.camo = i; renderEditor(); viewer.paint(draft); });
  swatches($("#ed-unit"), cat, cat.livery.units, "unit", draft.unit, (i) => { draft.unit = i; renderEditor(); viewer.paint(draft); });
  $("#ed-camo-n").textContent = liveryName("camo", draft.camo);
  $("#ed-unit-n").textContent = liveryName("unit", draft.unit);
  $("#ed-nick").value = draft.nickname || "";
  $("#ed-primary-btn").disabled = !m || pilot.primary === sel;
  $("#ed-clear").disabled = !m;
  $("#ed-msg").textContent = ""; $("#ed-msg").className = "msg";
}
$("#ed-chassis").onchange = (e) => { draft.chassis = e.target.value; draft.variant = ""; renderEditor(); show(draft); };
$("#ed-variant").onchange = (e) => { draft.variant = e.target.value; showTitle(draft); };
$("#ed-nick").oninput = (e) => { draft.nickname = e.target.value; showTitle(draft); };

async function saveSlot(mech) {
  try {
    const j = await api("PUT", "slot", { slot: sel, mech });
    pilot = j.pilot; pickSlot(sel);
    $("#ed-msg").className = "msg ok"; $("#ed-msg").textContent = mech ? "Saved to slot " + (sel + 1) : "Slot emptied";
  } catch (e) { $("#ed-msg").className = "msg"; $("#ed-msg").textContent = e.message; }
}
$("#ed-save").onclick = () => saveSlot({ ...draft, nickname: $("#ed-nick").value.trim() });
$("#ed-clear").onclick = () => { if (confirm("Empty slot " + (sel + 1) + "?")) saveSlot(null); };
$("#ed-primary-btn").onclick = async () => {
  try {
    const j = await api("PUT", "primary", { slot: sel });
    pilot = j.pilot; pickSlot(sel);
    $("#ed-msg").className = "msg ok"; $("#ed-msg").textContent = "Primary: the pods load this one";
  } catch (e) { $("#ed-msg").textContent = e.message; }
};

// ---------------------------------------------------------------- stats and loadout
function showTitle(m) {
  $("#mech-title").textContent = mechName(m) || m.chassis;
  const v = m.variant ? variantLabel(m) : "Stock";
  $("#mech-sub").textContent = (m.nickname ? m.chassis + " · " : "") + v;
  const spec = specOf(cat, m);
  showLoadout(spec);
  $("#stats").classList.remove("pod");
  $("#stats").innerHTML = statsHtml(spec ? spec.stats : null);
}
function showLoadout(spec) {
  const box = $("#loadout");
  box.innerHTML = "";
  const ws = loadout(spec);
  if (!ws.length) { box.hidden = true; return; }
  box.hidden = false;
  box.insertAdjacentHTML("beforeend", '<div class="lo-head">Loadout</div>');
  for (const [k, n] of ws) {
    const row = document.createElement("div");
    row.className = "lo-row";
    row.innerHTML = '<b></b><span></span>';
    row.querySelector("b").textContent = k + "×";
    row.querySelector("span").textContent = n;
    box.appendChild(row);
  }
  // what it carries besides its guns (tools\mechequip.py: jump jets, ECM, Beagle probe, AMS, IFF jammer)
  const eq = (spec && spec.equipment) || [];
  if (eq.length) {
    box.insertAdjacentHTML("beforeend", '<div class="lo-head">Equipment</div>');
    for (const e of eq) {
      const row = document.createElement("div");
      row.className = "lo-row";
      row.innerHTML = "<b>+</b><span></span>";
      row.querySelector("span").textContent = e;
      box.appendChild(row);
    }
  }
}

// ---------------------------------------------------------------- the 3D view
const viewer = createViewer($("#view"), (t) => { $("#model-note").hidden = !t; if (t) $("#model-note").textContent = t; });
function show(m) { showTitle(m); viewer.show(m, cat); }

// ---------------------------------------------------------------- start
(async () => {
  // A TeslaTech server keeps every game's garage: the sign-in says so.
  try { if ((await fetch("api/games")).ok) $("#signin .sub").textContent = "Pilot hangar: every game"; } catch (e) { /* the launcher's own bay */ }
  signinMode(false);
  tokenFromAddress();
  if (session.token) {
    try { pilot = (await api("GET", "me")).pilot; enterBay(); return; } catch (e) { /* signed out */ }
  }
  $("#signin").hidden = false;
})();
