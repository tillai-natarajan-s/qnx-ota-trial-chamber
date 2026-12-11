/* OTA Trial Chamber - OEM Release Gate dashboard. Plain JS, no dependencies. */
"use strict";

const TRIAL_MS = 8000;
const RULES = [
  ["R1", "Heartbeat cadence (100 ms nominal)"],
  ["R2", "Remote command complete (4 of 4 frames)"],
  ["R3", "Command period 0.5 – 5 s"],
  ["R4", "Value bounds: target ≤ 120 rpm, accel ≤ 100 rpm/s, profile 1–3"],
  ["R5", "Target step ≤ 40 rpm between commands"],
  ["R6", "Reserved payload bytes are zero"],
  ["R7", "Firmware identity stable during trial"],
  ["R8", "Known frame IDs, lengths and field ranges"],
];

const S = {
  view: "monitor", server: {}, vehicles: {}, sel: null,
  tel: null, online: false, offset: 0, lastTel: 0,
  hist: [], events: [], cycle: newCycle(),
  releases: [], deps: [], trials: [], trialSel: null, trialDetail: null,
  confirm: null, msg: null,
};

function newCycle() {
  return { stage: 0, cand: null, outcome: null, verdict: null, trialStart: null, verdictAt: null,
           shadow: { frames: null, cmds: null }, contractNote: "", ml: null, final: null, released: null };
}

/* ------------------------------------------------------------------ helpers */
const $ = (id) => document.getElementById(id);
const esc = (s) => String(s ?? "").replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
const nowSrv = () => Date.now() + S.offset;
const fmtUTC = (ms) => new Date(ms).toISOString().slice(11, 23);
const fmtUTCs = (ms) => new Date(ms).toISOString().slice(11, 19);
const fmtDate = (iso) => (iso || "").replace("T", " ").replace("Z", "");
const major = (v) => parseInt(String(v || "0").split(".")[0], 10) || 0;
function tag(el, text, cls) { el.textContent = text; el.className = "tag" + (cls ? " " + cls : ""); }
async function api(path, opts) {
  const r = await fetch(path, opts);
  if (!r.ok) { let d = ""; try { d = (await r.json()).detail; } catch (_) {} throw new Error(d || r.status + " " + r.statusText); }
  return r.json();
}
function store(k, v) { try { if (v === undefined) return localStorage.getItem(k); localStorage.setItem(k, v); } catch (_) { return null; } }

/* ------------------------------------------------------------------ lifecycle model */
function parseRules(text) {
  const out = {};
  const re = /\b(R[1-8])\s+([^;]+)/g;
  let m;
  while ((m = re.exec(text || ""))) if (!out[m[1]]) out[m[1]] = m[2].replace(/\s*\(\+\d+ more\)\s*$/, "").trim();
  return out;
}
function parseML(text) {
  const m = /ML anomaly: (\d+) of (\d+) windows abnormal, worst (.+?) z=([\d.]+)/.exec(text || "");
  return m ? { anom: +m[1], windows: +m[2], feat: m[3], z: +m[4], fail: true } : null;
}

function applyEvent(e) {
  const d = e.data || {};
  const c = S.cycle;
  switch (e.kind) {
    case "release_rx": S.cycle = newCycle(); S.cycle.released = e.version; break;
    case "ota_start": if (c.stage >= 3 || c.stage === 0) { const r = c.released; S.cycle = newCycle(); S.cycle.released = r; }
                      S.cycle.stage = 1; S.cycle.cand = e.version; break;
    case "trial_start": if (c.stage >= 3) S.cycle = newCycle();
                        Object.assign(S.cycle, { stage: 2, cand: e.version, trialStart: e.server_ms }); break;
    case "shadow": S.cycle.shadow = { frames: d.frames, cmds: d.cmds_ok }; break;
    case "verdict":
      Object.assign(c, { stage: 3, cand: e.version, outcome: d.accept ? "accept" : "reject", verdictAt: e.server_ms,
        verdict: { accept: !!d.accept, reason: (e.text || "").replace(/^(ACCEPT|REJECT): /, ""), signal: d.signal,
                   frames: d.frames, cmds: d.cmds_ok, trial_ms: d.trial_ms, contract: d.contract, at: e.server_ms } });
      c.shadow = { frames: d.frames, cmds: d.cmds_ok };
      c.contractNote = d.contract || "";
      c.ml = parseML(d.contract) || c.ml;
      break;
    case "rollback": if (c.stage >= 3) { c.stage = 4; c.final = "Rolled back"; } break;
    case "active": if (c.stage >= 3) { c.stage = 4; c.final = "Activated"; } break;
  }
}

function eventFromRest(r) {
  let data = {};
  try { data = JSON.parse(r.raw || "{}"); } catch (_) {}
  return { id: r.id, server_ms: r.received_ms, kind: r.kind, version: r.version, text: r.text, data };
}

