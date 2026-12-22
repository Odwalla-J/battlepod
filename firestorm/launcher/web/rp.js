// Firestorm launcher: Red Planet - VWE's hover racing on battlepod's emulator.
// Through /api/rp (launcher/rp.py): the release, the race's choices, the
// cockpit's window and sound (redplanet.ini), and the race itself.
"use strict";

let R = null;            // /api/rp, as last read
let RS = {};             // the settings, as edited
const RP_COLOURS = ["#ff7a3a", "#4ad0ff", "#7dff6a", "#ff5a8a", "#ffe14a", "#b88cff", "#5affd8", "#ff9a5a"];

async function loadRp() {
  for (let i = 0; i < 100 && !S; i++) await new Promise(r => setTimeout(r, 50));
  R = await api("/api/rp");
  if (!R.available) {
    $("#rp-error").hidden = false;
    $("#rp-error").textContent = "Red Planet is not with this launcher: it needs the redplanet folder beside it (cockpit.exe, battlepod.exe, tools, Game Files).";
    return;
  }
  RS = Object.assign({}, R.settings);
  renderRp();
}
const rpVehicleName = id => { const v = (R.vehicles || []).find(v => v.id === +id); return v ? v.name : "Racer " + id; };
const rpOptions = (list, cur) => list.map(([v, t]) => `<option value="${esc(v)}" ${String(v) === String(cur) ? "selected" : ""}>${esc(t)}</option>`).join("");
const rpVehicleOptions = cur => rpOptions((R.vehicles || []).map(v => [v.id, v.name]), cur);

function renderRp() {
  const s = RS;
  $("#rp-error").hidden = R.files_ok && R.built;
  $("#rp-error").textContent = !R.built ? "The emulator is missing from the redplanet folder." : !R.files_ok ? "Where is the release? Set its Game Files folder below." : "";
  $("#rp-checks").innerHTML =
    `<span class="pill ${R.built ? "ok" : "bad"}">${R.built ? "Emulator ready" : "No emulator"}</span>` +
    `<span class="pill ${R.files_ok ? "ok" : "bad"}">${R.files_ok ? "Release found" : "No release"}</span>` +
    `<span class="pill">${(R.scenarios || []).length} tracks, ${(R.vehicles || []).length} racers</span>`;
  if (document.activeElement !== $("#rp-files")) $("#rp-files").value = R.game_files || "";
  $("#rp-pilot").value = s["game.pilot"] || "";
  $("#rp-vehicle").innerHTML = rpVehicleOptions(s["game.vehicle"]);
  $("#rp-scenario").innerHTML = rpOptions((R.scenarios || []).map(c => [c.file, c.name]), s["game.scenario"]);
  const maxBots = 7 - (+s["game.remote"] || 0);
  $("#rp-bots").innerHTML = rpOptions([0, 1, 2, 3, 4, 5, 6, 7].filter(n => n <= maxBots).map(n => [n, n ? `${n} CPU racer${n > 1 ? "s" : ""}` : "None"]), Math.min(+s["game.bots"] || 0, maxBots));
  $("#rp-remote").value = s["game.remote"] || "0";
  $("#rp-minutes").value = s["game.minutes"] || "0";
  $("#rp-mode").value = s["game.mode"] || "standard";
  $("#rp-skill").value = s["game.rp_skill"] || "2";
  $("#rp-join-host").value = s["game.join_host"] || "";
  $("#rp-join-seat").innerHTML = rpOptions([2, 3, 4, 5, 6, 7, 8].map(n => [n, "Seat " + n]), s["game.join_seat"] || 2);
  $("#rp-size").value = ["960", "1280", "1440", "1920"].includes(s["view.w"]) ? s["view.w"] : "960";
  const mons = (S && S.monitors) || [];
  $("#rp-mon").innerHTML = mons.map(m => `<option value="${m.n}">Monitor ${m.n}${m.primary ? " (main)" : ""} - ${m.w} x ${m.h}</option>`).join("");
  $("#rp-mon").value = s["view.monitor"] || "1";
  $("#rp-full").checked = s["view.fullscreen"] === "1";
  $("#rp-radar").checked = s["radar.show"] !== "0";
  $("#rp-sound").checked = s["sound.enabled"] !== "0";
  $("#rp-volume").value = s["sound.volume"] || "80";
  $("#rp-volume-n").textContent = ($("#rp-volume").value) + "%";
  renderRpOpponents();
  renderRpRoster();
  renderRpJoy();
  renderRace();
}
function renderRpOpponents() {
  const n = +RS["game.bots"] || 0;
  const opp = (RS["game.opponents"] || "").split(",").filter(x => x !== "");
  while (opp.length < n) opp.push(String(opp.length % Math.max(1, (R.vehicles || []).length)));
  $("#rp-opponents").innerHTML = n ? opp.slice(0, n).map((v, i) => `<select data-rpopp="${i}">${rpVehicleOptions(v)}</select>`).join("") : `<span class="hint">-</span>`;
  $$("select[data-rpopp]").forEach(el => el.addEventListener("change", () => {
    const list = (RS["game.opponents"] || "").split(",");
    while (list.length <= +el.dataset.rpopp) list.push("0");
    list[+el.dataset.rpopp] = el.value;
    setRp({ "game.opponents": list.join(",") });
  }));
}
async function renderRpRoster() {
  try {
    if (!P || !P.roster) P = await api("/api/pilots");
  } catch (e) { return; }
  const names = ((P && P.roster) || []).map(p => p.name).sort((a, b) => a.localeCompare(b));
  $("#rp-roster").innerHTML = `<option value="">From the roster...</option>` + names.map(n => `<option>${esc(n)}</option>`).join("");
}

