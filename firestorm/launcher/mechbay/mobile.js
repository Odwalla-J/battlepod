// The Mech Bay on a phone (mobile.html): the same sign-in as the desktop's, then one screen at a time, chosen
// from the menu (the burger, top right) - a slot's 'Mech (#slot=N), the pilot's name and stats (#pilot), the
// PIN (#pin). The shared parts are core.js; the API is mechbay.py's.
import {
  $, SLOTS, esc, session, setToken, tokenFromAddress, api, liveryPic, mechName, variantLabel, specOf, newMech,
  fillChassisSelect, fillVariantSelect, swatches, statsHtml, loadout, createViewer,
} from "./core.js";

let pilot = null, cat = null, sel = 0, draft = null, tab = "mech", route = "";
// a viewer's own conveniences (may be refused: a private window)
const pref = {
  get(k, d) { try { const v = localStorage.getItem("mechbay-m-" + k); return v == null ? d : v; } catch (e) { return d; } },
  set(k, v) { try { localStorage.setItem("mechbay-m-" + k, v); } catch (e) { /* this visit only */ } },
};

// ---------------------------------------------------------------- signing in (as on the desktop)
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
    pilot = j.pilot;
    await enter();
  } catch (e) { $("#si-msg").textContent = e.message; }
  $("#si-go").disabled = false;
}
function signedOut(msg) {
  setToken(""); pilot = null;
  menu(false);
  $("#app").hidden = true; $("#signin").hidden = false;
  $("#si-pin").value = ""; $("#si-msg").textContent = msg || "";
}
session.onSignedOut = signedOut;
$("#si-go").onclick = signin;
$("#si-new").onclick = () => signinMode(!creating);
for (const id of ["#si-name", "#si-pin", "#si-pin2"]) $(id).addEventListener("keydown", (e) => { if (e.key === "Enter") signin(); });