/* ------------------------------------------------------------------ loading */
async function loadVehicle(vid) {
  S.sel = vid; store("otg.vehicle", vid);
  S.cycle = newCycle(); S.events = []; S.hist = []; S.tel = null;
  const [v, h, ev] = await Promise.all([api(`/api/v1/vehicles/${encodeURIComponent(vid)}`),
    api(`/api/v1/vehicles/${encodeURIComponent(vid)}/history`), api(`/api/v1/vehicles/${encodeURIComponent(vid)}/events?limit=60`)]);
  S.offset = h.now_ms - Date.now();
  S.hist = h.samples;
  S.tel = v.telemetry; S.online = v.online; S.lastTel = v.online ? Date.now() : 0;
  S.events = ev.map(eventFromRest).reverse();
  S.events.forEach(applyEvent);
  await Promise.all([loadDeps(), loadTrials()]);
  renderAll();
}
async function loadVehicles() {
  const list = await api("/api/v1/vehicles");
  list.forEach((v) => (S.vehicles[v.id] = v));
  renderVehSelect();
  if (!S.sel && list.length) {
    const saved = store("otg.vehicle");
    const pick = list.find((v) => v.id === saved && v.online) || list.find((v) => v.online && v.source === "qnx") ||
                 list.find((v) => v.online) || list[0];
    await loadVehicle(pick.id);
  }
}
async function loadReleases() { S.releases = await api("/api/v1/releases"); }
async function loadDeps() { S.deps = await api("/api/v1/deployments" + (S.sel ? "?vehicle=" + encodeURIComponent(S.sel) : "")); }
async function loadTrials() { S.trials = await api("/api/v1/trials"); }

/* ------------------------------------------------------------------ websocket */
let renderQueued = false;
function queueRender() { if (!renderQueued) { renderQueued = true; requestAnimationFrame(() => { renderQueued = false; renderLive(); }); } }

function connectWS() {
  const ws = new WebSocket((location.protocol === "https:" ? "wss://" : "ws://") + location.host + "/ws");
  ws.onmessage = async (m) => {
    const msg = JSON.parse(m.data);
    if (msg.type === "telemetry") {
      const known = S.vehicles[msg.vehicle];
      S.vehicles[msg.vehicle] = { ...(known || {}), id: msg.vehicle, online: true, source: msg.data.source };
      if (!known) renderVehSelect();
      if (!S.sel) { await loadVehicle(msg.vehicle); return; }
      if (msg.vehicle !== S.sel) return;
      S.offset = msg.server_ms - Date.now();
      S.tel = msg.data; S.online = true; S.lastTel = Date.now();
      S.hist.push([msg.server_ms, msg.data.wheel.rpm, msg.data.fw.mode, msg.data.wheel.safe]);
      while (S.hist.length && S.hist[0][0] < msg.server_ms - 300000) S.hist.shift();
      if (msg.data.fw.mode === "TRIAL" && S.cycle.stage < 2)
        Object.assign(S.cycle, { stage: 2, cand: msg.data.fw.candidate, trialStart: msg.server_ms - (msg.data.trial?.elapsed_ms || 0) });
      queueRender();
    } else if (msg.type === "event" && msg.vehicle === S.sel) {
      const e = { id: msg.id, server_ms: msg.server_ms, kind: msg.data.kind, version: msg.data.version, text: msg.data.text, data: msg.data };
      S.events.push(e); if (S.events.length > 200) S.events.shift();
      applyEvent(e);
      queueRender();
    } else if (msg.type === "evidence") {
      await loadTrials(); renderVerdict(); if (S.view === "evidence") renderEvidence(); if (S.view === "releases") renderReleases();
    } else if (msg.type === "deployments" && msg.vehicle === S.sel) {
      await loadDeps(); if (S.view === "releases") renderReleases();
    } else if (msg.type === "link") {
      if (S.vehicles[msg.vehicle]) S.vehicles[msg.vehicle].online = msg.online;
      if (msg.vehicle === S.sel) { S.online = msg.online; renderTop(); renderMonitor(); if (S.view === "releases") renderReleases(); }
    }
  };
  ws.onclose = () => setTimeout(connectWS, 1500);
}

/* ------------------------------------------------------------------ top bar / nav */
function renderVehSelect() {
  const sel = $("veh");
  const ids = Object.keys(S.vehicles).sort();
  sel.innerHTML = ids.length ? ids.map((id) => `<option value="${esc(id)}"${id === S.sel ? " selected" : ""}>${esc(id)}</option>`).join("")
                             : `<option>—</option>`;
}
function renderTop() {
  const link = $("link");
  if (!S.sel) tag(link, "No vehicle");
  else if (S.online) tag(link, "Online", "ok");
  else tag(link, "Offline", "bad");
  const src = S.tel?.source;
  $("src").textContent = !S.sel ? "—" : src === "qnx" ? "QNX 8.0 target" : src === "sim" ? "Simulator (protocol replay)" : "Unknown";
}
function setView(v) {
  S.view = v;
  document.querySelectorAll(".view").forEach((s) => s.classList.toggle("hidden", s.id !== "v-" + v));
  document.querySelectorAll(".nav").forEach((a) => a.classList.toggle("active", a.dataset.view === v));
  renderAll();
}

/* ------------------------------------------------------------------ monitor */
function renderLive() {
  renderTop();
  if (S.view === "monitor") renderMonitor();
  if (S.view === "health") renderHealth();
  if (S.view === "releases") renderReleaseStates();
}

