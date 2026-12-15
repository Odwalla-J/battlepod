// The console's 3D stage, behind the screens: a dark hangar floor in the
// focused game's colour, drifting dust, and the game's centrepiece turning
// on a lit pad - a 'Mech for the BattleTech games (the Mech Bay's models),
// Mars for the Red Planet games. stage.show(game) changes it with a
// transition; stage.place(x) moves it across the screen.
import * as THREE from "three";
import { GLTFLoader } from "./vendor/three/examples/jsm/loaders/GLTFLoader.js";

export function createStage(canvas) {
  const renderer = new THREE.WebGLRenderer({ canvas, antialias: true });
  // drawn at half the screen's resolution and shown with hard pixels: a 1990s 3D menu
  renderer.setPixelRatio(0.5);
  renderer.outputColorSpace = THREE.SRGBColorSpace;
  renderer.toneMapping = THREE.ACESFilmicToneMapping;
  renderer.toneMappingExposure = 1.05;

  const scene = new THREE.Scene();
  scene.background = new THREE.Color(0x05070a);
  scene.fog = new THREE.Fog(0x05070a, 30, 95);
  const camera = new THREE.PerspectiveCamera(30, 1, 0.1, 400);

  scene.add(new THREE.HemisphereLight(0xc8d6e5, 0x20180f, 0.9));
  const key = new THREE.DirectionalLight(0xfff1dc, 2.4); key.position.set(8, 16, 12); scene.add(key);
  const rim = new THREE.DirectionalLight(0x8fb4ff, 1.6); rim.position.set(-10, 8, -12); scene.add(rim);
  const glow = new THREE.PointLight(0xffffff, 22, 30, 1.8); glow.position.set(0, 0.6, 6); scene.add(glow);

  // ---- the floor: a grid fading into the dark, tinted by the game
  const floorMat = new THREE.ShaderMaterial({
    transparent: true, depthWrite: false,
    uniforms: { uColor: { value: new THREE.Color(0x6aa8e0) }, uTime: { value: 0 } },
    vertexShader: `varying vec2 vP; void main(){ vP = position.xy; gl_Position = projectionMatrix * modelViewMatrix * vec4(position,1.0); }`,
    fragmentShader: `uniform vec3 uColor; uniform float uTime; varying vec2 vP;
      float line(float x, float w){ float f = abs(fract(x - .5) - .5) / fwidth(x); return 1. - min(f / w, 1.); }
      void main(){
        float d = length(vP);
        float g = max(line(vP.x / 2.5, 1.2), line(vP.y / 2.5, 1.2)) * .35 + max(line(vP.x / 12.5, 1.6), line(vP.y / 12.5, 1.6)) * .5;
        float pulse = .5 + .5 * sin(d * .55 - uTime * 1.4);
        float fade = smoothstep(60., 6., d);
        float ring = smoothstep(.35, 0., abs(d - 7.4)) * (.55 + .45 * pulse);
        vec3 c = uColor * (g * (.25 + .2 * pulse) + ring) * fade;
        gl_FragColor = vec4(c, max(max(c.r, c.g), c.b));
      }`,
  });
  const floor = new THREE.Mesh(new THREE.PlaneGeometry(160, 160), floorMat);
  floor.rotation.x = -Math.PI / 2; scene.add(floor);
  const pad = new THREE.Mesh(new THREE.CircleGeometry(7.2, 96),
    new THREE.MeshStandardMaterial({ color: 0x141a20, roughness: .85, metalness: .3 }));
  pad.rotation.x = -Math.PI / 2; pad.position.y = -0.01; scene.add(pad);

  // ---- dust
  const N = 700, pos = new Float32Array(N * 3), speed = new Float32Array(N);
  for (let i = 0; i < N; i++) {
    pos[i * 3] = (Math.random() - .5) * 90; pos[i * 3 + 1] = Math.random() * 30; pos[i * 3 + 2] = (Math.random() - .7) * 90;
    speed[i] = .2 + Math.random() * .8;
  }
  const dustGeo = new THREE.BufferGeometry(); dustGeo.setAttribute("position", new THREE.BufferAttribute(pos, 3));
  const dustMat = new THREE.PointsMaterial({ color: 0x6aa8e0, size: .09, transparent: true, opacity: .55, depthWrite: false });
  scene.add(new THREE.Points(dustGeo, dustMat));

  // ---- the centrepiece, turning
  const holder = new THREE.Group(); scene.add(holder);
  let current = null, currentFor = "", want = "", fit = { h: 10, r: 5 };
  const loader = new GLTFLoader(), cache = {};
  let models = {};

  function marsTexture(hue) {
    // A procedural Mars: layered value noise, ochre to rust, dark maria, polar caps.
    const W = 1024, H = 512, cv = document.createElement("canvas"); cv.width = W; cv.height = H;
    const g = cv.getContext("2d"), img = g.createImageData(W, H);
    const P = new Uint8Array(512); for (let i = 0; i < 256; i++) P[i] = i;
    for (let i = 255; i > 0; i--) { const j = (Math.random() * (i + 1)) | 0; [P[i], P[j]] = [P[j], P[i]]; }
    for (let i = 0; i < 256; i++) P[256 + i] = P[i];
    const fade = t => t * t * (3 - 2 * t);
    const val = (x, y) => {
      const xi = Math.floor(x) & 255, yi = Math.floor(y) & 255, xf = x - Math.floor(x), yf = y - Math.floor(y);
      const h = (a, b) => P[P[a] + b] / 255;
      const u = fade(xf), v = fade(yf);
      return (h(xi, yi) * (1 - u) + h(xi + 1, yi) * u) * (1 - v) + (h(xi, yi + 1) * (1 - u) + h(xi + 1, yi + 1) * u) * v;
    };
    const fbm = (x, y) => { let s = 0, a = .5, f = 1; for (let o = 0; o < 6; o++) { s += a * val(x * f, y * f); a *= .5; f *= 2.03; } return s; };
    for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
      const u = x / W * 8, v = y / H * 4;
      const n = fbm(u, v), m = fbm(u * .6 + 9, v * .6 + 3);
      const lat = Math.abs(y / H - .5) * 2;
      let r = 180 + 60 * n, gg = 78 + 40 * n, b = 40 + 24 * n;
      const dark = Math.max(0, m - .52) * 2.6;           // maria
      r -= 90 * dark; gg -= 45 * dark; b -= 18 * dark;
      const cap = Math.max(0, (lat - .86) * 9 + (n - .5));  // polar ice
      const k = Math.min(1, Math.max(0, cap));
      r = r * (1 - k) + 235 * k; gg = gg * (1 - k) + 230 * k; b = b * (1 - k) + 225 * k;
      const i = (y * W + x) * 4;
      img.data[i] = r * hue; img.data[i + 1] = gg; img.data[i + 2] = b; img.data[i + 3] = 255;
    }
    g.putImageData(img, 0, 0);
    const t = new THREE.CanvasTexture(cv); t.colorSpace = THREE.SRGBColorSpace; t.anisotropy = 8;
    return t;
  }

  function planet(variant) {
    const grp = new THREE.Group();
    const R = 4.2;
    const tex = marsTexture(variant === "rp4" ? 1.05 : 1.0);
    const body = new THREE.Mesh(new THREE.SphereGeometry(R, 96, 64),
      new THREE.MeshStandardMaterial({ map: tex, roughness: .95, metalness: 0, bumpMap: tex, bumpScale: .06 }));
    grp.add(body);
    const atm = new THREE.Mesh(new THREE.SphereGeometry(R * 1.06, 64, 48), new THREE.ShaderMaterial({
      transparent: true, side: THREE.BackSide, depthWrite: false, blending: THREE.AdditiveBlending,
      uniforms: { c: { value: new THREE.Color(0xff8a4a) } },
      vertexShader: `varying vec3 vN; void main(){ vN = normalize(normalMatrix * normal); gl_Position = projectionMatrix * modelViewMatrix * vec4(position,1.); }`,
      fragmentShader: `uniform vec3 c; varying vec3 vN; void main(){ float i = pow(max(0., .72 - dot(vN, vec3(0,0,1.))), 3.); gl_FragColor = vec4(c, 1.) * i; }`,
    }));
    grp.add(atm);
    if (variant === "rp4") {                     // 4.0: Phobos and Deimos in orbit
      for (const [r, s, sp] of [[6.4, .45, .9], [8.6, .3, .5]]) {
        const moon = new THREE.Mesh(new THREE.IcosahedronGeometry(s, 2),
          new THREE.MeshStandardMaterial({ color: 0x8a7a6a, roughness: 1, flatShading: true }));
        moon.userData.orbit = { r, sp, a: Math.random() * 6.28 };
        grp.add(moon);
      }
    }
    grp.position.y = grp.userData.baseY = R + 1.2;
    body.rotation.z = .42;
    grp.userData.spin = body;
    grp.userData.fit = { h: (R + 1.2) * 2, r: R * 1.1 };
    return grp;
  }

  async function mech(url) {
    if (!cache[url]) cache[url] = loader.loadAsync(url).then(g => g.scene);
    const src = await cache[url];
    const m = src.clone(true);
    const box = new THREE.Box3().setFromObject(m);
    let r = 0;
    m.traverse(o => {
      if (!o.isMesh) return;
      const p = o.geometry.attributes.position;
      for (let k = 0; k < p.count; k += 3) r = Math.max(r, Math.hypot(p.getX(k), p.getZ(k)));
    });
    m.userData.fit = { h: box.max.y - box.min.y, r };
    return m;
  }

  // ---- framing: the centrepiece at screen fraction `px` across
  let px = 0.33, pxNow = 0.33;
  function frame() {
    const f = fit, v = Math.tan(THREE.MathUtils.degToRad(camera.fov / 2));
    const dist = Math.max((f.h * 0.62) / v, (f.r * 1.4) / (v * camera.aspect)) + f.r + 4;
    // shift the camera so the centrepiece sits at px of the width
    const shift = (0.5 - pxNow) * 2 * v * camera.aspect * dist;
    camera.position.set(shift, f.h * 0.55, dist);
    camera.lookAt(shift, f.h * 0.48, 0);
  }
  function resize() {
    const w = innerWidth, h = innerHeight;
    renderer.setSize(w, h, false);
    camera.aspect = w / Math.max(h, 1); camera.updateProjectionMatrix();
  }
  addEventListener("resize", resize); resize();

  // ---- changing the centrepiece: the old sinks and fades, the new rises
  let trans = null;           // {out, in, t}
  async function show(game) {
    const id = game ? game.id : "";
    want = id;
    const c = game ? new THREE.Color(...game.colour.map(x => x / 255)) : new THREE.Color(0x6aa8e0);
    tint.to = c;
    if (id === currentFor) return;
    let next = null;
    try {
      if (!game) next = null;
      else if (game.kind === "race") next = planet(id);
      else if (models[id]) next = await mech(models[id]);
    } catch (e) { console.warn("stage:", e); next = null; }
    if (want !== id) return;               // focus moved on while it loaded
    currentFor = id;
    if (trans && trans.out) holder.remove(trans.out);   // a change before the last one finished
    trans = { out: current, in: next, t: 0 };
    current = next;
    if (next) { setOpacity(next, 0); holder.add(next); fit = next.userData.fit || fit; }
  }
  function setOpacity(obj, a) {
    obj.traverse(o => {
      if (!o.material) return;
      for (const m of Array.isArray(o.material) ? o.material : [o.material]) {
        if (m.userData.baseOpacity === undefined) { m.userData.baseOpacity = m.opacity; m.userData.baseTransparent = m.transparent; }
        m.transparent = a < 1 || m.userData.baseTransparent; m.opacity = m.userData.baseOpacity * a;
      }
    });
  }
  const tint = { now: new THREE.Color(0x6aa8e0), to: new THREE.Color(0x6aa8e0) };

  // ---- the loop
  const clock = new THREE.Clock();
  let yaw = 0;
  renderer.setAnimationLoop(() => {
    const dt = Math.min(clock.getDelta(), .05), t = clock.elapsedTime;
    tint.now.lerp(tint.to, 1 - Math.pow(.02, dt));
    floorMat.uniforms.uColor.value.copy(tint.now);
    floorMat.uniforms.uTime.value = t;
    dustMat.color.copy(tint.now);
    glow.color.copy(tint.now);
    pxNow += (px - pxNow) * (1 - Math.pow(.03, dt));
    const p = dustGeo.attributes.position.array;
    for (let i = 0; i < N; i++) { p[i * 3 + 1] += speed[i] * dt * .6; if (p[i * 3 + 1] > 30) p[i * 3 + 1] = 0; }
    dustGeo.attributes.position.needsUpdate = true;

    yaw += dt * 0.22;
    holder.rotation.y = yaw;
    if (current && current.userData.spin) {
      current.userData.spin.rotation.y += dt * .05;
      current.children.forEach(o => { const ob = o.userData.orbit; if (ob) { ob.a += dt * ob.sp * .4; o.position.set(Math.cos(ob.a) * ob.r, Math.sin(ob.a * .7) * .8, Math.sin(ob.a) * ob.r); } });
    }
    if (trans) {
      trans.t = Math.min(1, trans.t + dt / .9);
      const e = 1 - Math.pow(1 - trans.t, 3);
      if (trans.out) { setOpacity(trans.out, 1 - e); trans.out.position.y = (trans.out.userData.baseY || 0) - e * 3; }
      if (trans.in) { setOpacity(trans.in, e); trans.in.position.y = (1 - e) * -3 + (trans.in.userData.baseY || 0); }
      if (trans.t >= 1) { if (trans.out) holder.remove(trans.out); trans = null; }
    }
    camera.position.x += Math.sin(t * .13) * .002;
    frame();
    renderer.render(scene, camera);
  });

  return {
    show,
    place(x) { px = x; },
    setModels(m) { models = m || {}; },
  };
}
