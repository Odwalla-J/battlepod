// The Mech Bay, on a phone and on a computer: sign in, then one screen at a time - a slot's 'Mech (#slot=N), the
// pilot's name and stats (#pilot), the PIN (#pin) - chosen from the menu, or in a wide window from the buttons at
// the top. The layouts are mechbay.css's; the shared parts are core.js; the API is mechbay.py's.
import {
  $, SLOTS, esc, session, setToken, tokenFromAddress, api, liveryPic, mechName, variantLabel, specOf, newMech, liveryName,
  fillChassisSelect, fillVariantSelect, swatches, statsHtml, loadout, createViewer,
} from "./core.js";

let pilot = null, cat = null, sel = 0, draft = null, tab = "mech", route = "";
// The garages a TeslaTech server keeps (GET games): Firestorm's is the bay's own, above; each other game's
// is five rides with that game's settings. bay: the garage shown; garage: its slots, primary.
let games = null, bay = "firestorm", garage = null, gdraft = null;
// the 3D displays' plate: dark, its edge green
const STEEL = { pad: 0x14221a, ring: 0x38e04a, opacity: .4, side: () => 0 };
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
  const coarse = matchMedia("(pointer: coarse)").matches && own < 1000 && innerWidth > own * 1.25 ? innerWidth / own : 1;
  // a computer's window: one plate, larger or smaller with it, as the console's screen
  const desk = innerWidth / coarse >= 1100 && innerHeight / coarse >= 560;
  const z = desk ? coarse * Math.max(.78, Math.min(innerWidth / coarse / 1280, innerHeight / coarse / 760)) : coarse;
  root.style.zoom = z === 1 ? "" : z;
  const w = innerWidth / z, h = innerHeight / z;
  // the app says how far down the camera reaches (its page is up beside it); a browser knows by itself
  const top = /MechBay\/\S+ top=(\d+)/.exec(navigator.userAgent);
  if (top) root.style.setProperty("--top", (h > w ? top[1] : 0) + "px");
  const turned = root.classList.contains("desk") !== desk;
  root.classList.toggle("desk", desk);
  // another game's stats: under its settings in a wide window, else over the display
  if (desk) $("#g-panel").after($("#g-overlay")); else $("#g-ov-toggle").after($("#g-overlay"));
  if (turned && pilot) go();
  root.classList.toggle("wide", w >= 600 && !desk);
  root.classList.toggle("slim", w < 340);
  root.classList.toggle("short", h < 700 && !desk);
  if (fit.w !== w || desk || Math.abs(fit.h - h) > 64) {     // not each time the address bar slides away
    fit.w = w; fit.h = h;
    root.style.setProperty("--vh", h / 100 + "px");
  }
}
fit();
addEventListener("resize", () => { if (!/^(INPUT|SELECT)$/.test(document.activeElement.tagName) || fit.w !== innerWidth) fit(); });

// ---------------------------------------------------------------- a question, and a word
// ask("Empty Slot 2", "Its 'Mech is lost.", "Empty") -> true or false
let answer = null;
function ask(title, text, yes, no = "Cancel", lead = "Are you sure?") {
  if (answer) answer(false);
  $("#ask-h").textContent = title;
  $("#ask-t").innerHTML = (lead ? "<b>" + lead + "</b>" : "") + esc(text);
  $("#ask-yes").textContent = yes;
  $("#ask-no").firstElementChild.textContent = no;
  $("#shade").hidden = false; document.body.classList.add("asking");
  $("#ask-no").focus({ preventScroll: true });
  return new Promise((ok) => { answer = (v) => { answer = null; $("#shade").hidden = true; document.body.classList.remove("asking"); ok(v); }; });
}
$("#ask-yes").onclick = () => answer && answer(true);
$("#ask-no").onclick = () => answer && answer(false);
$("#shade").onclick = (e) => { if (e.target === $("#shade") && answer) answer(false); };
// what came of a button, for a few seconds at the bottom of the screen; kind: "" or "bad"
let saying = 0;
function say(text, kind) {
  clearTimeout(saying);
  $("#say").hidden = !text;
  if (!text) return;
  $("#say").className = "say " + (kind || "");
  $("#say").textContent = text[0].toUpperCase() + text.slice(1);
  saying = setTimeout(() => say(""), kind ? 6000 : 3000);
}