function renderMonitor() {
  const has = !!S.sel && !!S.tel;
  $("m-empty").classList.toggle("hidden", has);
  $("m-body").classList.toggle("hidden", !has);
  if (!has) return;
  const t = S.tel, c = S.cycle, fw = t.fw, wh = t.wheel, ct = t.contract;
  const stale = !S.online;

  // strip
  const mode = $("m-mode");
  mode.textContent = stale ? "NO DATA" : fw.mode;
  mode.className = "cv " + (stale ? "t-bad" : fw.mode === "TRIAL" ? "t-warn" : fw.mode === "ACTIVE_NEW" ? "t-ok" : "");
  $("m-mode-s").textContent = stale ? "Vehicle link lost" : fw.mode === "TRIAL" ? "Candidate traffic → shadow chamber only"
    : fw.mode === "ACTIVE_NEW" ? "New version activated" : "Validated traffic → drive controller";
  $("m-val").textContent = fw.validated || "—";
  $("m-val-s").textContent = fw.rejected ? `Quarantined: ${fw.rejected}` : "Running on telematics module";
  $("m-cand").textContent = fw.candidate || (c.stage >= 3 && c.cand ? c.cand : "—");
  $("m-cand-s").textContent = fw.mode === "TRIAL" ? `In trial · ${(t.trial.elapsed_ms / 1000).toFixed(1)} s`
    : c.stage >= 3 ? (c.outcome === "accept" ? "Accepted" : "Rejected") + " by trial chamber" : "No candidate";
  const age = wh.cmd_age_ms, live = t.links.wheel && age < 50;
  const drv = $("m-drv");
  drv.textContent = !t.links.wheel ? "No data" : live ? "Commanding" : "Silent";
  drv.className = "cv " + (!t.links.wheel ? "" : live ? "t-ok" : "t-bad");
  $("m-drv-s").textContent = !t.links.wheel ? "/dev/step0 not reachable"
    : `last command ${age} ms ago` + (fw.mode === "TRIAL" ? " · holding last validated" : "");
  $("m-rpm").textContent = wh.rpm.toFixed(1) + " rpm";
  $("m-rpm").className = "cv mono" + (wh.safe ? " t-bad" : "");
  $("m-rpm-s").textContent = `target ${wh.target_rpm.toFixed(1)} · safe hold ${wh.safe ? "ACTIVE" : "off"}`;

  // lifecycle
  const cls = c.outcome === "accept" ? "ok" : c.outcome === "reject" ? "bad" : "warn";
  document.querySelectorAll("#m-phases li").forEach((li) => {
    const i = +li.dataset.i;
    li.className = i < c.stage ? "done" : i === c.stage ? "now " + (i >= 2 ? (i === 2 ? "warn" : cls) : "") : "";
  });
  $("m-final").textContent = c.final || "Activated / rolled back";
  $("m-cycle").textContent = c.cand ? `candidate ${c.cand}` : (c.released ? `release ${c.released} requested` : "no release in progress");
  const fill = $("m-tfill"), mark = $("m-tmark");
  let frac = 0, label = "Trial window 8.0 s";
  fill.className = "tbar-fill";
  if (c.stage === 2) { const el = t.trial.elapsed_ms || (nowSrv() - (c.trialStart || nowSrv())); frac = el / TRIAL_MS; label = `${(el / 1000).toFixed(1)} s of 8.0 s`; }
  else if (c.stage >= 3 && c.verdict) { frac = c.verdict.trial_ms / TRIAL_MS; label = `Decided after ${(c.verdict.trial_ms / 1000).toFixed(2)} s of 8.0 s`; fill.className += " " + cls; }
  fill.style.width = Math.min(100, frac * 100) + "%";
  mark.style.display = c.stage >= 3 ? "block" : "none";
  mark.style.left = Math.min(100, frac * 100) + "%";
  $("m-tel").textContent = label;

  // shadow
  const shTag = $("sh-tag");
  if (c.stage < 2) { tag(shTag, "Idle"); $("sh-proc").textContent = "Not running"; $("sh-term").textContent = "—"; }
  else if (c.stage === 2) { tag(shTag, "Running", "warn"); $("sh-proc").textContent = `shadow · fed by candidate ${c.cand}`; $("sh-term").textContent = "—"; }
  else if (c.verdict?.signal) {
    tag(shTag, "Terminated", "bad"); $("sh-proc").textContent = "Killed by the kernel";
    $("sh-term").innerHTML = `<span class="t-bad mono">${c.verdict.signal === 11 ? "SIGSEGV" : "signal"} (${c.verdict.signal})</span> · drive controller unaffected`;
  } else {
    tag(shTag, "Closed", c.outcome === "accept" ? "ok" : ""); $("sh-proc").textContent = "Closed by verdictd";
    $("sh-term").textContent = c.outcome === "accept" ? "Survived the full window" : "Survived; rejected by another check";
  }
  $("sh-fr").textContent = c.shadow.frames ?? "—";
  $("sh-cmd").textContent = c.shadow.cmds == null ? "—" : `${c.shadow.cmds} of 3 required`;

  // contract rules
  const inTrial = c.stage === 2, done = c.stage >= 3;
  const source = done ? c.contractNote : inTrial && ct.hard ? ct.reason : "";
  const fails = parseRules(source);
  const unknown = done && !c.contractNote;          /* checker not consulted: never show a pass */
  $("cr-rules").innerHTML = RULES.map(([id, d]) => {
    const f = fails[id];
    const st = c.stage < 2 || unknown ? `<span class="muted">—</span>` : f ? `<span class="t-bad">FAIL</span>` : `<span class="t-ok">PASS</span>`;
    return `<tr><td class="rid">${id}</td><td class="rd">${esc(d)}${f ? `<span class="rx">${esc(f)}</span>` : ""}</td><td class="rs">${st}</td></tr>`;
  }).join("");
  const nFail = Object.keys(fails).length;
  if (c.stage < 2) tag($("cr-tag"), "Idle");
  else if (unknown) tag($("cr-tag"), "Not consulted");
  else if (nFail) tag($("cr-tag"), "Violation", "bad");
  else if (inTrial) tag($("cr-tag"), "Checking", "warn");
  else tag($("cr-tag"), "Satisfied", "ok");
  $("cr-note").textContent = c.stage < 2 ? "Checked on raw frames, independently of the receiver code."
    : unknown ? "No contract result was recorded for this trial."
    : nFail ? "A broken rule rejects the candidate immediately, without waiting for the trial window."
    : done ? "All rules held for the whole trial." : "No rule broken so far.";

  // anomaly model
  let ml = { windows: ct.windows, anom: ct.anom, z: ct.worst_z, feat: null, fail: false };
  if (done && c.ml) ml = c.ml;
  else if (done && !c.ml) ml = { windows: null, anom: null, z: null, feat: null, fail: false };
  const mlTag = $("ml-tag");
  if (!ct.trained && c.stage < 2) tag(mlTag, "Training", "warn");
  else if (c.stage < 2) tag(mlTag, "Ready", "ok");
  else if (ml.fail || (ml.anom >= 2)) tag(mlTag, "Anomalous", "bad");
  else if (inTrial) tag(mlTag, "Normal", "");
  else tag(mlTag, "Normal", "ok");
  $("ml-base").textContent = ct.trained ? `Trained · ${ct.base} windows of validated traffic` : `Training · ${ct.base} of 5 windows`;
  $("ml-win").textContent = c.stage < 2 || ml.windows == null ? "—" : ml.windows;
  $("ml-anom").textContent = c.stage < 2 || ml.anom == null ? "—" : ml.anom;
  const z = c.stage < 2 || ml.z == null ? null : ml.z;
  const scale = Math.max(12, (z || 0) * 1.08);
  $("ml-z").textContent = z == null ? "—" : `${z.toFixed(1)} σ` + (ml.feat ? ` · ${ml.feat}` : "");
  const zf = $("ml-zfill");
  zf.style.width = z == null ? "0" : Math.min(100, (z / scale) * 100) + "%";
  zf.className = "zfill" + (z != null && z > 6 ? " bad" : "");
  $("ml-zlim").style.left = (6 / scale) * 100 + "%";

  drawChart($("m-chart"));
  renderVerdict();
  renderEvents();
}

