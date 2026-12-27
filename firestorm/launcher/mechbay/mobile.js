// The Mech Bay on a phone (mobile.html): the same sign-in as the desktop's, then one screen at a time, chosen
// from the menu (the burger, top right) - a slot's 'Mech (#slot=N), the pilot's name and stats (#pilot), the
// PIN (#pin). The shared parts are core.js; the API is mechbay.py's.
import {
  $, SLOTS, esc, session, setToken, tokenFromAddress, api, liveryPic, mechName, variantLabel, specOf, newMech,
  fillChassisSelect, fillVariantSelect, swatches, statsHtml, loadout, createViewer,
} from "./core.js";

let pilot = null, cat = null, sel = 0, draft = null, tab = "mech", route = "";
// The garages a TeslaTech server keeps (GET games): Firestorm's is the bay's own, above; each other game's
// is five rides with that game's settings. bay: the garage shown; garage: its slots, primary.
let games = null, bay = "firestorm", garage = null, gdraft = null;
// the 3D displays' plate: dark, its edge green
const STEEL = { pad: 0x14221a, ring: 0x38e04a, opacity: .4 };
// a viewer's own conveniences (may be refused: a private window)
const pref = {
  get(k, d) { try { const v = localStorage.getItem("mechbay-m-" + k); return v == null ? d : v; } catch (e) { return d; } },
  set(k, v) { try { localStorage.setItem("mechbay-m-" + k, v); } catch (e) { /* this visit only */ } },
};

// ---------------------------------------------------------------- the page's size
// "Desktop site" in a phone's browser lays the page out some 980 px wide and shows it tiny: magnified back to
// the screen's own width. Then what the layout goes by: wide (two columns), short, slim, and --vh.
function fit() {
  const root = document.documentElement;
  const own = innerWidth > innerHeight === screen.width > screen.height ? screen.width : screen.height;     // (iOS: never turned)
  const z = matchMedia("(pointer: coarse)").matches && own < 1000 && innerWidth > own * 1.25 ? innerWidth / own : 1;
  root.style.zoom = z === 1 ? "" : z;
  const w = innerWidth / z, h = innerHeight / z;
  root.classList.toggle("wide", w >= 600);
  root.classList.toggle("slim", w < 340);
  root.classList.toggle("short", h < 700);
  if (fit.w !== w || Math.abs(fit.h - h) > 120) {     // not each time the address bar slides away
    fit.w = w; fit.h = h;
    root.style.setProperty("--vh", h / 100 + "px");
  }
}
fit();
addEventListener("resize", () => { if (!/^(INPUT|SELECT)$/.test(document.activeElement.tagName) || fit.w !== innerWidth) fit(); });

// ---------------------------------------------------------------- a question, and the information boxes
// ask("Empty Slot 2", "Its 'Mech is lost.", "Empty") -> true or false
let answer = null;
function ask(title, text, yes) {
  if (answer) answer(false);
  $("#ask-h").textContent = title;
  $("#ask-t").innerHTML = "<b>Are you sure?</b>" + esc(text);
  $("#ask-yes").textContent = yes;
  $("#shade").hidden = false; document.body.classList.add("asking");
  $("#ask-no").focus({ preventScroll: true });
  return new Promise((ok) => { answer = (v) => { answer = null; $("#shade").hidden = true; document.body.classList.remove("asking"); ok(v); }; });
}
$("#ask-yes").onclick = () => answer && answer(true);
$("#ask-no").onclick = () => answer && answer(false);
$("#shade").onclick = (e) => { if (e.target === $("#shade") && answer) answer(false); };
// kind: "" (as things stand), "bad" or "warn"
function tell(id, text, kind) { const el = $(id); el.className = "info" + (kind ? " " + kind : ""); el.textContent = text ? text[0].toUpperCase() + text.slice(1) : ""; }

