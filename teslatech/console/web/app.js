// The console kiosk: the five games, the chosen game, the pods' health and
// the settings. Live state comes from the engine (console/main.py) over
// /api/events; every action is a POST to it.
import { createStage } from "./stage.js";

const $ = (s, el = document) => el.querySelector(s);
const $$ = (s, el = document) => [...el.querySelectorAll(s)];
const esc = s => String(s ?? "").replace(/[&<>"]/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));

const BLURB = {
  redplanet: "Hover-racing on Mars. Thread the canals, steal the line, boost past the pack and survive to the flag.",
  rp4: "The 2012 Tesla edition: eleven tracks, twenty-six racers, day and night, and the Martian Death Race.",
  bt3: "The Tesla 3.0 classic: 'Mech against 'Mech in the original pods, on the original cockpit.",
  firestorm: "BattleTech: Firestorm as it shipped: the MechWarrior 4 era pod game, five MFDs and all.",
  ultimate: "Firestorm rebuilt: high-definition worlds, new lighting and shadows, and the Mercenaries 'Mechs.",
};
const STATE = { idle: "Idle", selected: "Awaiting setup", setup: "Set up - stand by", launching: "Launching",
  ingame: "In game", ended: "Match over" };

let S = null;                   // the engine's state, as last pushed
let screen = "home", focus = 0, service = false;
const stage = createStage($("#stage"));

// ------------------------------------------------------------ talking to the engine
async function api(path, body) {
  const r = await fetch(path, body === undefined ? {} : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(j.error || ("HTTP " + r.status));
  return j;
}
async function act(path, body, ok) {
  try { const r = await api(path, body); if (ok || r.message) toast(r.message || ok); return r; }
  catch (e) { toast(e.message, true); }
}
function toast(msg, bad) {
  const t = $("#toast");
  t.textContent = msg; t.className = bad ? "bad" : ""; t.hidden = false;
  clearTimeout(toast.t); toast.t = setTimeout(() => (t.hidden = true), bad ? 5000 : 2600);
}
function modal(html, onclose) {
  $("#modal-body").innerHTML = html; $("#modal").hidden = false;
  modal.onclose = onclose;
}
function closeModal() { $("#modal").hidden = true; if (modal.onclose) modal.onclose(); modal.onclose = null; }
$("#modal-x").onclick = closeModal;
$("#modal").addEventListener("pointerdown", e => { if (e.target.id === "modal") closeModal(); });
function confirmBox(title, text, yes, danger) {
  return new Promise(res => {
    modal(`<h3>${esc(title)}</h3><p>${esc(text)}</p><div class="row" style="margin-top:22px">
      <button class="big ${danger ? "danger" : "primary"}" id="c-yes">${esc(yes)}</button><button class="big ghost" id="c-no">Cancel</button></div>`,
      () => res(false));
    $("#c-yes").onclick = () => { modal.onclose = null; closeModal(); res(true); };
    $("#c-no").onclick = closeModal;
  });
}

const es = new EventSource("/api/events");
es.onmessage = e => { const first = !S; S = JSON.parse(e.data); if (first) start(); render(); };

// ------------------------------------------------------------ screens
function go(name) {
  screen = name;
  $$(".screen").forEach(s => s.classList.toggle("on", s.id === name));
  $$("#nav button").forEach(b => b.classList.toggle("on", b.dataset.go === name || (name === "game" && b.dataset.go === "home")));
  stage.place(name === "home" || name === "game" ? 0.3 : 0.5);
  document.body.classList.toggle("dim", name === "pods" || name === "settings");
  render();
}
$$("#nav button").forEach(b => (b.onclick = () => go(b.dataset.go === "home" && S && S.game ? "game" : b.dataset.go)));

function game(id) { return S.games.find(g => g.id === id); }
function rgb(g) { return g ? g.colour.join(", ") : "106, 168, 224"; }

function start() {
  stage.setModels(S.models);
  focus = Math.max(0, S.games.findIndex(g => g.id === S.game));
  const h = location.hash.slice(1);         // #pods, #settings: a screen to open on (for testing)
  go(["home", "game", "pods", "settings"].includes(h) ? h : S.game ? "game" : "home");
}

function render() {
  if (!S) return;
  const cur = S.game && game(S.game);
  document.documentElement.style.setProperty("--accent", cur ? `rgb(${rgb(cur)})` : "#6aa8e0");
  document.documentElement.style.setProperty("--accent-rgb", rgb(cur));
  $("#now-game").innerHTML = cur ? `Now playing &nbsp;<b>${esc(cur.name)}</b>` : "No game chosen";
  // what the stage shows: the focused game at home, else the chosen one
  stage.show(screen === "home" ? S.games[focus] : cur || S.games[focus]);
  renderPodbar();
  if (screen === "home") renderHome();
  if (screen === "game") renderGame();
  if (screen === "pods") renderPods();
  if (screen === "settings") $("#version").textContent = S.version;
  const anyWarn = S.pods.some(p => !p.online || p.warnings.length);
  $("#nav-pods-warn").hidden = !anyWarn;
}

// ---- home: the five games
function renderHome() {
  const ol = $("#games");
  if (ol.children.length !== S.games.length) {
    ol.innerHTML = S.games.map((g, i) => `<li class="game" data-i="${i}" style="--c: rgb(${rgb(g)}); --crgb: ${rgb(g)}">
      <div class="name">${esc(g.name)}</div><div class="kind">${g.kind === "race" ? "Racing" : "'Mech combat"}</div>
      <div class="more"><p>${esc(BLURB[g.id] || "")}</p><button class="big primary" data-play="${g.id}">Play ${esc(g.name)}</button></div></li>`).join("");
    $$(".game", ol).forEach(li => {
      li.addEventListener("pointerenter", () => setFocus(+li.dataset.i));
      li.addEventListener("click", e => { if (!e.target.dataset.play) setFocus(+li.dataset.i); });
    });
    $$("[data-play]", ol).forEach(b => (b.onclick = () => choose(b.dataset.play)));
  }
  $$(".game", ol).forEach((li, i) => {
    li.classList.toggle("focus", i === focus);
    li.classList.toggle("current", S.games[i].id === S.game);
    const b = $("[data-play]", li);
    b.textContent = S.games[i].id === S.game ? "Back to " + S.games[i].name : "Play " + S.games[i].name;
  });
}
function setFocus(i) {
  if (i === focus) return;
  focus = (i + S.games.length) % S.games.length;
  render();
}
async function choose(id) {
  if (id !== S.game) {
    const r = await act("/api/select", { game: id });
    if (!r) return;
    S.game = id;
  }
  go("game");
}

// ---- the chosen game
function renderGame() {
  const g = game(S.game);
  if (!g) { go("home"); return; }
  $("#game-name").textContent = g.name;
  $("#game-blurb").textContent = BLURB[g.id] || "";
  $("#game-pods").innerHTML = [1, 2, 3, 4].map(n => {
    const p = S.pods.find(p => p.num === n);
    const [cls, txt] = podLook(p, g);
    return `<li><span class="dot ${cls}"></span><span class="n">POD ${n}</span><span class="s">${esc(txt)}</span></li>`;
  }).join("");
}
$("#change-game").onclick = () => go("home");
$("#clear-game").onclick = async () => {
  if (await confirmBox("No game", "Every pod goes back to its idle screen.", "No game")) {
    await act("/api/select", { game: null }); S.game = null; go("home");
  }
};

// A pod's dot and words.
function podLook(p, g) {
  if (!p) return ["bad", "Not found"];
  if (!p.online) return ["bad", "Offline"];
  if (!p.service) return ["warn", "Out of service"];
  let txt = STATE[p.state] || p.state;
  if (g && p.game !== g.id && p.state !== "idle") txt += " (" + ((game(p.game) || {}).name || "another game") + ")";
  if (p.pilot) txt += " - " + p.pilot;
  return [p.warnings.length ? "warn" : "ok", txt];
}

// ---- the pods along the bottom
function renderPodbar() {
  const bar = $("#podbar");
  if (bar.children.length !== 4) {
    bar.innerHTML = [1, 2, 3, 4].map(n => `<div class="podtab" data-n="${n}"><span class="num">${n}</span>
      <div class="what"><div class="st"></div><div class="sub"></div></div><span class="dot"></span></div>`).join("");
    $$(".podtab", bar).forEach(t => (t.onclick = () => go("pods")));
  }
  $$(".podtab", bar).forEach(t => {
    const p = S.pods.find(p => p.num === +t.dataset.n);
    const [cls, txt] = podLook(p, game(S.game));
    t.classList.toggle("offline", !p || !p.online);
    $(".dot", t).className = "dot " + cls + (cls === "ok" ? " pulse" : "");
    $(".st", t).textContent = txt;
    $(".sub", t).textContent = !p ? "Waiting for it to report" : p.warnings.length ? p.warnings.join("; ") : p.online ? "All good" : `Last seen ${ago(p.seen)}`;
  });
}
function ago(s) { return s < 90 ? s + " s ago" : s < 5400 ? Math.round(s / 60) + " min ago" : Math.round(s / 3600) + " h ago"; }

// ---- the pods' health
function renderPods() {
  const grid = $("#pod-grid");
  grid.innerHTML = [1, 2, 3, 4].map(n => {
    const p = S.pods.find(p => p.num === n);
    if (!p) return `<div class="podcard empty"><div>Pod ${n}<br><small>not found on the network</small></div></div>`;
    const [cls, txt] = podLook(p, game(S.game));
    const pill = !p.online ? `<span class="pill bad">Offline</span>` : !p.service ? `<span class="pill warn">Out of service</span>`
      : p.warnings.length ? `<span class="pill warn">Check</span>` : `<span class="pill ok">Online</span>`;
    return `<div class="podcard ${p.online ? "" : "offline"} ${p.warnings.length ? "warn" : ""}" data-key="${esc(p.key)}">
      <div class="head"><span class="num">${n}</span><span class="dot ${cls}"></span>${pill}</div>
      <div class="state">${esc(txt)}</div>
      <div class="meta">${esc(p.name)} &middot; ${esc(p.address)}<br>Version ${esc(p.version)} &middot; ${p.controllers} controller(s) &middot; ${p.screens} screen(s)${p.errors ? ` &middot; <b style="color:var(--warn)">${p.errors} error(s)</b>` : ""}</div>
      ${p.warnings.length ? `<ul class="warnings">${p.warnings.map(w => `<li>${esc(w)}</li>`).join("")}</ul>` : ""}
      <div class="acts">
        <button class="small" data-a="identify">Identify</button>
        <button class="small" data-a="tests">Display test</button>
        <button class="small" data-a="inputs">Input test</button>
        <button class="small" data-a="details">Details</button>
        <button class="small" data-a="log">Log</button>
        <button class="small" data-a="service">${p.service ? "Take out of service" : "Put in service"}</button>
        <button class="small" data-a="restart-app">Restart app</button>
        <button class="small danger" data-a="restart-pc">Restart PC</button>
        <button class="small danger" data-a="shutdown-pc">Shut down</button>
      </div></div>`;
  }).join("");
  $$(".podcard[data-key]", grid).forEach(c => $$("[data-a]", c).forEach(b => (b.onclick = () => podAction(c.dataset.key, b.dataset.a))));
  // pods without a number (just installed), or numbered twice
  const extra = S.pods.filter(p => p.online && (!p.num || p.warnings.some(w => w.startsWith("two pods"))));
  $("#pod-extra").innerHTML = extra.map(p => `<div class="panel" data-key="${esc(p.key)}">
    <span class="pill warn">${p.num ? "Pod " + p.num + " twice" : "New pod"}</span>
    <span style="font-size:19px">${esc(p.name)} at ${esc(p.address)}</span>
    <span style="color:var(--muted)">Make this pod number:</span>
    ${[1, 2, 3, 4].map(n => `<button class="small" data-num="${n}">${n}</button>`).join("")}
    <button class="small" data-a="identify">Identify</button></div>`).join("");
  $$("#pod-extra .panel").forEach(el => {
    $$("[data-num]", el).forEach(b => (b.onclick = () => act(`/api/pod/${encodeURIComponent(el.dataset.key)}/config`, { number: +b.dataset.num }, "Pod number set")));
    $("[data-a]", el).onclick = () => podAction(el.dataset.key, "identify");
  });
}

async function podAction(key, a) {
  const k = encodeURIComponent(key), p = S.pods.find(p => p.key === key), name = p && p.num ? "Pod " + p.num : "The pod";
  if (a === "identify") return act(`/api/pod/${k}/identify`, { seconds: 8 }, name + " shows its number on every screen");
  if (a === "service") return act(`/api/pod/${k}/service`, { in: !p.service });
  if (a === "restart-app") return act(`/api/pod/${k}/app`, { action: "restart" }, name + " is restarting TeslaTech");
  if (a === "restart-pc") {
    if (await confirmBox("Restart " + name, "The PC restarts and comes back in TeslaTech in a minute or two.", "Restart", true))
      act(`/api/pod/${k}/power`, { action: "restart" }, name + " is restarting");
    return;
  }
  if (a === "shutdown-pc") {
    if (await confirmBox("Shut down " + name, "It stays off until its power is switched off and on again.", "Shut down", true))
      act(`/api/pod/${k}/power`, { action: "shutdown" }, name + " is shutting down");
    return;
  }
  if (a === "tests") {
    modal(`<h3>${esc(name)}: display test</h3><p>A pattern on every screen of the pod, the plasma sign too. It ends by itself after 30 seconds.</p>
      <div class="row">${["bars", "grid", "white", "red", "green", "blue"].map(t => `<button class="big ghost" data-t="${t}">${t[0].toUpperCase() + t.slice(1)}</button>`).join("")}
      <button class="big" data-t="off">Off</button></div>`);
    $$("[data-t]").forEach(b => (b.onclick = () => act(`/api/pod/${k}/test`, { pattern: b.dataset.t, seconds: 30 })));
    return;
  }
  if (a === "log") {
    const r = await act(`/api/pod/${k}/log?n=200`);
    if (r) modal(`<h3>${esc(name)}: log</h3><pre>${esc(r.lines.join("\n"))}</pre>`);
    return;
  }
  if (a === "details") {
    const r = await act(`/api/pod/${k}/status`);
    if (!r) return;
    const h = r.health || {};
    const row = (k2, v) => `<dt>${esc(k2)}</dt><dd>${v}</dd>`;
    modal(`<h3>${esc(name)}: details</h3><dl class="kv">
      ${row("Computer", esc(r.name))}${row("Version", esc(r.version))}
      ${row("State", esc(STATE[r.state] || r.state) + (r.game ? " - " + esc((game(r.game) || {}).name || r.game) : ""))}
      ${row("Screens", (h.screens || []).map(s => esc(s.role)).join(", ") + " (" + (h.monitors || []).map(m => m.w + "x" + m.h).join(", ") + ")")}
      ${row("Controllers", (h.controllers || []).map(c => esc(c.name) + " <small>" + esc(c.ids) + "</small>").join("<br>") || "none")}
      ${row("RIO board", h.rio ? esc(h.rio.port) + (h.rio.present ? " - present" : " - <b style='color:var(--bad)'>missing</b>") : "not set")}
      ${row("Plasma sign", h.plasma && h.plasma.port ? esc(h.plasma.port + " (" + h.plasma.kind + ")") + (h.plasma.error ? " - " + esc(h.plasma.error) : "") : "none found")}
      ${row("Serial ports", esc((h.com_ports || []).join(", ") || "none"))}
      ${row("Free disk", h.disk_free_gb + " GB")}
      ${row("Up", ago(h.uptime || 0).replace(" ago", "") + " (TeslaTech " + ago(h.app_uptime || 0).replace(" ago", "") + ")")}
      ${row("Console seen at", esc(r.console || "-"))}</dl>`);
    return;
  }
  if (a === "inputs") {
    let live = true;
    modal(`<h3>${esc(name)}: input test</h3><p>Move every control: each axis and button shows here as the pod reads it.</p><div id="joys">Reading...</div>`, () => (live = false));
    const tick = async () => {
      if (!live) return;
      try {
        const r = await api(`/api/pod/${k}/inputs`);
        $("#joys").innerHTML = r.controllers.length ? r.controllers.map(c => `<div class="joy"><h4>${esc(c.name)} <small style="color:var(--muted)">${esc(c.ids)}</small></h4>
          <div class="axes">${Object.entries(c.axes).map(([a2, v]) => `<span>${a2}</span><div class="bar"><i style="width:${v / 10}%"></i></div><span>${v}</span>`).join("")}</div>
          <div class="buttons">${Array.from({ length: c.nbuttons }, (_, i) => `<span class="${c.buttons.includes(i + 1) ? "on" : ""}">${i + 1}</span>`).join("")}
          ${c.hat !== null ? `<span class="on" style="width:auto;padding:0 10px">hat ${c.hat / 100}&deg;</span>` : ""}</div></div>`).join("")
          : `<p>No controllers: is the pod's stick and throttle plugged in?</p>`;
      } catch (e) { $("#joys").textContent = e.message; }
      setTimeout(tick, 150);
    };
    tick();
  }
}

// ---- settings
const vol = $("#vol-all");
try { vol.value = localStorage.getItem("vol-all") ?? 80; } catch { }
$("#vol-all-v").textContent = vol.value;
vol.oninput = () => { $("#vol-all-v").textContent = vol.value; try { localStorage.setItem("vol-all", vol.value); } catch { } };
$("#shutdown-centre").onclick = async () => {
  if (await confirmBox("Shut down the centre", "Every pod shuts down, then this console. Switch the power off once the screens are dark.", "Shut down everything", true))
    act("/api/centre/shutdown", {});
};
$("#restart-console").onclick = () => act("/api/console/app", { action: "restart" }, "Restarting the console");
$("#exit-windows").onclick = async () => {
  if (await confirmBox("Exit to Windows", "The console closes and the Windows desktop opens. Restart the PC to come back.", "Exit to Windows", true))
    act("/api/console/app", { action: "exit" });
};

// ---- keys: arrows and Enter choose a game; Ctrl+Alt+Shift+F12 opens the service settings
addEventListener("keydown", e => {
  if (e.ctrlKey && e.altKey && e.shiftKey && e.key === "F12") {
    service = !service; $("#service-panel").hidden = !service; go("settings"); e.preventDefault(); return;
  }
  if (!$("#modal").hidden) { if (e.key === "Escape") closeModal(); return; }
  if (screen === "home") {
    if (e.key === "ArrowDown") setFocus(focus + 1);
    else if (e.key === "ArrowUp") setFocus(focus - 1);
    else if (e.key === "Enter") choose(S.games[focus].id);
  } else if (e.key === "Escape" && screen !== "home") go(S.game ? "game" : "home");
});
addEventListener("contextmenu", e => e.preventDefault());

// ---- the clock
const clock = () => ($("#clock").textContent = new Date().toLocaleTimeString([], { hour: "numeric", minute: "2-digit" }));
clock(); setInterval(clock, 10000);
