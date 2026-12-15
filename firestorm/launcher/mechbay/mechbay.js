// The Mech Bay (desktop): sign in, five slots, a primary, the 'Mech in 3D (mechbay.py's API; core.js the
// parts the phone's page, mobile.js, shares).
import {
  $, SLOTS, session, setToken, tokenFromAddress, api, liveryPic, mechName, variantLabel, specOf, newMech,
  fillChassisSelect, fillVariantSelect, swatches, statsHtml, loadout, createViewer,
} from "./core.js";

let pilot = null, cat = null, sel = 0, draft = null;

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
  $("#signin").hidden = true; $("#bay").hidden = false;
  $("#pilot-name").textContent = pilot.name;
  fillChassisSelect($("#ed-chassis"), cat);
  sel = pilot.primary || 0;
  pickSlot(sel);
  viewer.resize();
}

function renderSlots() {
  const box = $("#slots"); box.innerHTML = "";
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
  $("#ed-camo-n").textContent = "#" + draft.camo;
  $("#ed-unit-n").textContent = "#" + draft.unit;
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
  signinMode(false);
  tokenFromAddress();
  if (session.token) {
    try { pilot = (await api("GET", "me")).pilot; enterBay(); return; } catch (e) { /* signed out */ }
  }
  $("#signin").hidden = false;
})();
