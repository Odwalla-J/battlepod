// Firestorm launcher: Red Planet 4 - VWE's 2012 Tesla pod release, the game
// itself (rp4\game) with battlepod's rp4 shim answering the pod's board.
// Through /api/rp4 (launcher/rp4.py): the race's choices (rp4launch.ini),
// the controls (rp4shim.ini), and the game's run.
"use strict";

let R4 = null;           // /api/rp4, as last read
let R4S = {};            // the settings, as edited
let R4J = [], r4Learn = null;

const r4Opts = (list, cur) => list.map(([v, t]) => `<option value="${esc(v)}" ${String(v) === String(cur) ? "selected" : ""}>${esc(t)}</option>`).join("");
const r4Title = v => v === "bttlbrg" ? "Battle Barge" : v === "roadblk" ? "Roadblock" : v === "tarntula" ? "Tarantula" : v.charAt(0).toUpperCase() + v.slice(1);

async function loadRp4() {
  R4 = await api("/api/rp4");
  if (!R4.available) {
    $("#rp4-error").hidden = false;
    $("#rp4-error").textContent = "Red Planet 4 is not here: it needs the rp4\\game folder beside the launcher's folder (rpl4opt.exe, dinput8.dll, the release's files).";
    return;
  }
  R4S = Object.assign({}, R4.settings);
  renderRp4();
}

function renderRp4() {
  const s = R4S;
  $("#rp4-error").hidden = R4.shim;
  $("#rp4-error").textContent = R4.shim ? "" : "The rp4 shim (dinput8.dll) is missing from the game's folder: the racer would have no controls.";
  if (document.activeElement !== $("#rp4-pilot")) $("#rp4-pilot").value = s["race.pilot"] || "";
  $("#rp4-vehicle").innerHTML = r4Opts(R4.vehicles.map(v => [v, r4Title(v)]), s["race.vehicle"]);
  $("#rp4-color").innerHTML = r4Opts(R4.colours.map(c => [c, c]), s["race.color"]);
  $("#rp4-badge").innerHTML = r4Opts(R4.badges.map(c => [c, c]), s["race.badge"]);
  $("#rp4-map").innerHTML = r4Opts(R4.maps.map(m => [m.id, m.name]), s["race.map"]);
  $("#rp4-time").value = s["race.time"] || "day";
  $("#rp4-minutes").value = s["race.minutes"] || "0";
  $("#rp4-windowed").checked = s["race.windowed"] !== "0";
  $("#rp4-screens").checked = s["race.screens"] !== "0";
  $("#rp4-windowed").disabled = $("#rp4-screens").checked;
  if (document.activeElement !== $("#rp4-pods")) $("#rp4-pods").value = s["race.pods"] || "";
  $("#rp4-pod").checked = !!R4.pod;
  $("#rp4-netlog").textContent = (R4.net_log || []).join("\n");
  $("#rp4-start").textContent = R4.running ? "Race again" : "Race";
  $("#rp4-stop").disabled = !R4.running;
  $("#rp4-state").textContent = R4.running ? "The game is running." : "";
  $("#rp4-log").textContent = [...(R4.log || []), "", "-- the shim (the pod's board) --", ...(R4.shim_log || [])].join("\n");
  renderRp4Joy();
}

async function setRp4(changes) {
  Object.assign(R4S, changes);
  const r = await api("/api/rp4/save", changes);
  if (r && r.error) status(r.error, true);
}

for (const [id, key, ev] of [["rp4-vehicle", "race.vehicle", "change"], ["rp4-color", "race.color", "change"],
  ["rp4-badge", "race.badge", "change"], ["rp4-map", "race.map", "change"], ["rp4-time", "race.time", "change"],
  ["rp4-minutes", "race.minutes", "change"], ["rp4-pilot", "race.pilot", "change"]]) {
  $("#" + id).addEventListener(ev, e => setRp4({ [key]: e.target.value }));
}
$("#rp4-windowed").addEventListener("change", e => setRp4({ "race.windowed": e.target.checked ? "1" : "0" }));
$("#rp4-screens").addEventListener("change", e => { setRp4({ "race.screens": e.target.checked ? "1" : "0" }); $("#rp4-windowed").disabled = e.target.checked; });
$("#rp4-pods").addEventListener("change", e => setRp4({ "race.pods": e.target.value }));
$("#rp4-pod").addEventListener("change", async e => {
  const r = await api("/api/rp4/pod", { on: e.target.checked ? "1" : "0" });
  status(r.error || r.message, !!r.error);
});
$("#rp4-net").addEventListener("click", async () => {
  const r = await api("/api/rp4/net", { "race.pods": $("#rp4-pods").value });
  status(r.error || r.message, !!r.error);
});
$("#rp4-netstop").addEventListener("click", async () => {
  const r = await api("/api/rp4/netstop", {});
  status(r.error || r.message, !!r.error);
});
$("#rp4-start").addEventListener("click", async () => {
  const r = await api("/api/rp4/start", {});
  status(r.error || r.message, !!r.error);
  setTimeout(pollRp4, 1500);
});
$("#rp4-stop").addEventListener("click", async () => {
  const r = await api("/api/rp4/stop", {});
  status(r.error || r.message, !!r.error);
  pollRp4();
});

