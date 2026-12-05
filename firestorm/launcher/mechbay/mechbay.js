// The Mech Bay: sign in, five slots, a primary, the 'Mech in 3D (mechbay.py's API).
import * as THREE from "three";
import { GLTFLoader } from "./vendor/three/examples/jsm/loaders/GLTFLoader.js";

const $ = (s) => document.querySelector(s);
const SLOTS = 5;
// the session's token, kept for a reload of the page; storage may be refused (a private window, a frame)
const store = {
  get() { try { return sessionStorage.getItem("mechbay-token") || ""; } catch (e) { return ""; } },
  set(t) { try { t ? sessionStorage.setItem("mechbay-token", t) : sessionStorage.removeItem("mechbay-token"); } catch (e) { /* kept in memory only */ } },
};
let token = store.get();
let pilot = null, cat = null, sel = 0, draft = null;

// ---------------------------------------------------------------- the API
async function api(method, what, body) {
  const r = await fetch("api/" + what, {
    method, headers: { "Content-Type": "application/json", "X-MechBay-Token": token },
    body: body ? JSON.stringify(body) : undefined,
  });
  const j = await r.json().catch(() => ({ error: "no answer" }));
  if (r.status === 401) { signedOut(j.error); throw new Error(j.error); }
  if (!r.ok) throw new Error(j.error || "failed");
  return j;
}
const gamePic = (p) => (p ? "/game/" + p.split("/").map(encodeURIComponent).join("/") : "");
// a camo's or unit's picture: the game's own (tools\mechbay_livery.py), else the console's small one
const liveryPic = (k, i) => (cat.paint && cat.paint[k][i]) || gamePic(cat.livery[k][i]);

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
    token = j.token; store.set(token);
    pilot = j.pilot; enterBay();
  } catch (e) { $("#si-msg").textContent = e.message; }
  $("#si-go").disabled = false;
}
function signedOut(msg) {
  token = ""; store.set(""); pilot = null;
  $("#bay").hidden = true; $("#signin").hidden = false;
  $("#si-pin").value = ""; $("#si-msg").textContent = msg || "";
}
$("#si-go").onclick = signin;
$("#si-new").onclick = () => signinMode(!creating);
for (const id of ["#si-name", "#si-pin", "#si-pin2"]) $(id).addEventListener("keydown", (e) => { if (e.key === "Enter") signin(); });
$("#signout").onclick = async () => { try { await api("POST", "signout"); } catch (e) {} signedOut(); };

// ---------------------------------------------------------------- the bay
async function enterBay() {
  if (!cat) cat = await api("GET", "catalog");
  $("#signin").hidden = true; $("#bay").hidden = false;
  $("#pilot-name").textContent = pilot.name;
  fillChassis();
  sel = pilot.primary || 0;
  pickSlot(sel);
  resize();
}

function mechName(m) { return m ? (m.nickname || m.chassis) : ""; }
function variantLabel(m) {
  if (!m) return "";
  if (!m.variant) return "Stock";
  return m.variant.startsWith(m.chassis) ? m.variant.slice(m.chassis.length).trim() : m.variant;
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
      const camo = liveryPic("camo", m.camo), unit = liveryPic("unit", m.unit);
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
  draft = m ? { ...m } : { chassis: cat.chassis.includes("Mad Cat") ? "Mad Cat" : cat.chassis[0], variant: "", camo: 1, unit: 1, nickname: "" };
  renderSlots(); renderEditor(); show(draft);
}