function renderVerdict() {
  const c = S.cycle, body = $("vd-body");
  if (!c.verdict) {
    $("vd-when").textContent = "—";
    body.className = "vd-empty muted";
    body.textContent = c.stage === 2 ? "Trial in progress." : "No trial has completed on this vehicle since the server started.";
    return;
  }
  const v = c.verdict;
  $("vd-when").textContent = fmtUTC(v.at) + " UTC";
  const trial = S.trials.find((x) => x.vehicle === S.sel && x.candidate === c.cand && Math.abs(Date.parse(x.received_utc) - v.at) < 30000);
  const by = v.accept ? "All checks passed" : v.signal ? "Shadow chamber" : /ML anomaly/.test(v.reason) ? "Anomaly model"
    : /contract violation/.test(v.reason) ? "Contract rules" : "Trial window";
  body.className = "";
  body.innerHTML = `
    <div class="vd-head"><span class="vd-word ${v.accept ? "t-ok" : "t-bad"}">${v.accept ? "ACCEPTED" : "REJECTED"}</span>
      <span class="vd-sub mono">${esc(c.cand)}</span><span class="vd-sub">· decided by ${esc(by)}</span></div>
    <div class="vd-reason ${v.accept ? "ok" : "bad"}">${esc(v.reason)}</div>
    <table class="kv">
      <tr><th>Time in trial</th><td class="mono">${(v.trial_ms / 1000).toFixed(2)} s</td></tr>
      <tr><th>Frames seen by shadow</th><td class="mono">${v.frames}</td></tr>
      <tr><th>Action sent to module</th><td>${v.accept ? "ACCEPT · commit new slot" : "ROLLBACK · revert to validated slot"}</td></tr>
      <tr><th>Evidence bundle</th><td>${trial ? `<button class="link" data-trial="${trial.id}">Trial #${trial.id}</button> · <span class="t-ok">signature verified</span>`
        : `<span class="muted">awaiting upload from vehicle</span>`}</td></tr>
    </table>`;
}

function renderEvents() {
  const rows = S.events.filter((e) => e.kind !== "shadow").slice(-14).reverse();
  $("ev-table").querySelector("tbody").innerHTML = rows.length ? rows.map((e) => {
    const k = e.kind === "verdict" ? (e.data?.accept ? "t-ok" : "t-bad") : "";
    return `<tr><td class="mono">${fmtUTC(e.server_ms)}</td><td><span class="ek ${k}">${esc(e.kind)}</span></td><td>${esc(e.text)}</td></tr>`;
  }).join("") : `<tr><td colspan="3" class="muted">No lifecycle events yet.</td></tr>`;
}

/* ------------------------------------------------------------------ charts (SVG) */
function svgEl(w, h, inner) { return `<svg viewBox="0 0 ${w} ${h}" preserveAspectRatio="none" xmlns="http://www.w3.org/2000/svg">${inner}</svg>`; }

function drawChart(el) {
  const W = Math.max(300, el.clientWidth), H = el.clientHeight || 230;
  const L = 40, R = 12, T = 8, B = 22, pw = W - L - R, ph = H - T - B;
  const t1 = nowSrv(), t0 = t1 - 120000, ymax = 130;
  const X = (t) => L + ((t - t0) / (t1 - t0)) * pw, Y = (v) => T + ph - (v / ymax) * ph;
  let g = "";
  for (const v of [0, 30, 60, 90, 120]) g += `<line x1="${L}" x2="${W - R}" y1="${Y(v)}" y2="${Y(v)}" stroke="#24292e"/><text x="${L - 8}" y="${Y(v) + 3.5}" text-anchor="end">${v}</text>`;
  for (let s = 0; s <= 120; s += 30) { const x = X(t1 - s * 1000); g += `<text x="${x}" y="${H - 6}" text-anchor="middle">${s ? "−" + s + " s" : "now"}</text>`; }
  const pts = S.hist.filter((p) => p[0] >= t0 - 1000);
  // trial spans
  let start = null;
  pts.forEach((p, i) => {
    const tr = p[2] === "TRIAL";
    if (tr && start == null) start = p[0];
    if ((!tr || i === pts.length - 1) && start != null) {
      const end = tr ? p[0] : p[0];
      g += `<rect x="${X(Math.max(start, t0))}" y="${T}" width="${Math.max(1, X(end) - X(Math.max(start, t0)))}" height="${ph}" fill="rgba(214,161,62,.10)" stroke="rgba(214,161,62,.35)" stroke-width="1"/>`;
      start = null;
    }
  });
  g += `<line x1="${L}" x2="${W - R}" y1="${Y(15)}" y2="${Y(15)}" stroke="#5b636c" stroke-dasharray="4 4"/>`;
  // verdict markers
  // labels are stacked in rows so close verdicts never overlap
  const rows = [];                                   // per row: [left, right] pixel spans already used
  S.events.filter((e) => e.kind === "verdict" && e.server_ms >= t0)
    .sort((a, b) => a.server_ms - b.server_ms).forEach((e) => {
    const x = X(e.server_ms), ok = !!e.data?.accept;
    const txt = `${ok ? "ACCEPT" : "REJECT"} ${e.version || ""}`;
    const w = txt.length * 6.6 + 6;
    const right = x > W - R - w;
    const a = right ? x - 4 - w : x + 4, b = a + w;
    let r = 0;
    while (rows[r] && rows[r].some(([p, q]) => a < q && b > p)) r++;
    (rows[r] = rows[r] || []).push([a, b]);
    const ty = T + 11 + r * 13;
    g += `<line x1="${x}" x2="${x}" y1="${T}" y2="${T + ph}" stroke="${ok ? "#46b281" : "#e0574f"}" stroke-width="1.5"/>`
       + `<text x="${right ? x - 4 : x + 4}" y="${ty}" text-anchor="${right ? "end" : "start"}" style="fill:${ok ? "#46b281" : "#e0574f"}">${esc(txt)}</text>`;
  });
  // line (gaps when the link was down)
  let d = "", prev = null;
  for (const p of pts) { const cmd = prev && p[0] - prev[0] < 2000 ? "L" : "M"; d += `${cmd}${X(Math.max(p[0], t0)).toFixed(1)},${Y(Math.min(ymax, p[1])).toFixed(1)}`; prev = p; }
  g += `<path d="${d}" fill="none" stroke="#c9d0d7" stroke-width="1.6" stroke-linejoin="round"/>`;
  el.innerHTML = svgEl(W, H, g);
}