// ---------------------------------------------------------------- signing in (as on the desktop)
let creating = false;
function signinMode(c) {
  creating = c;
  $("#si-pin2-row").hidden = !c;
  $("#si-go").textContent = c ? "Create pilot" : "Sign in";
  $("#si-new").firstElementChild.textContent = c ? "I Have a Pilot" : "New Pilot";
  tell("#si-msg", c ? "Choose a name and a PIN of 4 to 8 digits." : "Sign in to your garage. A pilot made at the center and new here: the PIN you type becomes yours.");
}
async function signin() {
  const name = $("#si-name").value.trim(), pin = $("#si-pin").value.trim();
  if (creating && pin !== $("#si-pin2").value.trim()) { tell("#si-msg", "The two PINs differ.", "bad"); return; }
  $("#si-go").disabled = true;
  try {
    const j = await api("POST", creating ? "pilots" : "signin", { name, pin });
    setToken(j.token);
    pilot = j.pilot;
    await enter();
  } catch (e) { tell("#si-msg", e.message, "bad"); }
  $("#si-go").disabled = false;
}
function signedOut(msg) {
  setToken(""); pilot = null;
  menu(false);
  $("#app").hidden = true; $("#signin").hidden = false;
  $("#si-pin").value = ""; signinMode(false); if (msg) tell("#si-msg", msg, "warn");
}
session.onSignedOut = signedOut;
$("#si-go").onclick = signin;
$("#si-new").onclick = () => signinMode(!creating);
for (const id of ["#si-name", "#si-pin", "#si-pin2"]) $(id).addEventListener("keydown", (e) => { if (e.key === "Enter") signin(); });