// Settings are saved as they change (redplanet.ini); the next race uses them.
let rpSaveTimer = null, rpPending = {};
function setRp(changes, now) {
  Object.assign(RS, changes);
  Object.assign(rpPending, changes);
  clearTimeout(rpSaveTimer);
  const send = async () => {
    const out = rpPending;
    rpPending = {};
    const r = await api("/api/rp/save", out);
    status(r.ok ? "Saved to redplanet.ini." : "Error: " + r.error, !r.ok);
  };
  if (now) return send();
  rpSaveTimer = setTimeout(send, 300);
}
$("#rp-pilot").addEventListener("input", e => setRp({ "game.pilot": e.target.value }));
$("#rp-roster").addEventListener("change", e => {
  if (!e.target.value) return;
  const name = e.target.value.slice(0, 8);
  $("#rp-pilot").value = name;
  setRp({ "game.pilot": name });
  e.target.value = "";
});
$("#rp-vehicle").addEventListener("change", e => setRp({ "game.vehicle": e.target.value }));
$("#rp-scenario").addEventListener("change", e => setRp({ "game.scenario": e.target.value }));
$("#rp-bots").addEventListener("change", e => { setRp({ "game.bots": e.target.value }); renderRpOpponents(); });
$("#rp-remote").addEventListener("change", e => { setRp({ "game.remote": e.target.value }); renderRp(); });
$("#rp-minutes").addEventListener("change", e => setRp({ "game.minutes": e.target.value }));
$("#rp-mode").addEventListener("change", e => setRp({ "game.mode": e.target.value }));
$("#rp-skill").addEventListener("change", e => setRp({ "game.rp_skill": e.target.value }));
$("#rp-join-host").addEventListener("input", e => setRp({ "game.join_host": e.target.value.trim() }));
$("#rp-join-seat").addEventListener("change", e => setRp({ "game.join_seat": e.target.value }));
// The window keeps the picture's shape: 4:3 and the strip's 84 of 480 under it.
$("#rp-size").addEventListener("change", e => { const w = +e.target.value; setRp({ "view.w": String(w), "view.h": String(Math.round(w * 3 / 4 + w * 84 / 480)), "view.strip": "1" }); });
function rpScreen() {
  const on = $("#rp-full").checked, m = ((S && S.monitors) || []).find(m => m.n == $("#rp-mon").value);
  if (on && m) setRp({ "view.fullscreen": "1", "view.monitor": String(m.n), "view.x": String(m.x + 20), "view.y": String(m.y + 20) });
  else setRp({ "view.fullscreen": on ? "1" : "0", "view.monitor": $("#rp-mon").value });
}
$("#rp-full").addEventListener("change", rpScreen);
$("#rp-mon").addEventListener("change", rpScreen);
$("#rp-radar").addEventListener("change", e => setRp({ "radar.show": e.target.checked ? "1" : "0" }));
$("#rp-sound").addEventListener("change", e => setRp({ "sound.enabled": e.target.checked ? "1" : "0" }));
$("#rp-volume").addEventListener("input", e => { $("#rp-volume-n").textContent = e.target.value + "%"; setRp({ "sound.volume": e.target.value }); });
$("#rp-join").addEventListener("click", async () => {
  status("Joining...", true);
  const r = await api("/api/rp/join", { "game.join_host": $("#rp-join-host").value.trim(), "game.join_seat": $("#rp-join-seat").value });
  status(r.ok ? r.message : "Error: " + r.error, !r.ok);
});
$("#rp-files-save").addEventListener("click", async () => {
  const r = await api("/api/rp/save", { "game.files": $("#rp-files").value.trim() });
  status(r.ok ? "The release is " + $("#rp-files").value.trim() : "Error: " + r.error, !r.ok);
  loadRp();
});
$("#rp-start").addEventListener("click", async () => {
  status("Starting the race...", true);
  const r = await api("/api/rp/start", RS);
  status(r.ok ? r.message : "Error: " + r.error, !r.ok);
  setTimeout(pollRace, 1500);
});
$("#rp-stop").addEventListener("click", async () => {
  const r = await api("/api/rp/stop", {});
  status(r.ok ? "Race stopped." : "Error: " + r.error, !r.ok);
  pollRace();
});