async function pollRp4() {
  if (!$("#page-rp4").classList.contains("on")) return;
  const r = await api("/api/rp4");
  if (!r.available) return;
  R4.running = r.running; R4.log = r.log; R4.shim_log = r.shim_log; R4.shim = r.shim;
  R4.pod = r.pod; R4.net_log = r.net_log;
  $("#rp4-pod").checked = !!r.pod;
  $("#rp4-netlog").textContent = (r.net_log || []).join("\n");
  $("#rp4-start").textContent = R4.running ? "Race again" : "Race";
  $("#rp4-stop").disabled = !R4.running;
  $("#rp4-state").textContent = R4.running ? "The game is running." : "";
  $("#rp4-log").textContent = [...(R4.log || []), "", "-- the shim (the pod's board) --", ...(R4.shim_log || [])].join("\n");
}
setInterval(() => { if (R4) pollRp4(); }, 3000);
window.addEventListener("hashchange", () => { if (location.hash.slice(1) === "rp4") loadRp4(); });
if (location.hash.slice(1) === "rp4") loadRp4();

// ------------------------------------------------------------ USB controllers
// The shim's [joy] bindings, learned as on Red Planet's page: Learn, then move
// the axis or press the button.
function r4JoyNow(ref) {
  if (!ref || ref === "none") return "";
  const neg = ref.startsWith("-"), r = neg ? ref.slice(1) : ref, dot = r.lastIndexOf(".");
  const dev = r.slice(0, dot).toLowerCase(), what = r.slice(dot + 1);
  const d = R4J.find(d => d.ids.toLowerCase() === dev || d.name.toLowerCase().includes(dev) || ("#" + d.n) === dev);
  if (!d) return `<span class="hint">not plugged in</span>`;
  if (/^[XYZRUV]$/i.test(what)) {
    const v = d.axes[what.toUpperCase()];
    if (v == null) return `<span class="hint">no such axis</span>`;
    return `<div class="bar mini"><i style="width:${(neg ? 1000 - v : v) / 10}%"></i></div>`;
  }
  const m = /^B(\d+)$/i.exec(what);
  if (m) return d.buttons.includes(+m[1]) ? `<span class="pill ok">held</span>` : "";
  return "";
}
function renderRp4Joy() {
  if (!R4 || !R4.bindings) return;
  $("#rp4j-dead").value = R4S["joy.deadzone"] || "4";
  $("#rp4j-table tbody").innerHTML = R4.bindings.map(({ key, label, kind }) => {
    const v = R4S["joy." + key] || "", learning = r4Learn && r4Learn.key === key, shown = v && v !== "none";
    const inv = kind === "axis" ? `<label class="check"><input type="checkbox" data-r4inv="${key}" ${R4S["invert." + key] === "1" ? "checked" : ""}> reverse</label>` : "";
    return `<tr><td>${esc(label)}</td><td class="mono">${shown ? esc(v) : `<span class="hint">-</span>`}</td><td data-r4now="${key}">${r4JoyNow(v)}</td>
      <td><button class="btn ghost" data-r4learn="${key}">${learning ? (kind === "axis" ? "Move it..." : "Press it...") : "Learn"}</button>
      <button class="btn ghost" data-r4clear="${key}" ${shown ? "" : "disabled"}>Clear</button> ${inv}</td></tr>`;
  }).join("");
  $$("button[data-r4learn]").forEach(el => el.addEventListener("click", () => {
    const k = el.dataset.r4learn, b = R4.bindings.find(b => b.key === k);
    r4Learn = { key: k, axis: b && b.kind === "axis", base: JSON.parse(JSON.stringify(R4J)), until: Date.now() + 8000 };
    renderRp4Joy();
  }));
  $$("button[data-r4clear]").forEach(el => el.addEventListener("click", () => { setRp4({ ["joy." + el.dataset.r4clear]: "none" }); renderRp4Joy(); }));
  $$("input[data-r4inv]").forEach(el => el.addEventListener("change", () => setRp4({ ["invert." + el.dataset.r4inv]: el.checked ? "1" : "0" })));
  $("#rp4j-devs").innerHTML = R4J.length ? "Plugged in: " + R4J.map(d => `<b>${esc(d.name)}</b> (${d.ids})`).join("; ") : "No USB controllers plugged in.";
}
function r4LearnStep() {
  if (!r4Learn) return;
  if (Date.now() > r4Learn.until) { r4Learn = null; status("Nothing moved: not learned.", true); renderRp4Joy(); return; }
  const name = d => d.name.startsWith("controller ") ? d.ids : d.name;
  for (const d of R4J) {
    const was = r4Learn.base.find(b => b.n === d.n);
    if (!was) continue;
    if (r4Learn.axis) {
      for (const [a, v] of Object.entries(d.axes)) {
        if (Math.abs(v - (was.axes[a] ?? v)) > 350) {
          setRp4({ ["joy." + r4Learn.key]: `${name(d)}.${a}` }); r4Learn = null; renderRp4Joy(); return;
        }
      }
    } else {
      const b = d.buttons.find(b => !was.buttons.includes(b));
      if (b) { setRp4({ ["joy." + r4Learn.key]: `${name(d)}.B${b}` }); r4Learn = null; renderRp4Joy(); return; }
    }
  }
}
$("#rp4j-dead").addEventListener("change", e => setRp4({ "joy.deadzone": e.target.value }));
setInterval(async () => {
  if (!$("#page-rp4").classList.contains("on") || !R4) return;
  const r = await api("/api/joy");
  const n = R4J.length;
  R4J = r.joysticks || [];
  r4LearnStep();
  if (r4Learn || n !== R4J.length || !$("#rp4j-table tbody").children.length) return renderRp4Joy();
  $$("[data-r4now]").forEach(el => { el.innerHTML = r4JoyNow(R4S["joy." + el.dataset.r4now] || ""); });
}, 150);