async function enter() {
  if (!cat) cat = await api("GET", "catalog");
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

// ---------------------------------------------------------------- the menu
function menu(open) {
  $("#menu").classList.toggle("open", open);
  $("#scrim").hidden = !open;
  $("#burger").setAttribute("aria-expanded", String(open));
  $("#burger").classList.toggle("x", open);
  document.body.classList.toggle("menu-open", open);
}
$("#burger").onclick = () => menu(!$("#menu").classList.contains("open"));
$("#scrim").onclick = () => menu(false);
addEventListener("keydown", (e) => { if (e.key === "Escape") menu(false); });
$("#m-signout").onclick = async () => { try { await api("POST", "signout"); } catch (e) {} signedOut(); };

function renderMenuSlots() {
  const box = $("#menu-slots"); box.innerHTML = "";
  for (let i = 0; i < SLOTS; i++) {
    const m = pilot.mechs[i];
    const a = document.createElement("a");
    a.className = "m-item m-slot" + (m ? "" : " empty");
    a.href = "#slot=" + (i + 1);
    a.dataset.route = "slot=" + (i + 1);
    const liv = m ? [liveryPic(cat, "camo", m.camo), liveryPic(cat, "unit", m.unit)].filter(Boolean).map((u) => `<img src="${u}" alt="">`).join("") : "";
    a.innerHTML = `<span class="m-n">${i + 1}</span>
      <span><b>${m ? esc(mechName(m)) : "Empty bay"}${m && pilot.primary === i ? ' <span class="star">★ PRIMARY</span>' : ""}</b>
      <small>${m ? esc((m.nickname ? m.chassis + " · " : "") + variantLabel(m)) : "Choose a 'Mech for this slot"}</small></span>
      <span class="m-liv">${liv}</span>`;
    box.appendChild(a);
  }
  markMenu();
}
function markMenu() {
  for (const a of document.querySelectorAll("#menu [data-route]")) a.classList.toggle("on", a.dataset.route === route);
}
// a link in the menu: the route, and the menu closes (the address changes only if it is another screen)
$("#menu").addEventListener("click", (e) => {
  const a = e.target.closest("a[data-route]");
  if (!a) return;
  e.preventDefault();
  menu(false);
  const to = "#" + a.dataset.route;
  if (to === location.hash) return;
  if (!leaveOk()) return;
  location.hash = to;
});

// ---------------------------------------------------------------- the screens (#slot=N, #pilot, #pin)
addEventListener("hashchange", () => { if (pilot) go(); });
function go() {
  const h = location.hash.slice(1);
  route = /^(slot=[1-5]|pilot|pin)$/.test(h) ? h : "slot=" + ((pilot.primary || 0) + 1);
  markMenu();
  for (const v of ["mech", "pilot", "pin"]) $("#v-" + v).hidden = true;
  scrollTo(0, 0);
  if (route.startsWith("slot=")) {
    $("#v-mech").hidden = false;
    pickSlot(+route.slice(5) - 1);
    viewer.resize();
  } else if (route === "pilot") {
    $("#v-pilot").hidden = false;
    showPilot();
  } else {
    $("#v-pin").hidden = false;
    for (const id of ["#pn-old", "#pn-new", "#pn-new2"]) $(id).value = "";
    $("#pn-msg").textContent = ""; $("#pn-msg").className = "msg";
  }
}

// ---------------------------------------------------------------- a slot's 'Mech
const same = (a, b) => JSON.stringify(a || null) === JSON.stringify(b || null);
const edited = () => draft && pilot && !same({ ...draft, nickname: (draft.nickname || "").trim() }, pilot.mechs[sel] || null)
  && !(pilot.mechs[sel] == null && same(draft, newMech(cat)));
function leaveOk() {
  return !route.startsWith("slot=") || !edited() || confirm("Leave slot " + (sel + 1) + " without saving its changes?");
}

function pickSlot(i) {
  sel = i;
  const m = pilot.mechs[i];
  draft = m ? { ...m } : newMech(cat);
  renderEditor(); show(draft);
}
function setTab(t) {
  tab = t;
  for (const b of document.querySelectorAll(".m-tabs [data-tab]")) b.setAttribute("aria-selected", String(b.dataset.tab === t));
  $("#tab-mech").hidden = t !== "mech";
  $("#tab-paint").hidden = t !== "paint";
  pref.set("tab", t);
}
for (const b of document.querySelectorAll(".m-tabs [data-tab]")) b.onclick = () => setTab(b.dataset.tab);

function renderEditor() {
  const m = pilot.mechs[sel];
  $("#ed-title").textContent = "Slot " + (sel + 1);
  $("#ed-primary").hidden = !(m && pilot.primary === sel);
  $("#ed-chassis").value = draft.chassis;
  fillVariantSelect($("#ed-variant"), cat, draft);
  swatches($("#ed-camo"), cat, cat.livery.camos, "camo", draft.camo, (i) => { draft.camo = i; renderEditor(); viewer.paint(draft); });
  swatches($("#ed-unit"), cat, cat.livery.units, "unit", draft.unit, (i) => { draft.unit = i; renderEditor(); viewer.paint(draft); });
  $("#ed-camo-n").textContent = "#" + draft.camo;
  $("#ed-unit-n").textContent = "#" + draft.unit;
  if (document.activeElement !== $("#ed-nick")) $("#ed-nick").value = draft.nickname || "";
  $("#ed-primary-btn").disabled = !m || pilot.primary === sel;
  $("#ed-clear").disabled = !m;
  note("");
}
function note(t, ok) {
  const el = $("#ed-msg");
  if (!t && edited()) { el.className = "msg warn"; el.textContent = "Unsaved changes: Save to slot keeps them"; return; }
  el.className = "msg" + (ok ? " ok" : ""); el.textContent = t || "";
}
$("#ed-chassis").onchange = (e) => { draft.chassis = e.target.value; draft.variant = ""; renderEditor(); show(draft); };
$("#ed-variant").onchange = (e) => { draft.variant = e.target.value; showTitle(draft); note(""); };
$("#ed-nick").oninput = (e) => { draft.nickname = e.target.value; showTitle(draft); note(""); };

async function saveSlot(mech) {
  try {
    const j = await api("PUT", "slot", { slot: sel, mech });
    pilot = j.pilot; renderPilot(); pickSlot(sel);
    note(mech ? "Saved to slot " + (sel + 1) : "Slot emptied", true);
  } catch (e) { note(e.message); }
}
$("#ed-save").onclick = () => saveSlot({ ...draft, nickname: (draft.nickname || "").trim() });
$("#ed-clear").onclick = () => { if (confirm("Empty slot " + (sel + 1) + "?")) saveSlot(null); };
$("#ed-primary-btn").onclick = async () => {
  if (edited() && !confirm("Slot " + (sel + 1) + " has unsaved changes: the pods load the saved 'Mech. Make it primary anyway?")) return;
  try {
    const j = await api("PUT", "primary", { slot: sel });
    pilot = j.pilot; renderPilot(); renderEditor();     // (the draft, edited or not, stays as it is)
    note("Primary: the pods load this one", true);
  } catch (e) { note(e.message); }
};

// ---------------------------------------------------------------- the 3D view and its overlay
const viewer = createViewer($("#view"), (t) => { $("#model-note").hidden = !t; if (t) $("#model-note").textContent = t; });
function show(m) { showTitle(m); viewer.show(m, cat); }
function showTitle(m) {
  $("#mech-title").textContent = mechName(m) || m.chassis;
  $("#mech-sub").textContent = (m.nickname ? m.chassis + " · " : "") + (m.variant ? variantLabel(m) : "Stock");
  const spec = specOf(cat, m);
  $("#ov-stats").innerHTML = statsHtml(spec ? spec.stats : null) || '<div class="hint">No stats for this one</div>';
  const ws = loadout(spec);
  $("#ov-loadout").innerHTML = ws.length
    ? ws.map(([k, n]) => `<div class="lo-row"><b>${k}×</b><span>${esc(n)}</span></div>`).join("")
    : '<div class="hint">No weapons listed</div>';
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
  $("#pl-msg").textContent = ""; $("#pl-msg").className = "msg";
  $("#pl-career").innerHTML = '<div class="hint">Loading your stats...</div>';
  $("#hs-list").innerHTML = "";
  let d;
  try { d = await api("GET", "career"); } catch (e) { $("#pl-career").innerHTML = `<div class="msg">${esc(e.message)}</div>`; return; }
  const c = d.me;
  if (!c) {
    $("#pl-career").innerHTML = `<div class="ed-head"><span>Career</span></div><div class="hint">${esc(d.error || "No career yet.")}</div>`;
  } else {
    const bar = c.next
      ? `<div class="bar"><i style="width:${Math.round(c.progress * 100)}%"></i></div><div class="bar-note">${num(c.xp)} / ${num(c.next_xp)} XP to ${esc(c.next)}</div>`
      : `<div class="bar"><i style="width:100%"></i></div><div class="bar-note">The highest rank</div>`;
    const cell = (v, k) => `<div><b>${v}</b><span>${k}</span></div>`;
    $("#pl-career").innerHTML = `<div class="ed-head"><span>Career</span></div>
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
  if (c && !c.matches) html += `<div class="hint hs-note">You're not on the list yet: it counts pilots once they've flown a match.</div>`;
  $("#hs-list").innerHTML = html || '<div class="hint">No matches flown yet.</div>';
}
$("#pl-save").onclick = async () => {
  const name = $("#pl-name").value.trim();
  if (name === pilot.name) { $("#pl-msg").className = "msg"; $("#pl-msg").textContent = "That's your name already"; return; }
  $("#pl-save").disabled = true;
  try {
    pilot = (await api("PUT", "name", { name })).pilot;
    renderPilot();
    await showPilot();
    $("#pl-msg").className = "msg ok"; $("#pl-msg").textContent = "Saved: you're " + pilot.name + " from now on";
  } catch (e) { $("#pl-msg").className = "msg"; $("#pl-msg").textContent = e.message; }
  $("#pl-save").disabled = false;
};
$("#pl-name").addEventListener("keydown", (e) => { if (e.key === "Enter") $("#pl-save").click(); });

// ---------------------------------------------------------------- the PIN
$("#pn-save").onclick = async () => {
  const old = $("#pn-old").value.trim(), nw = $("#pn-new").value.trim(), el = $("#pn-msg");
  el.className = "msg";
  if (!/^\d{4,8}$/.test(nw)) { el.textContent = "A PIN is 4 to 8 digits"; return; }
  if (nw !== $("#pn-new2").value.trim()) { el.textContent = "The two new PINs differ"; return; }
  $("#pn-save").disabled = true;
  try {
    await api("PUT", "pin", { old, new: nw });
    for (const id of ["#pn-old", "#pn-new", "#pn-new2"]) $(id).value = "";
    el.className = "msg ok"; el.textContent = "PIN changed: sign in with the new one from now on";
  } catch (e) { el.textContent = e.message; }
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