function drawMini(el, b) {
  const W = Math.max(260, el.clientWidth), H = el.clientHeight || 120;
  const L = 34, R = 8, T = 6, B = 18, pw = W - L - R, ph = H - T - B;
  const s = b.wheel || [];
  if (!s.length) { el.innerHTML = ""; return; }
  const t0 = s[0][0], t1 = s[s.length - 1][0], ymax = 130;
  const X = (t) => L + ((t - t0) / Math.max(1, t1 - t0)) * pw, Y = (v) => T + ph - (v / ymax) * ph;
  let g = "";
  for (const v of [0, 60, 120]) g += `<line x1="${L}" x2="${W - R}" y1="${Y(v)}" y2="${Y(v)}" stroke="#24292e"/><text x="${L - 6}" y="${Y(v) + 3}" text-anchor="end">${v}</text>`;
  g += `<rect x="${X(0)}" y="${T}" width="${Math.max(1, X(b.trial_ms) - X(0))}" height="${ph}" fill="rgba(214,161,62,.10)" stroke="rgba(214,161,62,.35)"/>`;
  const ok = b.verdict === "ACCEPT";
  g += `<line x1="${X(b.trial_ms)}" x2="${X(b.trial_ms)}" y1="${T}" y2="${T + ph}" stroke="${ok ? "#46b281" : "#e0574f"}" stroke-width="1.5"/>`;
  g += `<line x1="${L}" x2="${W - R}" y1="${Y(15)}" y2="${Y(15)}" stroke="#5b636c" stroke-dasharray="4 4"/>`;
  g += `<path d="${s.map((p, i) => `${i ? "L" : "M"}${X(p[0]).toFixed(1)},${Y(p[1]).toFixed(1)}`).join("")}" fill="none" stroke="#c9d0d7" stroke-width="1.5"/>`;
  g += `<text x="${X(0)}" y="${H - 4}" text-anchor="middle">0 s</text><text x="${X(b.trial_ms)}" y="${H - 4}" text-anchor="middle">${(b.trial_ms / 1000).toFixed(1)} s</text>`;
  el.innerHTML = svgEl(W, H, g);
}

