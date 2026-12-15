// The spectator's screen on the console's second monitor: what is playing,
// the countdown and the standings - and, for the games whose hub knows where
// everyone is (BattleTech 3.0, Red Planet), the arena from above, live.
"use strict";
const $ = s => document.querySelector(s);
const esc = s => String(s ?? "").replace(/[&<>"]/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
const POD_COLOURS = ["#ffb020", "#4fa3e0", "#e05a4f", "#6cc36c"];
const CPU_COLOUR = "#9aa3ad";
let S = null, mapData = null, mapFor = null, clockAt = null;

function ordinal(n) { const s = ["th", "st", "nd", "rd"], v = n % 100; return n + (s[(v - 20) % 10] || s[v] || s[0]); }
function fmt(s) { return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0"); }
function game(id) { return S && S.games.find(g => g.id === id); }
function settingName(m, key) {
  const v = m && m.settings ? m.settings[key] : null;
  return v ? String(v).replace(/([a-z'])([A-Z])/g, "$1 $2").replace(/-\d+$/, "").replace(/_/g, " ") : "";
}

const es = new EventSource("/api/events");
es.onmessage = e => { S = JSON.parse(e.data); render(); };

function render() {
  const g = game(S.game), m = S.match && S.match.game === S.game ? S.match : null;
  const rgb = g ? g.colour.join(", ") : "106, 168, 224";
  document.documentElement.style.setProperty("--accent", `rgb(${rgb})`);
  document.documentElement.style.setProperty("--accent-rgb", rgb);
  $("#game").textContent = g ? g.name : "";
  const status = m ? m.status : null, run = m && m.run || {};
  $("#sub").textContent = m ? (settingName(m, "map") || "") : "";

  // the left: the arena (hub games, while racing), or a big word
  const positions = run.positions || [];
  const showMap = status === "running" && positions.length > 0;
  $("#map").style.display = showMap ? "block" : "none";
  let hero = "";
  if (!g) hero = "";
  else if (!m) hero = `<div><div class="big">${esc(g.short || g.name)}</div><div class="bar"></div><div class="small">Next match soon</div></div>`;
  else if (status === "setup") hero = `<div><div class="big">GET READY</div><div class="small">Pilots, to your pods</div></div>`;
  else if (status === "launching") hero = `<div><div class="big">LAUNCHING</div><div class="small">${esc(settingName(m, "map"))}</div></div>`;
  else if (status === "running" && !showMap) hero = `<div><div class="big">${esc(g.short || g.name)}</div><div class="small">Live</div></div>`;
  else if (status === "ended") {
    const top = ((m.results || {}).standings || [])[0];
    hero = top ? `<div><div class="small">Winner</div><div class="big">${esc(top.pilot)}</div><div class="bar"></div></div>` : "";
  }
  // a pilot's own view, when the pods share them: the next pilot every 20 s, the map an inset
  const views = status === "running" ? (m.views || []) : [];
  const pov = views.length ? views[Math.floor(Date.now() / 20000) % views.length] : null;
  $("#pov").hidden = !pov;
  $("#left").classList.toggle("with-pov", !!pov);
  if (pov) {
    if ($("#pov-img").dataset.url !== pov.url) { $("#pov-img").dataset.url = pov.url; $("#pov-img").src = pov.url; }
    const row = (run.standings || []).find(r => r.pod === pov.pod) || {};
    $("#pov-tag").innerHTML = `${esc(pov.pilot)}<small>Pod ${pov.pod}${row.vehicle ? " &middot; " + esc(row.vehicle) : ""}${row.place ? " &middot; " + ordinal(row.place) : ""}</small>`;
  } else if ($("#pov-img").dataset.url) {
    $("#pov-img").dataset.url = ""; $("#pov-img").removeAttribute("src");     // (the stream closed)
  }
  $("#hero").innerHTML = showMap || pov ? "" : hero;
  if (showMap) loadMap(m);

  // the right: the clock, and the standings (or the line-up before a match)
  clockAt = status === "running" && run.remaining != null ? [run.remaining, Date.now()] : null;
  $("#clock").textContent = clockAt ? fmt(run.remaining) : "";
  $("#phase").textContent = { setup: "The line-up", launching: "The line-up",
    running: run.live_scores === false ? "Scores at the end" : "Live standings", ended: "Final results" }[status] || "";
  let rows = [];
  if (status === "running") rows = run.standings || [];
  else if (status === "ended") rows = (m.results || {}).standings || [];
  else if (m) rows = Object.entries(m.seats).filter(([n, s]) => s).map(([n, s]) => ({ pod: +n, pilot: s.pilot, lineup: true }));
  const cols = m && m.columns ? Object.keys(m.columns) : ["score"];
  $("#board").innerHTML = rows.slice(0, 8).map(r => `<li class="${r.place === 1 ? "first" : ""} ${r.cpu ? "cpu" : ""}">
    <div class="pl">${r.lineup ? r.pod : ordinal(r.place)}</div>
    <div class="who"><div class="name">${esc(r.pilot)}</div><div class="ride">${esc(r.vehicle || "")}</div></div>
    <div><div class="score">${r.lineup ? "" : esc(r[cols[0]] ?? "")}</div><div class="pod">${r.cpu ? "CPU" : r.pod ? "POD " + r.pod : ""}</div></div></li>`).join("");
  if (showMap) drawMap(positions);
}
setInterval(() => {
  if (clockAt) $("#clock").textContent = fmt(Math.max(0, Math.round(clockAt[0] - (Date.now() - clockAt[1]) / 1000)));
}, 500);
// (the pilot whose view is shown changes every 20 s, between the console's updates too)
let povTurn = -1;
setInterval(() => {
  const t = Math.floor(Date.now() / 20000);
  if (t !== povTurn) { povTurn = t; if (S) render(); }
}, 1000);

async function loadMap(m) {
  const key = m.game + "|" + (m.settings && m.settings.map);
  if (mapFor === key) return;
  mapFor = key;
  try { mapData = await (await fetch("/api/spectator/map")).json(); } catch { mapData = null; }
  if (!mapData || !mapData.bounds) mapFor = null;     // asked again until the hub has it
}

// The arena from above: the hub's coordinates (+Y down the screen; heading 0 toward -Y).
function drawMap(positions) {
  const cv = $("#map"), r = cv.getBoundingClientRect(), dpr = devicePixelRatio || 1;
  cv.width = r.width * dpr; cv.height = r.height * dpr;
  const g = cv.getContext("2d");
  g.scale(dpr, dpr);
  g.fillStyle = "#070908"; g.fillRect(0, 0, r.width, r.height);
  let [x0, y0, x1, y1] = (mapData && mapData.bounds) || [-1000, -1000, 1000, 1000];
  const pad = Math.max(x1 - x0, y1 - y0) * .04;
  x0 -= pad; y0 -= pad; x1 += pad; y1 += pad;
  const scale = Math.min(r.width / (x1 - x0), r.height / (y1 - y0));
  const ox = (r.width - (x1 - x0) * scale) / 2, oy = (r.height - (y1 - y0) * scale) / 2;
  const sx = x => ox + (x - x0) * scale, sy = y => oy + (y - y0) * scale;
  // grid
  g.strokeStyle = "rgba(125,255,106,.08)"; g.lineWidth = 1;
  const step = Math.pow(10, Math.floor(Math.log10((x1 - x0) / 4)));
  for (let x = Math.ceil(x0 / step) * step; x < x1; x += step) { g.beginPath(); g.moveTo(sx(x), sy(y0)); g.lineTo(sx(x), sy(y1)); g.stroke(); }
  for (let y = Math.ceil(y0 / step) * step; y < y1; y += step) { g.beginPath(); g.moveTo(sx(x0), sy(y)); g.lineTo(sx(x1), sy(y)); g.stroke(); }
  // the map's objects
  const ro = Math.max(1.5, Math.min(5, 3 * scale));
  for (const [x, y, c] of (mapData && mapData.objects) || []) {
    g.fillStyle = c === 2 ? "rgba(125,255,106,.55)" : "rgba(125,255,106,.3)";
    g.fillRect(sx(x) - ro, sy(y) - ro, ro * 2, ro * 2);
  }
  // everyone
  for (const p of positions) {
    const col = p.pod ? POD_COLOURS[(p.pod - 1) % 4] : CPU_COLOUR, x = sx(p.x), y = sy(p.y);
    if (p.down || !p.live) {
      g.strokeStyle = col; g.lineWidth = 3;
      g.beginPath(); g.moveTo(x - 9, y - 9); g.lineTo(x + 9, y + 9); g.moveTo(x - 9, y + 9); g.lineTo(x + 9, y - 9); g.stroke();
    } else {
      const h = p.heading * Math.PI / 180;
      g.save(); g.translate(x, y); g.rotate(h);
      g.shadowColor = col; g.shadowBlur = 18; g.fillStyle = col;
      g.beginPath(); g.moveTo(0, -16); g.lineTo(11, 12); g.lineTo(0, 6); g.lineTo(-11, 12); g.closePath(); g.fill();
      g.restore();
    }
    g.font = "18px Lucida Console, Consolas, monospace"; g.fillStyle = "#ffb12e"; g.textAlign = "left";
    g.fillText(p.name || "", x + 16, y - 12);
  }
}
addEventListener("resize", () => S && render());