// ------------------------------------------------------------ the track, live
function renderRace() {
  const b = R && R.battle, run = R && R.running;
  $("#rp-start").disabled = !!run || !R.files_ok || !R.built;
  $("#rp-stop").disabled = !run;
  $("#rp-start").textContent = run ? "Racing" : "Race";
  const mmss = t => `${Math.floor(t / 60)}:${String(Math.floor(t % 60)).padStart(2, "0")}`;
  $("#rp-clock").textContent = !b ? "No race yet" : b.finished ? `${b.scenario} - finished`
    : b.left != null ? `${b.scenario} - ${mmss(b.left)} left` : `${b.scenario} - ${mmss(b.t)}${b.over ? " - over" : run ? "" : " - stopped"}`;
  $("#rp-log").textContent = (R.log || []).join("\n");
  drawRace(b);
  let pods = (b && b.pods) || [];
  // The game's order (as its HUD places racers): score, then zones, then
  // distance - the finish's frozen places once there are some.
  if (b && b.places) pods = b.places.map(n => pods.find(p => p.node === n)).filter(Boolean);
  else pods = [...pods].sort((x, y) => (y.score || 0) - (x.score || 0) || (y.zones || 0) - (x.zones || 0) || (y.dist || 0) - (x.dist || 0));
  $("#rp-score tbody").innerHTML = pods.map((p, i) => {
    const c = RP_COLOURS[(p.node - 1) % RP_COLOURS.length];
    const who = p.remote ? ` <span class="hint">seat ${p.node}${p.joined ? "" : ", waiting"}</span>` : p.human ? ` <span class="hint">you</span>` : "";
    return `<tr><td>${b && (b.places || pods.some(p => p.live)) ? (i + 1) + ". " : ""}<span class="dotc" style="background:${c}"></span> ${esc(p.name)}${who}</td><td>${esc(rpVehicleName(p.vehicle))}</td>
      <td class="n">${p.score || 0}</td><td class="n">${p.zones || 0}</td><td class="n">${Math.round(p.dist || 0)} m</td>
      <td class="n">${p.live ? Math.round(p.speed) + " kph" : b && (b.finished || b.over) ? "-" : "loading"}</td></tr>`;
  }).join("") || `<tr><td colspan="6" class="hint">Race to start one.</td></tr>`;
  if (b && b.finished && pods.length && renderRace.told !== b.id) {
    renderRace.told = b.id;
    status(`Race over: ${pods[0].name} wins - ${pods.map((p, i) => `${i + 1}. ${p.name} (${p.score || 0} points)`).join(", ")}.`, false);
  }
}
function drawRace(b) {
  const cv = $("#rp-map"), g = cv.getContext("2d"), W = cv.width, H = cv.height;
  g.fillStyle = "#0b0605"; g.fillRect(0, 0, W, H);
  if (!b || !b.bounds) {
    g.fillStyle = "#6b6e68"; g.font = "16px sans-serif"; g.textAlign = "center";
    g.fillText("The track appears here when a race starts", W / 2, H / 2);
    return;
  }
  if (b.map) drawRace.map = b.map;
  const [x0, y0, x1, y1] = b.bounds;
  const span = Math.max(x1 - x0, y1 - y0) * 1.06, ox = (x0 + x1) / 2 - span / 2, oy = (y0 + y1) / 2 - span / 2;
  const sx = x => (x - ox) / span * W, sy = y => (y - oy) / span * H;
  g.fillStyle = "#4a3a32";
  const r = Math.max(1.2, Math.min(4, 6000 / span));
  (drawRace.map || []).forEach(([x, y]) => { g.beginPath(); g.arc(sx(x), sy(y), r, 0, 7); g.fill(); });
  g.font = "bold 13px sans-serif"; g.textAlign = "left";
  (b.pods || []).filter(p => p.x != null).forEach(p => {
    const c = RP_COLOURS[(p.node - 1) % RP_COLOURS.length], px = sx(p.x), py = sy(p.y), h = (p.heading || 0) * Math.PI / 180;
    g.strokeStyle = c; g.fillStyle = c; g.lineWidth = 3;
    g.beginPath(); g.arc(px, py, 6, 0, 7); g.fill();
    g.beginPath(); g.moveTo(px, py); g.lineTo(px + 16 * Math.sin(h), py - 16 * Math.cos(h)); g.stroke();
    if (p.human) { g.lineWidth = 2; g.beginPath(); g.arc(px, py, 11, 0, 7); g.stroke(); }
    g.fillText(p.name, px + 11, py - 9);
  });
  g.fillStyle = "#6b6e68"; g.font = "12px sans-serif";
  g.fillText(`${Math.round(span)} m across`, 10, H - 10);
}
async function pollRace() {
  if (!$("#page-rp").classList.contains("on")) return;
  const r = await api("/api/rp");
  if (!r.available) return;
  R.running = r.running; R.battle = r.battle; R.log = r.log;
  renderRace();
}
setInterval(() => { if (R && R.running) pollRace(); }, 700);
setInterval(() => { if (R && !R.running) pollRace(); }, 4000);