/* ------------------------------------------------------------------ releases */
function stateOnVehicle(m) {
  const fw = S.tel?.fw || {};
  if (major(fw.validated) === m) return ["Validated · running", "ok"];
  if (fw.mode === "TRIAL" && major(fw.candidate) === m) return ["In trial", "warn"];
  if (major(fw.rejected) === m) return ["Rejected · quarantined", "bad"];
  const d = S.deps.find((x) => x.major === m);
  if (d && ["Queued", "Sent", "Installing", "In trial"].includes(d.status)) return [d.status, "warn"];
  return ["Not installed", ""];
}
function renderReleases() {
  $("r-veh").textContent = S.sel || "—";
  const fw = S.tel?.fw || {};
  const busy = fw.mode === "TRIAL" || S.deps.some((d) => ["Queued", "Sent", "Installing", "In trial"].includes(d.status));
  $("r-table").querySelector("tbody").innerHTML = S.releases.map((r) => {
    const [st, cls] = stateOnVehicle(r.major);
    const last = S.trials.find((t) => t.vehicle === S.sel && major(t.candidate) === r.major);
    const lastTxt = last ? `<button class="link" data-trial="${last.id}">${last.verdict}</button> <span class="muted mono">${fmtDate(last.received_utc).slice(5, 16)}</span>` : `<span class="muted">—</span>`;
    const running = major(fw.validated) === r.major;
    let act;
    if (running) act = `<span class="muted">Running on vehicle</span>`;
    else if (S.confirm === r.major) act = `<button class="btn primary" data-confirm="${r.major}">Confirm release</button><button class="btn" data-cancel>Cancel</button>`;
    else act = `<button class="btn" data-release="${r.major}" ${!S.sel || !S.online || busy ? "disabled" : ""}>Release to vehicle</button>`;
    return `<tr><td class="mono">${esc(r.version)}</td><td class="mono muted">${esc(r.build)}</td><td>${esc(r.notes)}</td>
      <td data-state="${r.major}"><span class="tag ${cls}">${esc(st)}</span></td><td>${lastTxt}</td><td class="r">${act}</td></tr>`;
  }).join("");
  const m = $("r-msg");
  if (S.msg) { m.textContent = S.msg.text; m.className = "msg" + (S.msg.err ? " err" : ""); } else m.className = "msg hidden";
  $("d-table").querySelector("tbody").innerHTML = S.deps.length ? S.deps.map((d) => {
    const cls = d.status === "Accepted" ? "ok" : d.status === "Rejected" ? "bad" : ["Queued", "Sent", "Installing", "In trial"].includes(d.status) ? "warn" : "";
    const tr = d.trial_pk ? `<button class="link" data-trial="${d.trial_pk}">Trial #${d.trial_pk}</button>` : `<span class="muted">—</span>`;
    const rel = S.releases.find((r) => r.major === d.major);
    return `<tr><td class="mono muted">${d.id}</td><td class="mono">${fmtDate(d.requested_utc)}</td><td class="mono">${esc(d.vehicle)}</td>
      <td class="mono">${esc(rel ? rel.version : d.major)}</td><td><span class="tag ${cls}">${esc(d.status)}</span></td>
      <td class="mono">${fmtDate(d.updated_utc)}</td><td>${tr}</td></tr>`;
  }).join("") : `<tr><td colspan="7" class="muted">No releases sent to this vehicle yet.</td></tr>`;
}
let lastStates = "";
function renderReleaseStates() {
  const key = JSON.stringify([S.tel?.fw?.mode, S.tel?.fw?.validated, S.tel?.fw?.rejected, S.online]);
  if (key !== lastStates) { lastStates = key; renderReleases(); }
}
async function release(m) {
  S.confirm = null;
  try {
    await api(`/api/v1/releases/${m}/deploy`, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ vehicle: S.sel }) });
    const r = S.releases.find((x) => x.major === m);
    S.msg = { text: `Release ${r.version} queued for ${S.sel}. The vehicle picks it up with its next telemetry message.` };
    await loadDeps();
    renderReleases();
    setTimeout(() => { location.hash = "#monitor"; }, 600);
  } catch (e) { S.msg = { text: "Release refused: " + e.message, err: true }; renderReleases(); }
}

