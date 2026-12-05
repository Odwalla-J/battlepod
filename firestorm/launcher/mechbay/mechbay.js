// The Mech Bay: sign in, five slots, a primary, the 'Mech in 3D (mechbay.py's API).
import * as THREE from "three";
import { GLTFLoader } from "./vendor/three/examples/jsm/loaders/GLTFLoader.js";

const $ = (s) => document.querySelector(s);
const SLOTS = 5;
let token = sessionStorage.getItem("mechbay-token") || "";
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
    token = j.token; sessionStorage.setItem("mechbay-token", token);
    pilot = j.pilot; enterBay();
  } catch (e) { $("#si-msg").textContent = e.message; }
  $("#si-go").disabled = false;
}
function signedOut(msg) {
  token = ""; sessionStorage.removeItem("mechbay-token"); pilot = null;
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
      const camo = cat.livery.camo[m.camo], unit = cat.livery.unit[m.unit];
      if (camo) d.querySelector(".liv").insertAdjacentHTML("beforeend", `<img src="${gamePic(camo)}" alt="">`);
      if (unit) d.querySelector(".liv").insertAdjacentHTML("beforeend", `<img src="${gamePic(unit)}" alt="">`);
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
  const s = $("#ed-chassis"); s.innerHTML = "";
  for (const c of cat.chassis) {
    const o = document.createElement("option");
    o.value = c; o.textContent = c + (cat.models[c] ? "" : "  (no 3D yet)");
    s.appendChild(o);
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
function swatches(box, n, pics, cur, set) {
  box.innerHTML = "";
  for (let i = 1; i <= n; i++) {
    const b = document.createElement("button");
    b.className = i === cur ? "on" : ""; b.title = String(i);
    b.innerHTML = pics[i] ? `<img src="${gamePic(pics[i])}" alt="${i}">` : `<span class="num">${i}</span>`;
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
  swatches($("#ed-camo"), cat.livery.camos, cat.livery.camo, draft.camo, (i) => { draft.camo = i; renderEditor(); applyLivery(); });
  swatches($("#ed-unit"), cat.livery.units, cat.livery.unit, draft.unit, (i) => { draft.unit = i; renderEditor(); applyLivery(); });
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
  const box = $("#stats"); box.innerHTML = "";
  if (!st) return;
  const rows = [["Tonnage", st.tonnage, 100, ""], ["Speed", st.speed, 160, ""], ["Armor", st.armor, 100, ""],
    ["Firepower", st.firepower, 100, ""], ["Heat eff.", st.heat_efficiency, 100, ""]];
  box.insertAdjacentHTML("beforeend", `<div class="stat"><span>Class</span><span></span><b>${(st.class || "").slice(0, 7)}</b></div>`);
  for (const [k, v, top] of rows) {
    if (v == null) continue;
    box.insertAdjacentHTML("beforeend",
      `<div class="stat"><span>${k}</span><div class="bar"><i style="width:${Math.min(100, (v / top) * 100)}%"></i></div><b>${Math.round(v)}</b></div>`);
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

function frame(h = 10) {
  const dist = h * 1.9 / Math.tan(THREE.MathUtils.degToRad(camera.fov / 2)) / 2.0;
  camera.position.set(0, h * 0.62, dist);
  camera.lookAt(0, h * 0.46, 0);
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
    else if (mat.map) skins.push(mat);
  });
  for (const mat of skins) camoShader(mat);
  const box = new THREE.Box3().setFromObject(model);
  frame(box.max.y - box.min.y);
  turn.add(model);
  applyLivery();
}

// ---------------------------------------------------------------- camo and unit on the model
// The game paints the camo into the skin when the 'Mech loads; until that is worked out, a preview:
// the skin's coloured (camo) parts take the chosen pattern, its grey and metal parts stay.
const camoTex = {};
function camoTexture(i) {
  if (camoTex[i]) return camoTex[i];
  const p = cat.livery.camo[i];
  if (!p) return null;
  const t = texLoader.load(gamePic(p));
  t.wrapS = t.wrapT = THREE.RepeatWrapping; t.colorSpace = THREE.SRGBColorSpace; t.magFilter = THREE.LinearFilter;
  return (camoTex[i] = t);
}
function camoShader(mat) {
  mat.userData.camo = { value: null }, mat.userData.camoOn = { value: 0 };
  mat.onBeforeCompile = (sh) => {
    sh.uniforms.camoMap = mat.userData.camo; sh.uniforms.camoOn = mat.userData.camoOn;
    sh.fragmentShader = "uniform sampler2D camoMap; uniform float camoOn;\n" + sh.fragmentShader.replace(
      "#include <map_fragment>",
      `#include <map_fragment>
      if (camoOn > 0.5) {
        vec3 c = diffuseColor.rgb;
        float chroma = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
        float m = smoothstep(0.035, 0.11, chroma);
        float lum = dot(c, vec3(0.299, 0.587, 0.114));
        vec3 pat = texture2D(camoMap, vMapUv * 6.0).rgb;
        diffuseColor.rgb = mix(c, pat * clamp(lum / 0.22, 0.35, 1.6), m * 0.9);
      }`);
  };
  mat.needsUpdate = true;
}
const unitTex = {};
function unitTexture(i) {
  if (unitTex[i]) return unitTex[i];
  const p = cat.livery.unit[i];
  if (!p) return null;
  const img = new Image(), cv = document.createElement("canvas"), t = new THREE.CanvasTexture(cv);
  img.onload = () => {                    // the console's picture: black around the emblem, made clear
    cv.width = img.width; cv.height = img.height;
    const g = cv.getContext("2d"); g.drawImage(img, 0, 0);
    const d = g.getImageData(0, 0, cv.width, cv.height);
    for (let k = 0; k < d.data.length; k += 4) if (d.data[k] + d.data[k + 1] + d.data[k + 2] < 40) d.data[k + 3] = 0;
    g.putImageData(d, 0, 0); t.needsUpdate = true;
  };
  img.src = gamePic(p);
  t.colorSpace = THREE.SRGBColorSpace; t.flipY = false;
  return (unitTex[i] = t);
}
function applyLivery() {
  if (!model || !draft) return;
  const ct = camoTexture(draft.camo);
  for (const mat of skins) { mat.userData.camo.value = ct; mat.userData.camoOn.value = ct ? 1 : 0; }
  const ut = unitTexture(draft.unit);
  for (const mat of decals) if (ut) { mat.map = ut; mat.needsUpdate = true; }
  $("#model-note").hidden = false;
  $("#model-note").textContent = "Camo shown as a preview; the pod paints it as the game does";
}

// ---------------------------------------------------------------- start
(async () => {
  signinMode(false);
  const h = location.hash.match(/^#t=([\w-]+)/);   // a session handed in the address (a kiosk, a test)
  if (h) { token = h[1]; sessionStorage.setItem("mechbay-token", token); history.replaceState(null, "", location.pathname); }
  if (token) {
    try { pilot = (await api("GET", "me")).pilot; enterBay(); return; } catch (e) { /* signed out */ }
  }
  $("#signin").hidden = false;
})();