window.addEventListener("hashchange", () => { if (location.hash.slice(1) === "rp") loadRp(); });
if (location.hash.slice(1) === "rp") loadRp();

// ------------------------------------------------------------ USB controllers
// Red Planet's own bindings ([joy] in redplanet.ini), learned as on 3.0's
// Controls page: move an axis or press a button while Learn waits.
const RP_JOY = [
  ["throttle", "Throttle lever", "axis"], ["stick_x", "Steering (stick left and right)", "axis"],
  ["stick_y", "Nose up and down (stick forward and back)", "axis"],
  ["fire1", "Trigger 1 (BOOST)"], ["fire2", "Trigger 2"], ["fire3", "Trigger 3"],
  ["fire_all", "All three triggers"], ["reverse", "Reverse"],
  ["view1", "View 1"], ["view2", "View 2"], ["view3", "View 3"],
  ["view_up", "Tilt the view up"], ["view_down", "Tilt the view down"], ["centre", "Centre the view"],
  ["zoom_in", "Zoom in"], ["zoom_out", "Zoom out"],
];
let RJ = [], rpLearn = null;
function rpJoyNow(ref) {
  if (!ref || ref === "none") return "";
  const neg = ref.startsWith("-"), r = neg ? ref.slice(1) : ref, dot = r.lastIndexOf(".");
  const dev = r.slice(0, dot).toLowerCase(), what = r.slice(dot + 1);
  const d = RJ.find(d => d.ids.toLowerCase() === dev || d.name.toLowerCase().includes(dev) || ("#" + d.n) === dev);
  if (!d) return `<span class="hint">not plugged in</span>`;
  if (/^[XYZRUV]$/i.test(what)) {
    const v = d.axes[what.toUpperCase()];
    if (v == null) return `<span class="hint">no such axis</span>`;
    return `<div class="bar mini"><i style="width:${(neg ? 1000 - v : v) / 10}%"></i></div>`;
  }
  const m = /^B(\d+)$/i.exec(what);
  if (m) return d.buttons.includes(+m[1]) ? `<span class="pill ok">held</span>` : "";
  const hat = { hatup: [31500, 4500], hatdown: [13500, 22500], hatleft: [22500, 31500], hatright: [4500, 13500] }[what.toLowerCase()];
  if (hat && d.hat != null) {
    const [a, b] = hat, h = d.hat, on = a > b ? (h >= a || h <= b) : (h >= a && h <= b);
    return on ? `<span class="pill ok">held</span>` : "";
  }
  return "";
}
function renderRpJoy() {
  if (!RS) return;
  $("#rpj-on").checked = RS["joy.enabled"] !== "0";
  $("#rpj-dead").value = RS["joy.deadzone"] || "4";
  $("#rpj-inv").checked = RS["joy.stick_y_invert"] === "1";
  $("#rpj-table tbody").innerHTML = RP_JOY.map(([k, label, kind]) => {
    const v = RS["joy." + k] || "", learning = rpLearn && rpLearn.key === k, shown = v && v !== "none";
    return `<tr><td>${esc(label)}</td><td class="mono">${shown ? esc(v) : `<span class="hint">-</span>`}</td><td data-rpnow="${k}">${rpJoyNow(v)}</td>
      <td><button class="btn ghost" data-rplearn="${k}">${learning ? (kind === "axis" ? "Move it..." : "Press it...") : "Learn"}</button>
      <button class="btn ghost" data-rpclear="${k}" ${shown ? "" : "disabled"}>Clear</button></td></tr>`;
  }).join("");
  $$("button[data-rplearn]").forEach(el => el.addEventListener("click", () => {
    const k = el.dataset.rplearn, kind = (RP_JOY.find(j => j[0] === k) || [])[2];
    rpLearn = { key: k, axis: kind === "axis", base: JSON.parse(JSON.stringify(RJ)), until: Date.now() + 8000 };
    renderRpJoy();
  }));
  $$("button[data-rpclear]").forEach(el => el.addEventListener("click", () => { setRp({ ["joy." + el.dataset.rpclear]: "none" }); renderRpJoy(); }));
  $("#rpj-devs").innerHTML = RJ.length ? "Plugged in: " + RJ.map(d => `<b>${esc(d.name)}</b> (${d.ids})`).join("; ") : "No USB controllers plugged in.";
}
function rpLearnStep() {
  if (!rpLearn) return;
  if (Date.now() > rpLearn.until) { rpLearn = null; status("Nothing moved: not learned.", true); renderRpJoy(); return; }
  const name = d => d.name.startsWith("controller ") ? d.ids : d.name;
  for (const d of RJ) {
    const was = rpLearn.base.find(b => b.n === d.n);
    if (!was) continue;
    if (rpLearn.axis) {
      for (const [a, v] of Object.entries(d.axes)) {
        if (Math.abs(v - (was.axes[a] ?? v)) > 350) {
          const ref = (v < was.axes[a] && rpLearn.key === "throttle" ? "-" : "") + `${name(d)}.${a}`;
          setRp({ ["joy." + rpLearn.key]: ref }); rpLearn = null; renderRpJoy(); return;
        }
      }
    } else {
      const b = d.buttons.find(b => !was.buttons.includes(b));
      if (b) { setRp({ ["joy." + rpLearn.key]: `${name(d)}.B${b}` }); rpLearn = null; renderRpJoy(); return; }
      if (d.hat != null && was.hat == null) {
        const h = d.hat, dir = h >= 31500 || h <= 4500 ? "HatUp" : h <= 13500 ? "HatRight" : h <= 22500 ? "HatDown" : "HatLeft";
        setRp({ ["joy." + rpLearn.key]: `${name(d)}.${dir}` }); rpLearn = null; renderRpJoy(); return;
      }
    }
  }
}
$("#rpj-on").addEventListener("change", e => setRp({ "joy.enabled": e.target.checked ? "1" : "0" }));
$("#rpj-dead").addEventListener("change", e => setRp({ "joy.deadzone": e.target.value }));
$("#rpj-inv").addEventListener("change", e => setRp({ "joy.stick_y_invert": e.target.checked ? "1" : "0" }));
setInterval(async () => {
  if (!$("#page-rp").classList.contains("on") || !R) return;
  const r = await api("/api/joy");
  const n = RJ.length;
  RJ = r.joysticks || [];
  rpLearnStep();
  if (rpLearn || n !== RJ.length || !$("#rpj-table tbody").children.length) return renderRpJoy();
  $$("[data-rpnow]").forEach(el => { el.innerHTML = rpJoyNow(RS["joy." + el.dataset.rpnow] || ""); });
}, 150);