function fillChassis() {
  // by weight class, light to assault, and by tonnage in each
  const s = $("#ed-chassis"); s.innerHTML = "";
  const stats = (c) => (cat.specs[c] && cat.specs[c].stats) || {};
  const order = ["Light", "Medium", "Heavy", "Assault"];
  const groups = new Map();
  for (const c of cat.chassis) {
    const k = stats(c).class || "Other";
    if (!groups.has(k)) groups.set(k, []);
    groups.get(k).push(c);
  }
  const keys = [...groups.keys()].sort((a, b) => (order.indexOf(a) + 1 || 9) - (order.indexOf(b) + 1 || 9));
  for (const k of keys) {
    const g = document.createElement("optgroup");
    g.label = k;
    for (const c of groups.get(k).sort((a, b) => (stats(a).tonnage || 0) - (stats(b).tonnage || 0) || a.localeCompare(b))) {
      const o = document.createElement("option");
      o.value = c;
      o.textContent = c + (stats(c).tonnage ? "  · " + Math.round(stats(c).tonnage) + " t" : "") + (cat.models[c] ? "" : "  (no 3D yet)");
      g.appendChild(o);
    }
    s.appendChild(g);
  }
}
function fillVariants() {
  const s = $("#ed-variant"); s.innerHTML = "";
  const opts = [{ file: "", label: "Stock" }, ...(cat.variants[draft.chassis] || [])];
  for (const v of opts) {
    const o = document.createElement("option");
    o.value = v.file; o.textContent = v.label || v.file;
    s.appendChild(o);
  }
  s.value = draft.variant || "";
}
function swatches(box, n, kind, cur, set) {
  box.innerHTML = "";
  for (let i = 1; i <= n; i++) {
    const b = document.createElement("button");
    b.className = i === cur ? "on" : ""; b.title = String(i);
    const pic = liveryPic(kind, i);
    b.innerHTML = pic ? `<img src="${pic}" alt="${i}">` : `<span class="num">${i}</span>`;
    b.onclick = () => set(i);
    box.appendChild(b);
  }
}
function renderEditor() {
  const m = pilot.mechs[sel];
  $("#ed-title").textContent = "Slot " + (sel + 1);
  $("#ed-primary").hidden = !(m && pilot.primary === sel);
  $("#ed-chassis").value = draft.chassis;
  fillVariants();
  swatches($("#ed-camo"), cat.livery.camos, "camo", draft.camo, (i) => { draft.camo = i; renderEditor(); applyLivery(); });
  swatches($("#ed-unit"), cat.livery.units, "unit", draft.unit, (i) => { draft.unit = i; renderEditor(); applyLivery(); });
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

// ---------------------------------------------------------------- stats
function showTitle(m) {
  $("#mech-title").textContent = mechName(m) || m.chassis;
  const v = m.variant ? variantLabel(m) : "Stock";
  $("#mech-sub").textContent = (m.nickname ? m.chassis + " · " : "") + v;
  const spec = cat.specs[m.variant || m.chassis] || cat.specs[m.chassis];
  const st = spec ? spec.stats : null;
  showLoadout(spec);
  const box = $("#stats"); box.innerHTML = "";
  if (!st) return;
  const rows = [["Tonnage", st.tonnage, 100, ""], ["Speed", st.speed, 160, ""], ["Armor", st.armor, 100, ""],
    ["Firepower", st.firepower, 100, ""], ["Heat eff.", st.heat_efficiency, 100, ""]];
  box.insertAdjacentHTML("beforeend", `<div class="stat"><span>Class</span><b class="wide">${st.class || ""}</b></div>`);
  for (const [k, v, top] of rows) {
    if (v == null) continue;
    box.insertAdjacentHTML("beforeend",
      `<div class="stat"><span>${k}</span><div class="bar"><i style="width:${Math.min(100, (v / top) * 100)}%"></i></div><b>${Math.round(v)}</b></div>`);
  }
}

// ---------------------------------------------------------------- loadout
// The game's weapon names (CLANERLARGELASERREAR) made readable (Clan ER Large Laser, rear).
const WORDS = [["HEAVYGAUSSRIFLE", "Heavy Gauss Rifle"], ["LIGHTGAUSSRIFLE", "Light Gauss Rifle"], ["GAUSSRIFLE", "Gauss Rifle"],
  ["MACHINEGUN", "Machine Gun"], ["NARCBEACON", "NARC Beacon"], ["THUNDERBOLT", "Thunderbolt"], ["PULSE", "Pulse"],
  ["LARGE", "Large"], ["MEDIUM", "Medium"], ["SMALL", "Small"], ["LASER", "Laser"], ["ULTRA", "Ultra "], ["LBX", "LB-X "],
  ["SSRM", "Streak SRM "], ["SRM", "SRM "], ["MRM", "MRM "], ["LRM", "LRM "], ["PPC", "PPC"], ["AC", "AC/"], ["ER", "ER "]];
function weaponName(w) {
  let s = w, out = "", rear = false, clan = false;
  if (s.startsWith("CLAN")) { clan = true; s = s.slice(4); }
  if (s.endsWith("REAR")) { rear = true; s = s.slice(0, -4); }
  while (s) {
    const m = WORDS.find(([k]) => s.startsWith(k));
    if (m) { out += (out && !/[ /]$/.test(out) ? " " : "") + m[1]; s = s.slice(m[0].length); continue; }
    const d = s.match(/^\d+/);
    if (d) { out += d[0]; s = s.slice(d[0].length); continue; }
    out += s[0]; s = s.slice(1);
  }
  return (clan ? "Clan " : "") + out.trim() + (rear ? " (rear)" : "");
}
function showLoadout(spec) {
  const box = $("#loadout");
  box.innerHTML = "";
  const ws = (spec && spec.weapons) || [];
  if (!ws.length) { box.hidden = true; return; }
  const count = new Map();
  for (const w of ws) count.set(w.name, (count.get(w.name) || 0) + 1);
  box.hidden = false;
  box.insertAdjacentHTML("beforeend", '<div class="lo-head">Loadout</div>');
  for (const [n, k] of count) {
    const row = document.createElement("div");
    row.className = "lo-row";
    row.innerHTML = '<b></b><span></span>';
    row.querySelector("b").textContent = k + "\u00d7";
    row.querySelector("span").textContent = weaponName(n);
    box.appendChild(row);
  }
}

// ---------------------------------------------------------------- the 3D view
const canvas = $("#view");
const renderer = new THREE.WebGLRenderer({ canvas, antialias: true, alpha: true });
renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
renderer.outputColorSpace = THREE.SRGBColorSpace;
renderer.toneMapping = THREE.ACESFilmicToneMapping;
const scene = new THREE.Scene();
const camera = new THREE.PerspectiveCamera(32, 1, 0.1, 200);
scene.add(new THREE.HemisphereLight(0xc8d6e5, 0x2a2016, 1.1));
const key = new THREE.DirectionalLight(0xfff1dc, 2.2); key.position.set(6, 12, 9); scene.add(key);
const rim = new THREE.DirectionalLight(0x8fb4ff, 1.4); rim.position.set(-8, 6, -10); scene.add(rim);
const pad = new THREE.Mesh(new THREE.CircleGeometry(7, 64), new THREE.MeshStandardMaterial({ color: 0x1b2128, roughness: .9, metalness: .2 }));
pad.rotation.x = -Math.PI / 2; scene.add(pad);
const ring = new THREE.Mesh(new THREE.RingGeometry(6.6, 7, 96), new THREE.MeshBasicMaterial({ color: 0xf2a33a, transparent: true, opacity: .35 }));
ring.rotation.x = -Math.PI / 2; ring.position.y = .01; scene.add(ring);
const turn = new THREE.Group(); scene.add(turn);
let yaw = -0.5, spin = 0, model = null, modelFor = "", skins = [], decals = [];
const loader = new GLTFLoader(), texLoader = new THREE.TextureLoader();

function resize() {
  const r = canvas.parentElement.getBoundingClientRect();
  renderer.setSize(r.width, r.height, false);
  camera.aspect = r.width / Math.max(r.height, 1); camera.updateProjectionMatrix();
  frame();
}
addEventListener("resize", resize);

let fit = { h: 10, r: 5 };            // the model's height, and the radius it turns within
function frame(f = fit) {
  fit = f;
  const v = Math.tan(THREE.MathUtils.degToRad(camera.fov / 2));          // half the view, up and down
  const hz = v * camera.aspect;                                           // and across
  const dist = Math.max((f.h * 0.56) / v, (f.r * 1.08) / hz) + f.r;      // all of it in view, either way
  camera.position.set(0, f.h * 0.62, dist);
  camera.lookAt(0, f.h * 0.46, 0);
}

// drag to turn (mouse and touch alike), with a little coasting
let drag = null;
canvas.addEventListener("pointerdown", (e) => { drag = { x: e.clientX, t: performance.now() }; spin = 0; canvas.setPointerCapture(e.pointerId); canvas.classList.add("grabbing"); });
canvas.addEventListener("pointermove", (e) => {
  if (!drag) return;
  const dx = e.clientX - drag.x, now = performance.now();
  yaw += dx * 0.01;
  spin = (dx * 0.01) / Math.max(now - drag.t, 1) * 16;
  drag.x = e.clientX; drag.t = now;
});
const endDrag = () => { drag = null; canvas.classList.remove("grabbing"); };
canvas.addEventListener("pointerup", endDrag);
canvas.addEventListener("pointercancel", endDrag);

renderer.setAnimationLoop(() => {
  if (!drag) { yaw += spin; spin *= 0.94; }
  turn.rotation.y = yaw;
  renderer.render(scene, camera);
});

async function show(m) {
  showTitle(m);
  const url = cat.models[m.chassis];
  if (modelFor === m.chassis && model) { applyLivery(); return; }
  if (model) { turn.remove(model); model = null; }
  modelFor = m.chassis; skins = []; decals = [];
  $("#model-note").hidden = true;
  if (!url) { $("#model-note").hidden = false; $("#model-note").textContent = "No 3D model of the " + m.chassis + " captured yet"; return; }
  const want = m.chassis;
  const gltf = await loader.loadAsync(url);
  if (modelFor !== want) return;
  model = gltf.scene;
  model.traverse((o) => {
    if (!o.isMesh) return;
    const mat = o.material;
    if (mat.userData && mat.userData.role === "decal") decals.push(mat);
    else if (mat.userData && mat.userData.role === "skin" && mat.map) { mat.userData.skin = mat.map.image; skins.push(mat); }
  });
  const box = new THREE.Box3().setFromObject(model);
  let r = 0;
  model.traverse((o) => {
    if (!o.isMesh) return;
    const p = o.geometry.attributes.position;
    for (let k = 0; k < p.count; k++) r = Math.max(r, Math.hypot(p.getX(k), p.getZ(k)));
  });
  frame({ h: box.max.y - box.min.y, r });
  turn.add(model);
  applyLivery();
}

// ---------------------------------------------------------------- camo and unit on the model
// As the game paints a 'Mech: the skin (in the model, unpainted) carries in its alpha how much of it shows
// over the camo, the camo tiled 1:1 on it -  painted = a * skin + (1 - a) * camo  - done here on a canvas
// (tools\mechbay_livery.py has the camos and units out of the game). A model without that (role "skin")
// keeps the paint it was captured in.
const pics = {};
function picture(url) {
  if (!pics[url]) pics[url] = new Promise((ok, no) => { const i = new Image(); i.onload = () => ok(i); i.onerror = no; i.src = url; });
  return pics[url];
}
function pixels(img, w, h) {
  const cv = document.createElement("canvas"); cv.width = w; cv.height = h;
  const g = cv.getContext("2d", { willReadFrequently: true });
  g.drawImage(img, 0, 0, w, h);
  return g.getImageData(0, 0, w, h);
}
const skinPixels = new WeakMap();
function paintSkin(mat, camoImg) {
  const src = mat.userData.skin;
  const w = src.width, h = src.height;
  let base = skinPixels.get(mat);
  if (!base) { base = pixels(src, w, h); skinPixels.set(mat, base); }
  const camo = pixels(camoImg, w, h).data, b = base.data;
  let tex = mat.userData.painted;
  if (!tex) {
    const cv = document.createElement("canvas"); cv.width = w; cv.height = h;
    tex = new THREE.CanvasTexture(cv);
    tex.flipY = false; tex.colorSpace = THREE.SRGBColorSpace; tex.wrapS = tex.wrapT = THREE.RepeatWrapping;
    tex.anisotropy = renderer.capabilities.getMaxAnisotropy();
    mat.userData.painted = tex;
  }
  const g = tex.image.getContext("2d"), out = g.createImageData(w, h), o = out.data;
  for (let k = 0; k < o.length; k += 4) {
    const a = b[k + 3] / 255, c = 1 - a;
    o[k] = b[k] * a + camo[k] * c; o[k + 1] = b[k + 1] * a + camo[k + 1] * c; o[k + 2] = b[k + 2] * a + camo[k + 2] * c; o[k + 3] = 255;
  }
  g.putImageData(out, 0, 0);
  tex.needsUpdate = true;
  mat.map = tex; mat.needsUpdate = true;
}
const unitTex = {};
function unitTexture(i) {
  const url = cat.paint && cat.paint.unit[i];
  if (!url) return null;
  if (!unitTex[i]) {
    const t = texLoader.load(url);
    t.colorSpace = THREE.SRGBColorSpace; t.flipY = false;
    unitTex[i] = t;
  }
  return unitTex[i];
}
let paintSeq = 0;
async function applyLivery() {
  if (!model || !draft) return;
  const seq = ++paintSeq, want = draft;
  const ut = unitTexture(want.unit);
  for (const mat of decals) if (ut) { mat.map = ut; mat.needsUpdate = true; }
  const url = cat.paint && cat.paint.camo[want.camo];
  const note = $("#model-note");
  if (!skins.length || !url) {
    note.hidden = false;
    note.textContent = skins.length ? "No camo pictures yet (tools\\mechbay_livery.py)" : "This model shows the paint it was captured in";
    return;
  }
  note.hidden = true;
  const img = await picture(url);
  if (seq !== paintSeq) return;
  for (const mat of skins) paintSkin(mat, img);
}

// ---------------------------------------------------------------- start
(async () => {
  signinMode(false);
  const h = location.hash.match(/^#t=([\w-]+)/);   // a session handed in the address (a kiosk, a test)
  if (h) { token = h[1]; store.set(token); history.replaceState(null, "", location.pathname); }
  if (token) {
    try { pilot = (await api("GET", "me")).pilot; enterBay(); return; } catch (e) { /* signed out */ }
  }
  $("#signin").hidden = false;
})();