async function enter() {
  if (!cat) cat = await api("GET", "catalog");
  if (!games) {
    try { games = (await api("GET", "games")).games; } catch (e) { games = []; }     // the launcher's bay has none
    bay = games.some((g) => g.id === pref.get("game", "firestorm")) ? pref.get("game", "firestorm") : "firestorm";
    renderGames();
  }
  if (bay !== "firestorm") garage = await api("GET", "garage?game=" + bay);
  $("#signin").hidden = true; $("#app").hidden = false;
  fillChassisSelect($("#ed-chassis"), cat);
  renderPilot();
  if (!/^#(slot=[1-5]|pilot|pin)$/.test(location.hash)) history.replaceState(null, "", "#slot=" + ((pilot.primary || 0) + 1));
  go();
}
function renderPilot() {
  $("#m-pilot").textContent = pilot.name;
  renderMenuSlots();
}

// ---------------------------------------------------------------- the games' garages
const SHORT = { firestorm: "Firestorm & Ultimate", bt3: "BattleTech 3.0", redplanet: "Red Planet", rp4: "Red Planet 4.0" };
const gameOf = (id) => (games || []).find((g) => g.id === id);
function renderGames() {
  const bar = $("#games-bar");
  bar.hidden = !games || games.length < 2;
  if (bar.hidden) return;
  bar.innerHTML = games.map((g) => `<button type="button" data-game="${g.id}" class="${g.id === bay ? "on" : ""}" aria-pressed="${g.id === bay}"><span>${esc(SHORT[g.id] || g.name)}</span></button>`).join("");
  for (const b of bar.querySelectorAll("button")) b.onclick = () => switchGame(b.dataset.game);
}
async function switchGame(id) {
  if (id === bay || !(await leaveOk())) return;
  bay = id; pref.set("game", id);
  garage = id === "firestorm" ? null : await api("GET", "garage?game=" + id).catch((e) => { note(e.message); return null; });
  renderGames(); renderPilot();
  const h = "#slot=" + (((bay === "firestorm" ? pilot.primary : garage && garage.primary) || 0) + 1);
  if (location.hash === h) go(); else location.hash = h;
}
const optName = (f, v) => { const o = f.options.find((o) => String(o[0]) === String(v)); return o ? o[1] : v; };
const optPic = (f, v) => { const o = f.options.find((o) => String(o[0]) === String(v)); return o && o[2] ? o[2] : ""; };
function rideTitle(g, r) {
  if (!r) return ["Empty", "Choose for this slot"];
  const [first, ...rest] = g.fields;
  return [r.nickname || optName(first, r[first.key]), (r.nickname ? optName(first, r[first.key]) + " · " : "") +
    rest.map((f) => optName(f, r[f.key])).filter((x) => x && x !== "None").join(", ")];
}
function newRide(g) { const r = {}; for (const f of g.fields) r[f.key] = String(f.default); r.nickname = ""; return r; }
function pickRide(i) {
  sel = i;
  const g = gameOf(bay), r = garage.slots[i];
  gdraft = r ? { ...r } : newRide(g);
  renderRide();
}
function renderRide() {
  const g = gameOf(bay), r = garage.slots[sel];
  $("#g-fields").innerHTML = g.fields.map((f) => fieldHtml(g, f)).join("");
  for (const s of document.querySelectorAll("#g-fields select[data-f]")) s.onchange = () => { gdraft[s.dataset.f] = s.value; showRide(); };
  for (const s of document.querySelectorAll("#g-fields select[data-chassis]")) s.onchange = () => {
    // another chassis: its Prime, or its first variant
    const f = g.fields.find((x) => x.key === s.dataset.chassis), md = g.models.vehicles;
    const mine = f.options.filter((o) => md[o[0]].chassis === s.value);
    gdraft[f.key] = String((mine.find((o) => /prime/i.test(md[o[0]].variant)) || mine[0])[0]);
    renderRide();
  };
  if (document.activeElement !== $("#g-nick")) $("#g-nick").value = gdraft.nickname || "";
  $("#g-primary-btn").disabled = !r || garage.primary === sel;
  $("#g-clear").disabled = !r;
  tell("#g-msg", slotNote(r, garage.primary === sel, "racer or 'Mech"));
  showRide();
}
// A field whose options the server's models group by chassis (BattleTech 3.0's 'Mechs): two lists, the
// chassis and its variants, rather than all 38 in one.
function fieldHtml(g, f) {
  const md = g.models && f === g.fields[0] && g.models.vehicles;
  const opt = (v, label, on) => `<option value="${esc(v)}" ${on ? "selected" : ""}>${esc(label)}</option>`;
  if (!md || !f.options.every((o) => md[o[0]] && md[o[0]].chassis))
    return `<label class="f">${esc(f.label)}<span class="sel"><select data-f="${f.key}">${f.options.map((o) =>
      opt(o[0], o[1], String(o[0]) === String(gdraft[f.key]))).join("")}</select></span></label>`;
  const cur = md[gdraft[f.key]] || md[f.options[0][0]];
  const chassis = [...new Set(f.options.map((o) => md[o[0]].chassis))];
  return `<label class="f">${esc(f.label)}<span class="sel"><select data-chassis="${f.key}">${chassis.map((c) => opt(c, c, c === cur.chassis)).join("")}</select></span></label>
    <label class="f">Variant<span class="sel"><select data-f="${f.key}">${f.options.filter((o) => md[o[0]].chassis === cur.chassis).map((o) =>
      opt(o[0], md[o[0]].variant, String(o[0]) === String(gdraft[f.key]))).join("")}</select></span></label>`;
}
function showRide() {
  const g = gameOf(bay), [t, sub] = rideTitle(g, gdraft), pic = optPic(g.fields[0], gdraft[g.fields[0].key]);
  $("#g-title").textContent = t; $("#g-sub").textContent = sub;
  // The game's own model, when the server has it (BattleTech 3.0, Red Planet), in the paint chosen; else its picture.
  const md = g.models && g.models.vehicles[gdraft[g.fields[0].key]];
  $("#g-view").hidden = !md;
  $("#g-img").hidden = !!md || !pic; if (pic && !md) $("#g-img").src = pic;
  podStats(g, md);
  if (!md) { gview.clear(); return; }
  gview.resize();
  // a model chosen by other fields too (Red Planet 4's badge): {field} in its name, the choice's letters
  const fill = (u) => u.replace(/\{(\w+)\}/g, (_, k) => String(gdraft[k] || "").toLowerCase().replace(/[^a-z0-9]/g, ""));
  colours(fill(md.colours)).then((c) => {
    const key = g.models.scheme.map((f) => gdraft[f] || "0").join("");
    gview.showGlb(fill(md.glb), c && key ? c.schemes[key] : null);
  });
}
const gview = createViewer($("#g-view"), () => {}, STEEL), colourCache = {};
// The ride's stats (the game's own records, from the server's index): a bar each against the best in the game,
// its weapons and its equipment - what tells apart the racers and 'Mechs that share a body.
function podStats(g, md) {
  const st = (md && md.stats) || [], ws = (md && md.weapons) || [], eq = (md && md.equipment) || [];
  $("#g-ov-toggle").hidden = !(st.length || ws.length || eq.length);
  if ($("#g-ov-toggle").hidden) { $("#g-overlay").hidden = true; return; }
  const all = Object.values(g.models.vehicles);
  const top = (label) => Math.max(1e-9, ...all.map((v) => ((v.stats || []).find((s) => s[0] === label) || [0, 0])[1]));
  const num = (v) => (Math.abs(v) >= 1000 ? Math.round(v).toLocaleString() : String(v));
  $("#g-ov-stats").innerHTML = st.map(([k, v, unit]) => `<div class="stat"><span>${esc(k)}</span><div class="bar"><i style="width:${
    Math.min(100, (v / top(k)) * 100)}%"></i></div><b>${esc(num(v) + (unit ? " " + unit : ""))}</b></div>`).join("")
    || '<div class="note">No stats for this one</div>';
  $("#g-ov-loadout").innerHTML = (ws.length ? ws.map(([n, w]) => `<div class="lo-row"><b>${n}×</b><span>${esc(w)}</span></div>`).join("")
    : '<div class="note">No weapons</div>') + eq.map((e) => `<div class="lo-row"><b>+</b><span>${esc(e)}</span></div>`).join("");
}
$("#g-ov-toggle").onclick = () => {
  const on = $("#g-overlay").hidden;
  $("#g-overlay").hidden = !on;
  $("#g-ov-toggle").classList.toggle("on", on);
  $("#g-ov-toggle").setAttribute("aria-pressed", String(on));
};
function colours(url) {
  if (!colourCache[url]) colourCache[url] = fetch(url).then((r) => r.ok ? r.json() : null).catch(() => null);
  return colourCache[url];
}
$("#g-nick").oninput = (e) => { gdraft.nickname = e.target.value; showRide(); };
async function saveRide(ride) {
  try {
    garage = await api("PUT", "garage", { game: bay, slot: sel, ride });
    renderMenuSlots(); pickRide(sel);
    tell("#g-msg", ride ? "Saved to slot " + (sel + 1) + "." : "Slot " + (sel + 1) + " is empty.");
  } catch (e) { tell("#g-msg", e.message, "bad"); }
}
$("#g-save").onclick = () => saveRide({ ...gdraft, nickname: (gdraft.nickname || "").trim() });
$("#g-clear").onclick = async () => { if (await ask("Empty Slot " + (sel + 1), "What is saved in it is removed.", "Empty")) saveRide(null); };
$("#g-primary-btn").onclick = async () => {
  try {
    garage = await api("PUT", "garage/primary", { game: bay, slot: sel });
    renderMenuSlots(); renderRide();
    tell("#g-msg", "Your primary now: the console seats you in this one.");
  } catch (e) { tell("#g-msg", e.message, "bad"); }
};

// ---------------------------------------------------------------- the menu
function menu(open) {
  $("#menu").classList.toggle("open", open);
  $("#scrim").hidden = !open;
  $("#burger").setAttribute("aria-expanded", String(open));
  document.body.classList.toggle("menu-open", open);
}
$("#burger").onclick = () => menu(!$("#menu").classList.contains("open"));
$("#scrim").onclick = () => menu(false);
addEventListener("keydown", (e) => { if (e.key === "Escape") { if (answer) answer(false); else menu(false); } });
$("#m-signout").onclick = async () => { if (!(await leaveOk())) return; try { await api("POST", "signout"); } catch (e) {} signedOut(); };

// what a slot is, for its information box
const slotNote = (m, primary, what) => (!m ? "Slot " + (sel + 1) + " is empty. Choose a " + what + " and press SAVE."
  : primary ? "Your primary: the pods load this one." : "Slot " + (sel + 1) + ". The pods load your primary; this one is ready when you want it.");
// the five slots, always in sight: number and name, the primary's corner marked
function renderBays() {
  const own = bay === "firestorm" || !garage, g = gameOf(bay);
  $("#menu-game").textContent = own ? "'Mechs" : g.name;
  $("#bays").innerHTML = Array.from({ length: SLOTS }, (_, i) => {
    const m = own ? pilot.mechs[i] : garage.slots[i], first = m && (own ? pilot : garage).primary === i;
    const name = !m ? "Empty" : own ? mechName(m) : rideTitle(g, m)[0];
    return `<a href="#slot=${i + 1}" data-route="slot=${i + 1}" class="${m ? "" : "empty"}${first ? " first" : ""}" aria-label="Slot ${i + 1}: ${esc(name)}${first ? ", your primary" : ""}"><b>${i + 1}</b><small>${esc(name)}</small></a>`;
  }).join("");
}
function renderMenuSlots() {
  renderBays();
  const box = $("#menu-slots"); box.innerHTML = "";
  if (bay !== "firestorm" && garage) {
    const g = gameOf(bay);
    for (let i = 0; i < SLOTS; i++) {
      const r = garage.slots[i], [t, sub] = rideTitle(g, r);
      const a = document.createElement("a");
      a.className = "m-item m-slot" + (r ? "" : " empty");
      a.href = "#slot=" + (i + 1);
      a.dataset.route = "slot=" + (i + 1);
      a.innerHTML = `<span class="m-n">${i + 1}</span><span><b>${esc(t)}${r && garage.primary === i ? ' <span class="star">Primary</span>' : ""}</b>
        <small>${esc(sub)}</small></span>`;
      box.appendChild(a);
    }
    markMenu();
    return;
  }
  for (let i = 0; i < SLOTS; i++) {
    const m = pilot.mechs[i];
    const a = document.createElement("a");
    a.className = "m-item m-slot" + (m ? "" : " empty");
    a.href = "#slot=" + (i + 1);
    a.dataset.route = "slot=" + (i + 1);
    const liv = m ? [liveryPic(cat, "camo", m.camo), liveryPic(cat, "unit", m.unit)].filter(Boolean).map((u) => `<img src="${u}" alt="">`).join("") : "";
    a.innerHTML = `<span class="m-n">${i + 1}</span>
      <span><b>${m ? esc(mechName(m)) : "Empty"}${m && pilot.primary === i ? ' <span class="star">Primary</span>' : ""}</b>
      <small>${m ? esc((m.nickname ? m.chassis + " · " : "") + variantLabel(m)) : "Choose a 'Mech for this slot"}</small></span>
      <span class="m-liv">${liv}</span>`;
    box.appendChild(a);
  }
  markMenu();
}
function markMenu() {
  for (const a of document.querySelectorAll("#menu [data-route], #bays [data-route]")) a.classList.toggle("on", a.dataset.route === route);
}
// a link in the menu: the route, and the menu closes (the address changes only if it is another screen)
for (const box of ["#menu", "#bays"]) $(box).addEventListener("click", async (e) => {
  const a = e.target.closest("a[data-route]");
  if (!a) return;
  e.preventDefault();
  menu(false);
  const to = "#" + a.dataset.route;
  if (to === location.hash) return;
  if (!(await leaveOk())) return;
  location.hash = to;
});

// ---------------------------------------------------------------- the screens (#slot=N, #pilot, #pin)
let went = "";
addEventListener("hashchange", () => { if (pilot) go(); });
function go() {
  const h = location.hash.slice(1);
  route = /^(slot=[1-5]|pilot|pin)$/.test(h) ? h : "slot=" + ((pilot.primary || 0) + 1);
  markMenu();
  for (const v of ["mech", "pilot", "pin", "garage"]) $("#v-" + v).hidden = true;
  if (route !== went) scrollTo(0, route.startsWith("slot=") && went.startsWith("slot=") ? scrollY : 0);
  went = route;
  $("#games-bar").hidden = !games || games.length < 2;
  $("#bays").hidden = !route.startsWith("slot=");
  if (route.startsWith("slot=") && bay !== "firestorm" && garage) {
    $("#v-garage").hidden = false;
    pickRide(+route.slice(5) - 1);
  } else if (route.startsWith("slot=")) {
    $("#v-mech").hidden = false;
    pickSlot(+route.slice(5) - 1);
    viewer.resize();
  } else if (route === "pilot") {
    $("#v-pilot").hidden = false;
    showPilot();
  } else {
    $("#v-pin").hidden = false;
    for (const id of ["#pn-old", "#pn-new", "#pn-new2"]) $(id).value = "";
    tell("#pn-msg", "4 to 8 digits. Signed in anywhere else? Those sign out. Forgotten it? The center can reset it.");
  }
}

// ---------------------------------------------------------------- a slot's 'Mech
const same = (a, b) => JSON.stringify(a || null) === JSON.stringify(b || null);
const edited = () => bay === "firestorm" && draft && pilot && !same({ ...draft, nickname: (draft.nickname || "").trim() }, pilot.mechs[sel] || null)
  && !(pilot.mechs[sel] == null && same(draft, newMech(cat)));
function leaveOk() {
  return !route.startsWith("slot=") || !edited() || ask("Leave Slot " + (sel + 1), "Its changes are not saved.", "Leave");
}

function pickSlot(i) {
  sel = i;
  const m = pilot.mechs[i];
  draft = m ? { ...m } : newMech(cat);
  renderEditor(); show(draft);
}
function setTab(t) {
  tab = t;
  for (const b of document.querySelectorAll(".tabs [data-tab]")) b.setAttribute("aria-selected", String(b.dataset.tab === t));
  $("#tab-mech").hidden = t !== "mech";
  $("#tab-paint").hidden = t !== "paint";
  pref.set("tab", t);
}
for (const b of document.querySelectorAll(".tabs [data-tab]")) b.onclick = () => setTab(b.dataset.tab);

function renderEditor() {
  const m = pilot.mechs[sel];
  $("#ed-chassis").value = draft.chassis;
  fillVariantSelect($("#ed-variant"), cat, draft);
  swatches($("#ed-camo"), cat, cat.livery.camos, "camo", draft.camo, (i) => { draft.camo = i; renderEditor(); viewer.paint(draft); });
  swatches($("#ed-unit"), cat, cat.livery.units, "unit", draft.unit, (i) => { draft.unit = i; renderEditor(); viewer.paint(draft); });
  $("#ed-camo-n").textContent = draft.camo + " of " + cat.livery.camos;
  $("#ed-unit-n").textContent = draft.unit + " of " + cat.livery.units;
  if (document.activeElement !== $("#ed-nick")) $("#ed-nick").value = draft.nickname || "";
  $("#ed-primary-btn").disabled = !m || pilot.primary === sel;
  $("#ed-clear").disabled = !m;
  note("");
}
function note(t, ok) {
  if (!t && edited()) return tell("#ed-msg", "Not saved yet: press SAVE to keep your changes.", "warn");
  tell("#ed-msg", t || slotNote(pilot.mechs[sel], pilot.primary === sel, "'Mech"), t && !ok ? "bad" : "");
}
$("#ed-chassis").onchange = (e) => { draft.chassis = e.target.value; draft.variant = ""; renderEditor(); show(draft); };
$("#ed-variant").onchange = (e) => { draft.variant = e.target.value; showTitle(draft); note(""); };
$("#ed-nick").oninput = (e) => { draft.nickname = e.target.value; showTitle(draft); note(""); };

async function saveSlot(mech) {
  try {
    const j = await api("PUT", "slot", { slot: sel, mech });
    pilot = j.pilot; renderPilot(); pickSlot(sel);
    note(mech ? "Saved to slot " + (sel + 1) + "." : "Slot " + (sel + 1) + " is empty.", true);
  } catch (e) { note(e.message); }
}
$("#ed-save").onclick = () => saveSlot({ ...draft, nickname: (draft.nickname || "").trim() });
$("#ed-clear").onclick = async () => { if (await ask("Empty Slot " + (sel + 1), "The 'Mech saved in it is removed.", "Empty")) saveSlot(null); };
$("#ed-primary-btn").onclick = async () => {
  if (edited() && !(await ask("Make Primary", "Your changes to slot " + (sel + 1) + " are not saved: the pods load the 'Mech as it was saved.", "Make Primary"))) return;
  try {
    const j = await api("PUT", "primary", { slot: sel });
    pilot = j.pilot; renderPilot(); renderEditor();     // (the draft, edited or not, stays as it is)
    note("Your primary now: the pods load this one.", true);
  } catch (e) { note(e.message); }
};

// ---------------------------------------------------------------- the 3D view and its overlay
const viewer = createViewer($("#view"), (t) => { $("#model-note").hidden = !t; if (t) $("#model-note").textContent = t; }, STEEL);
function show(m) { showTitle(m); viewer.show(m, cat); }
function showTitle(m) {
  $("#mech-title").textContent = mechName(m) || m.chassis;
  $("#mech-sub").textContent = (m.nickname ? m.chassis + " · " : "") + (m.variant ? variantLabel(m) : "Stock");
  const spec = specOf(cat, m);
  $("#ov-stats").innerHTML = statsHtml(spec ? spec.stats : null) || '<div class="note">No stats for this one</div>';
  const ws = loadout(spec), eq = (spec && spec.equipment) || [];
  $("#ov-loadout").innerHTML = (ws.length
    ? ws.map(([k, n]) => `<div class="lo-row"><b>${k}×</b><span>${esc(n)}</span></div>`).join("")
    : '<div class="note">No weapons listed</div>') +
    (eq.length ? `<div class="ov-sec" style="margin-top:8px">Equipment</div>` + eq.map((e) => `<div class="lo-row"><b>+</b><span>${esc(e)}</span></div>`).join("") : "");
  // what the 'Mech carries besides its guns (tools\mechequip.py: jump jets, ECM, Beagle probe, AMS, IFF jammer)
  $("#mech-eq").innerHTML = eq.map((e) => `<span>${esc(e)}</span>`).join("");
}
function overlay(on) {
  $("#overlay").hidden = !on;
  $("#ov-toggle").setAttribute("aria-pressed", String(on));
  $("#ov-toggle").classList.toggle("on", on);
  $("#drag-hint").hidden = on;
  pref.set("overlay", on ? "1" : "0");
}
$("#ov-toggle").onclick = () => overlay($("#overlay").hidden);

// ---------------------------------------------------------------- the pilot: name, career, highscores
const num = (v) => (v ?? 0).toLocaleString();
const RANK_CLASS = (r) => (r >= 9 ? "gen" : r >= 5 ? "off" : r >= 4 ? "vet" : r >= 1 ? "enl" : "");
function rankBadge(c) {
  if (!c || !c.short) return "";
  const pips = c.rank >= 5 ? Math.min(c.rank - 4, 5) : 0;
  return `<span class="rk ${RANK_CLASS(c.rank)}" title="${esc(c.title)}">${esc(c.short)}${'<i class="pip"></i>'.repeat(pips)}</span>`;
}
async function showPilot() {
  $("#pl-name").value = pilot.name;
  tell("#pl-msg", "Your name in the pods, on the console and on the highscore list.");
  $("#pl-career").innerHTML = '<div class="note">Loading your stats...</div>';
  $("#hs-list").innerHTML = "";
  if (bay !== "firestorm") return showGameStats();
  let d;
  try { d = await api("GET", "career"); } catch (e) { $("#pl-career").innerHTML = `<div class="note">${esc(e.message)}</div>`; return; }
  const c = d.me;
  if (!c) {
    $("#pl-career").innerHTML = `<div class="head"><span>Career</span></div><div class="note">${esc(d.error || "No career yet.")}</div>`;
  } else {
    const bar = c.next
      ? `<div class="bar"><i style="width:${Math.round(c.progress * 100)}%"></i></div><div class="bar-note">${num(c.xp)} / ${num(c.next_xp)} XP to ${esc(c.next)}</div>`
      : `<div class="bar"><i style="width:100%"></i></div><div class="bar-note">The highest rank</div>`;
    const cell = (v, k) => `<div><b>${v}</b><span>${k}</span></div>`;
    $("#pl-career").innerHTML = `<div class="head"><span>Career</span></div>
      <div class="cr-title">${rankBadge(c)} ${esc(c.title)}</div>${bar}
      <div class="cr-grid">${cell(num(c.matches), "matches")}${cell(num(c.wins), "wins")}${cell(num(c.kills), "kills")}${cell(num(c.deaths), "deaths")}
      ${cell(c.matches ? c.kd.toFixed(2) : "-", "kills / death")}${cell(c.best == null ? "-" : num(c.best), "best match")}
      ${cell(num(c.score), "total score")}${cell(num(c.avg), "average")}</div>`;
  }
  $("#hs-count").textContent = d.pilots ? d.pilots + (d.pilots === 1 ? " pilot" : " pilots") : "";
  const rows = d.board || [];
  let html = "", last = 0;
  for (const r of rows) {
    if (r.place > last + 1) html += '<div class="hs-gap">&middot;&middot;&middot;</div>';
    html += `<div class="hs-row${r.me ? " me" : ""}"><span class="hs-pos">${r.place}</span>
      <span class="hs-who"><b>${esc(r.name)}</b><small>${rankBadge(r)} ${esc(r.title || "")}</small></span>
      <span class="hs-xp"><b>${num(r.xp)}</b><small>XP</small></span></div>`;
    last = r.place;
  }
  if (c && !c.matches) html += `<div class="note">You're not on the list yet: it counts pilots once they've flown a match.</div>`;
  $("#hs-list").innerHTML = html || '<div class="note">No matches flown yet.</div>';
}
async function showGameStats() {
  const g = gameOf(bay);
  let d;
  try { d = await api("GET", "stats?game=" + bay); } catch (e) { $("#pl-career").innerHTML = `<div class="note">${esc(e.message)}</div>`; return; }
  const c = d.me || {}, cell = (v, k) => `<div><b>${v}</b><span>${k}</span></div>`;
  $("#pl-career").innerHTML = `<div class="head"><span>${esc(g.name)}</span></div>` + (c.matches
    ? `<div class="cr-grid">${cell(num(c.matches), "matches")}${cell(num(c.wins), "wins")}${cell(num(c.podiums), "top three")}
       ${cell(c.best == null ? "-" : num(c.best), "best score")}${cell(num(c.score), "total score")}${cell(num(Math.round(c.score / c.matches)), "average")}
       ${cell(num(c.kills), g.id === "bt3" ? "kills" : "wrecked")}${cell(num(c.deaths), g.id === "bt3" ? "deaths" : "wrecks")}</div>`
    : `<div class="note">No ${esc(g.name)} matches yet.</div>`);
  $("#hs-count").textContent = d.pilots ? d.pilots + (d.pilots === 1 ? " pilot" : " pilots") : "";
  $("#hs-list").innerHTML = (d.board || []).map((r) => `<div class="hs-row${r.me ? " me" : ""}"><span class="hs-pos">${r.place}</span>
    <span class="hs-who"><b>${esc(r.name)}</b><small>${num(r.matches)} matches</small></span>
    <span class="hs-xp"><b>${num(r.wins)}</b><small>wins</small></span></div>`).join("") || '<div class="note">No matches flown yet.</div>';
}

$("#pl-save").onclick = async () => {
  const name = $("#pl-name").value.trim();
  if (name === pilot.name) { tell("#pl-msg", "That is your name already."); return; }
  $("#pl-save").disabled = true;
  try {
    pilot = (await api("PUT", "name", { name })).pilot;
    renderPilot();
    await showPilot();
    tell("#pl-msg", "Saved: you are " + pilot.name + " from now on.");
  } catch (e) { tell("#pl-msg", e.message, "bad"); }
  $("#pl-save").disabled = false;
};
$("#pl-name").addEventListener("keydown", (e) => { if (e.key === "Enter") $("#pl-save").click(); });

// ---------------------------------------------------------------- the PIN
$("#pn-save").onclick = async () => {
  const old = $("#pn-old").value.trim(), nw = $("#pn-new").value.trim();
  if (!/^\d{4,8}$/.test(nw)) { tell("#pn-msg", "A PIN is 4 to 8 digits.", "bad"); return; }
  if (nw !== $("#pn-new2").value.trim()) { tell("#pn-msg", "The two new PINs differ.", "bad"); return; }
  $("#pn-save").disabled = true;
  try {
    await api("PUT", "pin", { old, new: nw });
    for (const id of ["#pn-old", "#pn-new", "#pn-new2"]) $(id).value = "";
    tell("#pn-msg", "PIN changed. Sign in with the new one from now on.");
  } catch (e) { tell("#pn-msg", e.message, "bad"); }
  $("#pn-save").disabled = false;
};

// ---------------------------------------------------------------- start
(async () => {
  signinMode(false);
  setTab(pref.get("tab", "mech") === "paint" ? "paint" : "mech");
  overlay(pref.get("overlay", "0") === "1");
  tokenFromAddress();
  if (session.token) {
    try { pilot = (await api("GET", "me")).pilot; await enter(); return; } catch (e) { /* signed out */ }
  }
  $("#signin").hidden = false;
})();

addEventListener("scroll", () => $("#m-head").classList.toggle("stuck", scrollY > 40), { passive: true });