// ---------------------------------------------------------------- the whole screen
// A phone's browser keeps its bars unless asked: the first tap on a button asks for the whole screen. Left (the
// phone's back gesture), it is not asked for again on this visit; the menu's button has it both ways, and remembers.
const phone = matchMedia("(pointer: coarse)").matches && !matchMedia("(pointer: fine)").matches;
const inApp = /; wv\)/.test(navigator.userAgent) || navigator.standalone === true || matchMedia("(display-mode: standalone), (display-mode: fullscreen)").matches;
const canFull = phone && !inApp && !!document.fullscreenEnabled;
let wantFull = canFull && pref.get("full", "1") === "1";
const full = (on) => (on ? document.documentElement.requestFullscreen({ navigationUI: "hide" }) : document.exitFullscreen()).catch(() => {});
function fullLabel() { $("#m-full").firstElementChild.textContent = document.fullscreenElement ? "Leave Full Screen" : "Full Screen"; }
if (canFull) {
  $("#m-full").hidden = false; fullLabel();
  $("#m-full").onclick = () => { const on = !document.fullscreenElement; wantFull = on; pref.set("full", on ? "1" : "0"); full(on); };
  addEventListener("click", (e) => {
    if (wantFull && !document.fullscreenElement && e.target.closest("button, a") && !e.target.closest("#m-full, #m-install, #ask-yes")) full(true);
  }, true);
  document.addEventListener("fullscreenchange", () => { if (!document.fullscreenElement) wantFull = false; fullLabel(); fit(); });
}
// The app: Android's from the server, if it has it; an iPhone's is the page on its home screen. Offered once.
const iphone = /iPhone|iPod/.test(navigator.userAgent);
async function install() {
  if (iphone) return ask("Install Mech Bay", "In Safari, tap Share, then Add to Home Screen. Open Mech Bay from there.", "OK", "Close", "");
  location.href = "MechBay.apk";
  say("Open the download to install it. Android asks once to allow it.");
}
async function offerInstall() {
  if (!phone || inApp || !(iphone || (/Android/.test(navigator.userAgent) && (await api("GET", "app").catch(() => ({}))).apk))) return;
  $("#m-install").hidden = false;
  $("#m-install").onclick = () => { menu(false); install(); };
  if (pref.get("offered", "0") === "1") return;
  pref.set("offered", "1");
  if (iphone) install();
  else if (await ask("Install Mech Bay", "The whole screen without the browser's bars, and its own icon on your phone.", "Install", "Not Now", "Get the app")) install();
}