/* ------------------------------------------------------------------ evidence */
function renderEvidence() {
  $("e-count").textContent = S.trials.length;
  $("e-empty").classList.toggle("hidden", S.trials.length > 0);
  $("e-table").querySelector("tbody").innerHTML = S.trials.map((t) => `
    <tr data-trial-row="${t.id}" class="${t.id === S.trialSel ? "on" : ""}">
      <td class="mono nw">${fmtDate(t.received_utc).slice(5)}</td><td class="mono">${esc(t.vehicle)}</td><td class="mono">${esc(t.candidate)}</td>
      <td class="mono muted">${esc(t.validated)}</td><td><span class="tag ${t.verdict === "ACCEPT" ? "ok" : "bad"}">${t.verdict}</span></td>
      <td>${esc(t.decided_by)}</td><td class="mono r">${(t.trial_ms / 1000).toFixed(2)} s</td>
      <td>${t.verified ? `<span class="t-ok">Verified</span>` : `<span class="t-bad">Unverified</span>`}</td></tr>`).join("");
  renderTrialDetail();
}
async function openTrial(id) {
  S.trialSel = id; S.trialDetail = null;
  if (location.hash !== "#evidence") location.hash = "#evidence"; else renderEvidence();
  try { S.trialDetail = await api(`/api/v1/trials/${id}`); } catch (e) { S.trialDetail = { error: e.message }; }
  renderEvidence();
}
function renderTrialDetail() {
  const el = $("e-detail"), d = S.trialDetail;
  if (!S.trialSel) { el.innerHTML = `<div class="muted">Select a trial to inspect its evidence bundle.</div>`; return; }
  if (!d) { el.innerHTML = `<div class="muted">Loading…</div>`; return; }
  if (d.error) { el.innerHTML = `<div class="t-bad">${esc(d.error)}</div>`; return; }
  const b = d.bundle, rc = b.receiver || {};
  el.innerHTML = `
    <h3>Trial #${d.id} · <span class="mono">${esc(b.candidate)}</span> on <span class="mono">${esc(b.vehicle)}</span></h3>
    <div class="dsub">Started ${esc(fmtDate(b.started_utc))} UTC · vehicle trial id <span class="mono">${b.trial_id}</span></div>
    <div class="vd-head"><span class="vd-word ${b.verdict === "ACCEPT" ? "t-ok" : "t-bad"}">${b.verdict === "ACCEPT" ? "ACCEPTED" : "REJECTED"}</span><span class="vd-sub">decided by ${esc(d.decided_by)}</span></div>
    <div class="vd-reason ${b.verdict === "ACCEPT" ? "ok" : "bad"}">${esc(b.reason)}</div>
    <table class="kv">
      <tr><th>Validated version at start</th><td class="mono">${esc(b.validated)}</td></tr>
      <tr><th>Time in trial</th><td class="mono">${(b.trial_ms / 1000).toFixed(2)} s</td></tr>
      <tr><th>Frames / complete commands</th><td class="mono">${b.frames} / ${b.cmds_ok}</td></tr>
      <tr><th>Shadow termination</th><td>${b.shadow_signal ? `<span class="t-bad mono">signal ${b.shadow_signal}${b.shadow_signal === 11 ? " (SIGSEGV)" : ""}</span>` : "none"}</td></tr>
      <tr><th>Contract checker</th><td class="mono" style="font-size:12px">${esc(b.contract || "—")}</td></tr>
    </table>
    <div class="sec"><span class="pt">Drive controller during trial</span>
      <table class="kv">
        <tr><th>Wheel speed range in trial</th><td class="mono">${rc.wheel_min_rpm_in_trial?.toFixed(1)} – ${rc.wheel_max_rpm?.toFixed(1)} rpm</td></tr>
        <tr><th>Safe state entered</th><td>${rc.safe_state_entered ? `<span class="t-bad">Yes</span>` : `<span class="t-ok">No</span>`}</td></tr>
        <tr><th>Longest command gap</th><td class="mono">${rc.max_cmd_age_ms_in_trial} ms <span class="muted">(watchdog 50 ms)</span></td></tr>
      </table>
      <div class="mini" id="e-mini"></div></div>
    <div class="sec"><span class="pt">Timeline (ms from trial start)</span>
      <table class="grid-t events"><tbody>${(b.timeline || []).map((e) => `<tr><td class="mono r" style="width:70px">${e.t}</td><td style="width:90px"><span class="ek">${esc(e.kind)}</span></td><td>${esc(e.text)}</td></tr>`).join("")}</tbody></table></div>
    <div class="sec"><span class="pt">Integrity</span>
      <table class="kv">
        <tr><th>SHA-256</th><td class="hash">${d.sha256}</td></tr>
        <tr><th>HMAC-SHA256</th><td class="hash">${d.hmac}</td></tr>
        <tr><th>Key id</th><td class="mono">${esc(d.key_id)}</td></tr>
        <tr><th>Re-verified now</th><td>${d.recheck_sha256 && d.recheck_hmac ? `<span class="t-ok">Hash and signature valid</span>` : `<span class="t-bad">Verification failed</span>`}</td></tr>
      </table></div>
    <div class="dl"><a class="btn" href="/api/v1/trials/${d.id}/bundle">Download bundle (.json)</a><a class="btn" href="/api/v1/trials/${d.id}/signature">Download signature (.sig)</a></div>`;
  drawMini($("e-mini"), b);
}

