// The Mech Bay's shared parts, for its page (mechbay.js): the session and
// the API (mechbay.py), names, the catalog's order, and the 'Mech in 3D painted as the game paints it.
import * as THREE from "three";
import { GLTFLoader } from "./vendor/three/examples/jsm/loaders/GLTFLoader.js";

export const $ = (s) => document.querySelector(s);
export const SLOTS = 5;
export const esc = (s) => String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

// ---------------------------------------------------------------- the session and the API
// the session's token, kept for a reload of the page; storage may be refused (a private window, a frame)
const store = {
  get() { try { return sessionStorage.getItem("mechbay-token") || ""; } catch (e) { return ""; } },
  set(t) { try { t ? sessionStorage.setItem("mechbay-token", t) : sessionStorage.removeItem("mechbay-token"); } catch (e) { /* kept in memory only */ } },
};
export const session = { token: store.get(), onSignedOut: () => {} };
export function setToken(t) { session.token = t || ""; store.set(session.token); }
// a session handed in the address (a kiosk, a test): #t=<token>
export function tokenFromAddress() {
  const h = location.hash.match(/^#t=([\w-]+)/);
  if (h) { setToken(h[1]); history.replaceState(null, "", location.pathname + location.search); }
}

export async function api(method, what, body) {
  const r = await fetch("api/" + what, {
    method, headers: { "Content-Type": "application/json", "X-MechBay-Token": session.token },
    body: body ? JSON.stringify(body) : undefined,
  });
  const j = await r.json().catch(() => ({ error: "no answer" }));
  if (r.status === 401) { setToken(""); session.onSignedOut(j.error); throw new Error(j.error); }
  if (!r.ok) throw new Error(j.error || "failed");
  return j;
}

// ---------------------------------------------------------------- names and pictures
export const gamePic = (p) => (p ? "/game/" + p.split("/").map(encodeURIComponent).join("/") : "");
// The names of the camos and units, 1 to 16 and 1 to 17. The camos': the game's own table (tables\\skinstable.tbl),
// but for the six whose picture is no longer what its name says (9, 11-15), which are named for the picture. The
// units have no names in the game: the BattleTech factions' insignia (7 and 15: what they show).
const NAMES = {
  camo: ["Ops Blue", "Ops Red", "Ops Yellow", "Ops Olive Drab", "Ops Purple", "Ops Cyan", "Ops Orange", "Ops Charcoal",
    "Desert", "Tree Line", "Smoke", "Black Flame", "Tiger Gold", "Lava", "Seascape", "Jungle"],
  unit: ["House Steiner", "House Kurita", "House Davion", "House Liao", "House Marik", "ComStar", "Sextant", "Star League",
    "Clan Wolf", "Clan Jade Falcon", "Clan Ghost Bear", "Clan Hell's Horses", "Clan Coyote", "Clan Blood Spirit",
    "White Hawk", "Clan Goliath Scorpion", "331st Minnesota Tribe"],
};
export const liveryName = (kind, i) => NAMES[kind][i - 1] || "#" + i;
// a camo's or unit's picture: the game's own (tools\mechbay_livery.py), else the console's small one
export const liveryPic = (cat, k, i) => (cat.paint && cat.paint[k][i]) || gamePic(cat.livery[k][i]);

export function mechName(m) { return m ? (m.nickname || m.chassis) : ""; }
export function variantLabel(m) {
  if (!m) return "";
  if (!m.variant) return "Stock";
  return m.variant.startsWith(m.chassis) ? m.variant.slice(m.chassis.length).trim() : m.variant;
}
export const specOf = (cat, m) => cat.specs[m.variant || m.chassis] || cat.specs[m.chassis];
export const newMech = (cat) => ({ chassis: cat.chassis.includes("Mad Cat") ? "Mad Cat" : cat.chassis[0], variant: "", camo: 1, unit: 1, nickname: "" });

// the chassis by weight class, light to assault, and by tonnage in each: [[class, [chassis...]]...]
export function chassisGroups(cat) {
  const stats = (c) => (cat.specs[c] && cat.specs[c].stats) || {};
  const order = ["Light", "Medium", "Heavy", "Assault"];
  const groups = new Map();
  for (const c of cat.chassis) {
    const k = stats(c).class || "Other";
    if (!groups.has(k)) groups.set(k, []);
    groups.get(k).push(c);
  }
  const keys = [...groups.keys()].sort((a, b) => (order.indexOf(a) + 1 || 9) - (order.indexOf(b) + 1 || 9));
  return keys.map((k) => [k, groups.get(k).sort((a, b) => (stats(a).tonnage || 0) - (stats(b).tonnage || 0) || a.localeCompare(b))]);
}
export function chassisLabel(cat, c) {
  const st = (cat.specs[c] && cat.specs[c].stats) || {};
  return c + (st.tonnage ? "  · " + Math.round(st.tonnage) + " t" : "") + (cat.models[c] ? "" : "  (no 3D yet)");
}
// a <select> of the chassis, grouped
export function fillChassisSelect(sel, cat) {
  sel.innerHTML = "";
  for (const [k, list] of chassisGroups(cat)) {
    const g = document.createElement("optgroup");
    g.label = k;
    for (const c of list) {
      const o = document.createElement("option");
      o.value = c; o.textContent = chassisLabel(cat, c);
      g.appendChild(o);
    }
    sel.appendChild(g);
  }
}
export function fillVariantSelect(sel, cat, m) {
  sel.innerHTML = "";
  for (const v of [{ file: "", label: "Stock" }, ...(cat.variants[m.chassis] || [])]) {
    const o = document.createElement("option");
    o.value = v.file; o.textContent = v.label || v.file;
    sel.appendChild(o);
  }
  sel.value = m.variant || "";
}
// camo or unit swatches, 1..n
export function swatches(box, cat, n, kind, cur, set) {
  box.innerHTML = "";
  for (let i = 1; i <= n; i++) {
    const b = document.createElement("button");
    b.className = i === cur ? "on" : ""; b.title = liveryName(kind, i); b.type = "button";
    const pic = liveryPic(cat, kind, i);
    b.innerHTML = pic ? `<img src="${pic}" alt="${esc(liveryName(kind, i))}">` : `<span class="num">${i}</span>`;
    b.onclick = () => set(i);
    box.appendChild(b);
  }
}

// ---------------------------------------------------------------- stats and loadout
// [label, value, top of the bar]
export function statRows(st) {
  return [["Tonnage", st.tonnage, 100], ["Speed", st.speed, 160], ["Armor", st.armor, 100],
    ["Firepower", st.firepower, 100], ["Heat eff.", st.heat_efficiency, 100]].filter((r) => r[1] != null);
}
export function statsHtml(st) {
  if (!st) return "";
  let h = `<div class="stat"><span>Class</span><b class="wide">${esc(st.class || "")}</b></div>`;
  for (const [k, v, top] of statRows(st))
    h += `<div class="stat"><span>${k}</span><div class="bar"><i style="width:${Math.min(100, (v / top) * 100)}%"></i></div><b>${Math.round(v)}</b></div>`;
  return h;
}
// The game's weapon names (CLANERLARGELASERREAR) made readable (Clan ER Large Laser, rear).
const WORDS = [["HEAVYGAUSSRIFLE", "Heavy Gauss Rifle"], ["LIGHTGAUSSRIFLE", "Light Gauss Rifle"], ["GAUSSRIFLE", "Gauss Rifle"],
  ["MACHINEGUN", "Machine Gun"], ["NARCBEACON", "NARC Beacon"], ["THUNDERBOLT", "Thunderbolt"], ["PULSE", "Pulse"],
  ["LARGE", "Large"], ["MEDIUM", "Medium"], ["SMALL", "Small"], ["LASER", "Laser"], ["ULTRA", "Ultra "], ["LBX", "LB-X "],
  ["SSRM", "Streak SRM "], ["SRM", "SRM "], ["MRM", "MRM "], ["LRM", "LRM "], ["PPC", "PPC"], ["AC", "AC/"], ["ER", "ER "]];
export function weaponName(w) {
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
// [[count, readable name]...] of a spec's weapons; rounds per weapon in brackets, as the pod games show them
export function loadout(spec) {
  const count = new Map();
  for (const w of (spec && spec.weapons) || []) {
    const key = weaponName(w.name) + (w.ammo != null ? ` (${w.ammo})` : "");
    count.set(key, (count.get(key) || 0) + 1);
  }
  return [...count].map(([n, k]) => [k, n]);
}

// ---------------------------------------------------------------- the 3D view
// createViewer(canvas, note, look) - look {pad, ring, opacity, side}: the plate's colors, and
// side(): how much of the canvas's right something covers (pixels: the model keeps to the rest); note(text) shows a line about the model (null: none).
export function createViewer(canvas, note, look = {}) {
  const renderer = new THREE.WebGLRenderer({ canvas, antialias: true, alpha: true });
  renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
  renderer.outputColorSpace = THREE.SRGBColorSpace;
  renderer.toneMapping = THREE.ACESFilmicToneMapping;
  const scene = new THREE.Scene();
  const camera = new THREE.PerspectiveCamera(32, 1, 0.1, 200);
  scene.add(new THREE.HemisphereLight(0xc8d6e5, 0x2a2016, 1.1));
  const key = new THREE.DirectionalLight(0xfff1dc, 2.2); key.position.set(6, 12, 9); scene.add(key);
  const rim = new THREE.DirectionalLight(0x8fb4ff, 1.4); rim.position.set(-8, 6, -10); scene.add(rim);
  const pad = new THREE.Mesh(new THREE.CircleGeometry(7, 64), new THREE.MeshStandardMaterial({ color: look.pad ?? 0x1b2128, roughness: .9, metalness: .2 }));
  pad.rotation.x = -Math.PI / 2; scene.add(pad);
  const ring = new THREE.Mesh(new THREE.RingGeometry(6.6, 7, 96), new THREE.MeshBasicMaterial({ color: look.ring ?? 0xf2a33a, transparent: true, opacity: look.opacity ?? .35 }));
  ring.rotation.x = -Math.PI / 2; ring.position.y = .01; scene.add(ring);
  const turn = new THREE.Group(); scene.add(turn);
  // The pod games' models are flat colours, darker than the Firestorm skins: more light for them (showGlb).
  const fill = new THREE.AmbientLight(0xffffff, 0); scene.add(fill);
  const front = new THREE.DirectionalLight(0xffffff, 0); front.position.set(0, 6, 14); scene.add(front);
  function podLight(on) {
    fill.intensity = on ? 1.1 : 0; front.intensity = on ? 1.6 : 0;
    renderer.toneMappingExposure = on ? 1.25 : 1;
  }
  let yaw = -0.5, spin = 0, model = null, modelFor = "", skins = [], decals = [], cat = null, livery = null;
  const loader = new GLTFLoader(), texLoader = new THREE.TextureLoader();

  let fit = { h: 10, r: 5 };            // the model's height, and the radius it turns within
  function frame(f = fit) {
    fit = f;
    const v = Math.tan(THREE.MathUtils.degToRad(camera.fov / 2));          // half the view, up and down
    const w = canvas.parentElement.clientWidth, side = look.side ? look.side() : 0;
    const hz = v * camera.aspect * (w > side ? (w - side) / w : 1);         // and across
    const dist = Math.max((f.h * 0.56) / v, (f.r * 1.08) / hz) + f.r;      // all of it in view, either way
    camera.position.set(0, f.h * 0.62, dist);
    camera.lookAt(0, f.h * 0.46, 0);
    const h = canvas.parentElement.clientHeight;
    if (side && w > side) camera.setViewOffset(w, h, side / 2, 0, w, h); else camera.clearViewOffset();
    pad.scale.setScalar(Math.min(1, f.r * 1.12 / 7)); ring.scale.copy(pad.scale);      // a small racer's plate is small too
  }
  function resize() {
    const r = canvas.parentElement.getBoundingClientRect();
    renderer.setSize(r.width, r.height, false);
    camera.aspect = r.width / Math.max(r.height, 1); camera.updateProjectionMatrix();
    frame();
  }
  addEventListener("resize", resize);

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

  // the 'Mech m ({chassis, camo, unit}) of the catalog c
  async function show(m, c) {
    cat = c; livery = m;
    const url = cat.models[m.chassis];
    podLight(false);
    if (modelFor === m.chassis && model) { paint(m); return; }
    if (model) { turn.remove(model); model = null; }
    modelFor = m.chassis; skins = []; decals = [];
    note(null);
    if (!url) { note("No 3D model of the " + m.chassis + " captured yet"); return; }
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
    paint(livery);
  }

  // ---- camo and unit on the model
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
  async function paint(m) {
    livery = m;
    if (!model || !m || !cat) return;
    const seq = ++paintSeq;
    const ut = unitTexture(m.unit);
    for (const mat of decals) if (ut) { mat.map = ut; mat.needsUpdate = true; }
    const url = cat.paint && cat.paint.camo[m.camo];
    if (!skins.length || !url) {
      note(skins.length ? "No camo pictures yet (tools\\mechbay_livery.py)" : "This model shows the paint it was captured in");
      return;
    }
    note(null);
    const img = await picture(url);
    if (seq !== paintSeq) return;
    for (const mat of skins) paintSkin(mat, img);
  }

  // ---- a pod game's model (tools\podgltf.py: BattleTech 3.0's 'Mechs, Red Planet's racers): its materials
  // are named m<slot>, and a scheme {m<slot>: "#rrggbb"} - the game's own colours for a paint - repaints them
  async function showGlb(url, scheme) {
    const key = "glb:" + url;
    if (modelFor !== key || !model) {
      if (model) { turn.remove(model); model = null; }
      modelFor = key; skins = []; decals = []; cat = null;
      note(null);
      const gltf = await loader.loadAsync(url).catch(() => null);
      if (modelFor !== key) return;
      if (!gltf) { note("No 3D model of this one yet"); return; }
      model = gltf.scene;
      const box = new THREE.Box3().setFromObject(model);
      let r = 0;
      model.traverse((o) => {
        if (!o.isMesh) return;
        o.material.userData.lit = o.material.emissive && o.material.emissive.getHex() !== 0;
        o.material.metalness = 0; o.material.roughness = 0.85;      // (no environment to reflect: metal reads black)
        const p = o.geometry.attributes.position;
        for (let k = 0; k < p.count; k++) r = Math.max(r, Math.hypot(p.getX(k), p.getZ(k)));
      });
      frame({ h: Math.max(box.max.y - box.min.y, r * 0.9), r });
      turn.add(model);
    }
    podLight(true);
    if (scheme) model.traverse((o) => {
      if (!o.isMesh || !scheme[o.material.name]) return;
      o.material.color.set(scheme[o.material.name]);
      if (o.material.userData.lit) o.material.emissive.set(scheme[o.material.name]);
    });
  }
  function clear() { if (model) turn.remove(model); model = null; modelFor = ""; note(null); podLight(false); }

  return { resize, show, paint, showGlb, clear };
}