// ---------------------------------------------------------------- signing in (as on the desktop)
let creating = false;
function signinMode(c) {
  creating = c;
  $("#si-pin2-row").hidden = !c;
  $("#si-go").textContent = c ? "Create pilot" : "Sign in";
  $("#si-new").firstElementChild.textContent = c ? "Back" : "New Pilot";
  $("#signin").classList.toggle("new", c);
  $("#si-pin").placeholder = c ? "4 to 8 digits" : "";
}
async function signin() {
  const name = $("#si-name").value.trim(), pin = $("#si-pin").value.trim();
  if (creating && pin !== $("#si-pin2").value.trim()) { say("The two PINs differ.", "bad"); return; }
  $("#si-go").disabled = true;
  try {
    const j = await api("POST", creating ? "pilots" : "signin", { name, pin });
    setToken(j.token);
    pilot = j.pilot;
    await enter();
  } catch (e) { say(e.message, "bad"); }
  $("#si-go").disabled = false;
}
function signedOut(msg) {
  setToken(""); pilot = null;
  menu(false);
  $("#app").hidden = true; $("#signin").hidden = false;
  $("#si-pin").value = ""; signinMode(false); if (msg) say(msg, "bad");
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
  bar.innerHTML = games.map((g) => `<button type="button" data-game="${g.id}" class="${g.id === bay ? "on" : ""}" aria-pressed="${g.id === bay}" data-kind="${g.id === "redplanet" || g.id === "rp4" ? "racer" : "mech"}"><span>${esc(SHORT[g.id] || g.name)}</span></button>`).join("");
  for (const b of bar.querySelectorAll("button")) b.onclick = () => switchGame(b.dataset.game);
}
async function switchGame(id) {
  if (id === bay || !(await leaveOk())) return;
  bay = id; pref.set("game", id);
  garage = id === "firestorm" ? null : await api("GET", "garage?game=" + id).catch((e) => { note(e.message); return null; });
  renderGames(); renderPilot();
  if (route === "pilot") { showPilot(); return; }      // that game's stats, in place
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
  $("#g-overlay").classList.toggle("none", $("#g-ov-toggle").hidden);
  if ($("#g-ov-toggle").hidden) { $("#g-overlay").hidden = true; return; }
  $("#g-ov-stats").parentElement.hidden = !st.length;
  const all = Object.values(g.models.vehicles);
  const top = (label) => Math.max(1e-9, ...all.map((v) => ((v.stats || []).find((s) => s[0] === label) || [0, 0])[1]));
  const num = (v) => (Math.abs(v) >= 1000 ? Math.round(v).toLocaleString() : String(v));
  $("#g-ov-stats").innerHTML = st.map(([k, v, unit]) => `<div class="stat"><span>${esc(k.replace("Armour", "Armor"))}</span><div class="bar"><i style="width:${
    Math.min(100, (v / top(k)) * 100)}%"></i></div><b>${esc(num(v) + (unit ? " " + unit : ""))}</b></div>`).join("");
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
    say(ride ? "Saved to slot " + (sel + 1) + "." : "Slot " + (sel + 1) + " is empty.");
  } catch (e) { say(e.message, "bad"); }
}
$("#g-save").onclick = () => saveRide({ ...gdraft, nickname: (gdraft.nickname || "").trim() });
$("#g-clear").onclick = async () => { if (await ask("Empty Slot " + (sel + 1), "What is saved in it is removed.", "Empty")) saveRide(null); };
$("#g-primary-btn").onclick = async () => {
  try {
    garage = await api("PUT", "garage/primary", { game: bay, slot: sel });
    renderMenuSlots(); renderRide();
    say("Your primary now: the console seats you in this one.");
  } catch (e) { say(e.message, "bad"); }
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

// the five slots, always in sight: number and name, the primary's corner marked
function renderBays() {
  const own = bay === "firestorm" || !garage, g = gameOf(bay);
  $("#menu-game").textContent = own ? "'Mechs" : g.name;
  $("#bays").innerHTML = Array.from({ length: SLOTS }, (_, i) => {
    const m = own ? pilot.mechs[i] : garage.slots[i], first = m && (own ? pilot : garage).primary === i;
    const name = !m ? "Empty" : own ? mechName(m) : rideTitle(g, m)[0];
    // (the second line and the pictures: for a wide window)
    const more = !m ? "" : own ? (m.nickname ? m.chassis + " · " : "") + variantLabel(m) : rideTitle(g, m)[1];
    const liv = m && own ? [liveryPic(cat, "camo", m.camo), liveryPic(cat, "unit", m.unit)].filter(Boolean).map((u) => `<img src="${u}" alt="">`).join("") : "";
    return `<a href="#slot=${i + 1}" data-route="slot=${i + 1}" class="${m ? "" : "empty"}${first ? " first" : ""}" aria-label="Slot ${i + 1}: ${esc(name)}${first ? ", your primary" : ""}"><b>${i + 1}</b><small>${esc(name)}</small><i class="more">${esc(more)}</i><span class="m-liv">${liv}</span></a>`;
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
  for (const b of document.querySelectorAll("#d-nav [data-to]")) b.classList.toggle("on", route.startsWith(b.dataset.to));
}
// a link in the menu: the route, and the menu closes (the address changes only if it is another screen)
async function goTo(to) {
  menu(false);
  if ("#" + to === location.hash || !(await leaveOk())) return;
  location.hash = "#" + to;
}
for (const box of ["#menu", "#bays"]) $(box).addEventListener("click", (e) => {
  const a = e.target.closest("a[data-route]");
  if (a) { e.preventDefault(); goTo(a.dataset.route); }
});
$("#d-nav").addEventListener("click", (e) => {
  const to = (e.target.closest("[data-to]") || { dataset: {} }).dataset.to;
  if (to === "out") $("#m-signout").click();
  else if (to === "slot") { if (!route.startsWith("slot=")) goTo("slot=" + (sel + 1)); }
  else if (to) goTo(to);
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
  $("#bays").hidden = route === "pilot";       // (with the PIN: in a wide window only, mechbay.css)
  const slot = route.startsWith("slot="), desk = document.documentElement.classList.contains("desk");
  if (slot) sel = +route.slice(5) - 1;
  $("#app").classList.toggle("pin", route === "pin"); $("#app").classList.toggle("solo", $("#games-bar").hidden);
  $("#d-title").textContent = route === "pilot" ? ": Pilot & Stats" : route === "pin" ? ": Change PIN" : ": " + (SHORT[bay] || "Garage");
  for (const h of document.querySelectorAll(".d-slot")) h.textContent = "Slot " + (sel + 1);
  // (a wide window keeps the slot's display beside the PIN)
  if ((slot || (desk && route === "pin")) && bay !== "firestorm" && garage) {
    $("#v-garage").hidden = false;
    pickRide(sel);
  } else if (slot || (desk && route === "pin")) {
    $("#v-mech").hidden = false;
    pickSlot(sel);
    viewer.resize();
  }
  if (route === "pilot") {
    $("#v-pilot").hidden = false;
    showPilot();
  } else if (route === "pin") {
    $("#v-pin").hidden = false;
    for (const id of ["#pn-old", "#pn-new", "#pn-new2"]) $(id).value = "";
  }
}

// ---------------------------------------------------------------- a slot's 'Mech
const same = (a, b) => JSON.stringify(a || null) === JSON.stringify(b || null);
// (a ride: each of its game's fields and its nickname, however the server wrote them)
const rideKey = (r) => JSON.stringify([...gameOf(bay).fields.map((f) => String(r[f.key] ?? "")), (r.nickname || "").trim()]);
const edited = () => garage ? !!gdraft && rideKey(gdraft) !== rideKey(garage.slots[sel] || newRide(gameOf(bay))) : draft && pilot && !same({ ...draft, nickname: (draft.nickname || "").trim() }, pilot.mechs[sel] || null)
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
  $("#ed-camo-n").textContent = liveryName("camo", draft.camo);
  $("#ed-unit-n").textContent = liveryName("unit", draft.unit);
  if (document.activeElement !== $("#ed-nick")) $("#ed-nick").value = draft.nickname || "";
  $("#ed-primary-btn").disabled = !m || pilot.primary === sel;
  $("#ed-clear").disabled = !m;
}
const note = (t, ok) => { if (t) say(t, ok ? "" : "bad"); };
$("#ed-chassis").onchange = (e) => { draft.chassis = e.target.value; draft.variant = ""; renderEditor(); show(draft); };
$("#ed-variant").onchange = (e) => { draft.variant = e.target.value; showTitle(draft); };
$("#ed-nick").oninput = (e) => { draft.nickname = e.target.value; showTitle(draft); };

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
const viewer = createViewer($("#view"), (t) => { $("#model-note").hidden = !t; if (t) $("#model-note").textContent = t; },
  { ...STEEL, side: () => (document.documentElement.classList.contains("desk") ? 270 : 0) });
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
// the highscores' columns in a wide window (a phone has the name and the points)
const COLS = (...c) => ["Place", "Pilot", ...c].map((x) => `<span>${x}</span>`).join("");
const cells = (...c) => c.map((x) => `<span class="hs-c">${x}</span>`).join("");
async function showPilot() {
  $("#pl-name").value = pilot.name;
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
  $("#hs-cols").innerHTML = COLS("Rank", "Matches", "Kills", "Score", "XP");
  $("#hs-count").textContent = d.pilots ? d.pilots + (d.pilots === 1 ? " pilot" : " pilots") : "";
  const rows = d.board || [];
  let html = "", last = 0;
  for (const r of rows) {
    if (r.place > last + 1) html += '<div class="hs-gap">&middot;&middot;&middot;</div>';
    html += `<div class="hs-row${r.me ? " me" : ""}"><span class="hs-pos">${r.place}</span>
      <span class="hs-who"><b>${esc(r.name)}</b><small>${rankBadge(r)} ${esc(r.title || "")}</small></span>
      ${cells(rankBadge(r) + " " + esc(r.title || ""), num(r.matches), num(r.kills), num(r.score))}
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
  $("#pl-career").innerHTML = `<div class="head"><span>${esc(g.name)}</span></div>
    <div class="cr-grid">${cell(num(c.matches), "matches")}${cell(num(c.wins), "wins")}${cell(num(c.podiums), "top three")}
      ${cell(c.best == null ? "-" : num(c.best), "best score")}${cell(num(c.score), "total score")}${cell(c.matches ? num(Math.round(c.score / c.matches)) : "-", "average")}
      ${cell(num(c.kills), g.id === "bt3" ? "kills" : "wrecked")}${cell(num(c.deaths), g.id === "bt3" ? "deaths" : "wrecks")}</div>`;
  $("#hs-count").textContent = d.pilots ? d.pilots + (d.pilots === 1 ? " pilot" : " pilots") : "";
  $("#hs-cols").innerHTML = COLS("", "", "", "Matches", "Wins");
  $("#hs-list").innerHTML = (d.board || []).map((r) => `<div class="hs-row${r.me ? " me" : ""}"><span class="hs-pos">${r.place}</span>
    <span class="hs-who"><b>${esc(r.name)}</b><small>${num(r.matches)} matches</small></span>
    ${cells("", "", "", num(r.matches))}
    <span class="hs-xp"><b>${num(r.wins)}</b><small>wins</small></span></div>`).join("") || '<div class="note">No matches flown yet.</div>';
}

$("#pl-save").onclick = async () => {
  const name = $("#pl-name").value.trim();
  if (name === pilot.name) { say("That is your name already."); return; }
  $("#pl-save").disabled = true;
  try {
    pilot = (await api("PUT", "name", { name })).pilot;
    renderPilot();
    await showPilot();
    say("Saved: you are " + pilot.name + " from now on.");
  } catch (e) { say(e.message, "bad"); }
  $("#pl-save").disabled = false;
};
$("#pl-name").addEventListener("keydown", (e) => { if (e.key === "Enter") $("#pl-save").click(); });

// ---------------------------------------------------------------- the PIN
$("#pn-save").onclick = async () => {
  const old = $("#pn-old").value.trim(), nw = $("#pn-new").value.trim();
  if (!/^\d{4,8}$/.test(nw)) { say("A PIN is 4 to 8 digits.", "bad"); return; }
  if (nw !== $("#pn-new2").value.trim()) { say("The two new PINs differ.", "bad"); return; }
  $("#pn-save").disabled = true;
  try {
    await api("PUT", "pin", { old, new: nw });
    for (const id of ["#pn-old", "#pn-new", "#pn-new2"]) $(id).value = "";
    say("PIN changed. Sign in with the new one from now on.");
  } catch (e) { say(e.message, "bad"); }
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
offerInstall();
addEventListener("scroll", () => $("#m-head").classList.toggle("stuck", scrollY > 40), { passive: true });