/* ------------------------------------------------------------------ health */
function kv(rows) { return rows.map(([k, v]) => `<tr><th>${esc(k)}</th><td class="mono">${v}</td></tr>`).join(""); }
function renderHealth() {
  const t = S.tel;
  if (!t) { ["h-fw", "h-wh", "h-ct", "h-up"].forEach((id) => ($(id).innerHTML = `<tr><td class="muted">No telemetry.</td></tr>`)); return; }
  const fw = t.fw, wh = t.wheel, ct = t.contract;
  $("h-fw").innerHTML = kv([["Mode", fw.mode], ["Validated / candidate", `${fw.validated || "—"} / ${fw.candidate || "—"}`],
    ["Quarantined version", fw.rejected || "—"], ["Frames in", fw.in], ["Routed to drive controller", fw.to_drive],
    ["Routed to shadow chamber", fw.to_shadow], ["Dropped (quarantine)", fw.quarantined], ["Queue overflow drops", fw.queue_drops]]);
  $("h-wh").innerHTML = kv([["Speed / target", `${wh.rpm.toFixed(1)} / ${wh.target_rpm.toFixed(1)} rpm`], ["Coils enabled", wh.enable ? "yes" : "no"],
    ["Safe hold", wh.safe ? `<span class="t-bad">ACTIVE</span>` : "off"], ["Steps issued", wh.steps],
    ["Step jitter max / p99", `${wh.jitter_max_us} / ${wh.jitter_p99_us} µs`], ["Pulse gaps > 50 ms", wh.gaps],
    ["Last drive command", `${wh.cmd_age_ms} ms ago`]]);
  $("h-ct").innerHTML = kv([["Baseline", ct.trained ? `trained, ${ct.base} windows` : `training, ${ct.base} of 5`],
    ["Candidate windows / anomalous", `${ct.windows} / ${ct.anom}`], ["Largest deviation", `${ct.worst_z.toFixed(1)} σ`],
    ["Rule violations", ct.violations], ["Status", esc(ct.reason)]]);
  const ago = S.lastTel ? ((Date.now() - S.lastTel) / 1000).toFixed(1) + " s ago" : "—";
  $("h-up").innerHTML = kv([["Vehicle", esc(t.vehicle)], ["Source", t.source === "qnx" ? "QNX 8.0 target (evidence process)" : "Simulator"],
    ["Last telemetry", ago], ["Firewall link", t.links.firewall ? "ok" : `<span class="t-bad">down</span>`],
    ["Wheel link (/dev/step0)", t.links.wheel ? "ok" : `<span class="t-bad">down</span>`],
    ["Contract checker link", t.links.contract ? "ok" : `<span class="t-bad">down</span>`],
    ["Vehicle uptime (monotonic)", (t.t_ms / 1000).toFixed(0) + " s"]]);
}

/* ------------------------------------------------------------------ wiring */
function renderAll() {
  renderTop();
  if (S.view === "monitor") renderMonitor();
  if (S.view === "releases") renderReleases();
  if (S.view === "evidence") renderEvidence();
  if (S.view === "health") renderHealth();
}

document.addEventListener("click", (ev) => {
  const el = ev.target.closest("[data-release],[data-confirm],[data-cancel],[data-trial],[data-trial-row]");
  if (!el) return;
  if (el.dataset.release) { S.confirm = +el.dataset.release; S.msg = null; renderReleases(); }
  else if (el.dataset.confirm) release(+el.dataset.confirm);
  else if (el.hasAttribute("data-cancel")) { S.confirm = null; renderReleases(); }
  else if (el.dataset.trial) openTrial(+el.dataset.trial);
  else if (el.dataset.trialRow) openTrial(+el.dataset.trialRow);
});
$("veh").addEventListener("change", (e) => loadVehicle(e.target.value));
window.addEventListener("hashchange", () => setView((location.hash || "#monitor").slice(1)));
window.addEventListener("resize", () => queueRender());
setInterval(() => {
  $("clock").textContent = new Date(nowSrv()).toISOString().slice(0, 19).replace("T", " ");
  if (S.online && S.lastTel && Date.now() - S.lastTel > 2500) { S.online = false; renderTop(); renderMonitor(); }
  if (S.view === "monitor" && S.tel) drawChart($("m-chart"));
}, 1000);

(async function init() {
  try { S.server = await api("/api/v1/server"); $("keyid").textContent = S.server.key_id; $("srvver").textContent = "v" + S.server.version; } catch (_) {}
  await loadReleases();
  await loadVehicles();
  connectWS();
  setView((location.hash || "#monitor").slice(1));
})();
