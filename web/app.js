// Replays traces recorded by cobblerest-sim (see scripts/record_web.sh).
"use strict";

const TRACES = window.COBBLEREST_TRACES || {};
const T = { SWITCH: 0, READY: 1, BLOCK: 2, PRIO: 3, RELEASE: 4, DONE: 5, IRQ: 6, LOCK: 7, UNLOCK: 8 };
const COLORS = ["#4f7cac", "#3f8f6b", "#a35d9c", "#b5852b", "#5a6e7f", "#b0543f", "#4a8fa3", "#7d6a3a"];
const LABELS = {
  "pathfinder-none": "Pathfinder, no protocol",
  "pathfinder-inherit": "Pathfinder, priority inheritance",
  "pathfinder-ceiling": "Pathfinder, priority ceiling",
  transitive: "Transitive inheritance chain",
  roundrobin: "Round robin with time slices",
  "rm-ceiling": "Rate-monotonic set, ceiling protocol",
  sensors: "Interrupt-driven sensors",
  "sensors-tickless": "Sensors, tickless idle",
};

// Turns the event list into per-task intervals.
function analyse(tr) {
  const spt = tr.subticks_per_tick;
  const end = tr.ticks * spt;
  const rows = tr.tasks.slice().sort((a, b) => a.prio - b.prio || a.id - b.id);
  const byId = new Map(rows.map((t, i) => [t.id, { task: t, row: i, run: [], blocked: [], ready: [], boost: [],
    held: [], releases: [], dones: [], misses: [] }]));
  const state = new Map(); // id -> {since, kind}
  const prio = new Map(rows.map((t) => [t.id, { base: t.prio, cur: t.prio, since: 0 }]));
  const holding = new Map(); // id -> {count, since}
  let running = null, runSince = 0;
  const close = (id, t) => {
    const s = state.get(id), info = byId.get(id);
    if (!s || !info) return;
    if (s.kind === "blocked" && t > s.since) info.blocked.push([s.since, t]);
    if (s.kind === "ready" && t > s.since && id !== running) info.ready.push([s.since, t]);
    state.delete(id);
  };
  for (const e of tr.events) {
    const [t, type, id, a, b] = e;
    if (type === T.SWITCH) {
      if (running !== null && byId.has(running)) {
        byId.get(running).run.push([runSince, t, prio.get(running).cur !== prio.get(running).base, (holding.get(running) || {}).count > 0]);
        if (!state.has(running)) state.set(running, { since: t, kind: "ready" }); // preempted, not blocked
      }
      running = null;
      if (state.has(id) && state.get(id).kind === "ready") close(id, t);
      running = id; runSince = t;
    } else if (type === T.READY) {
      close(id, t);
      state.set(id, { since: t, kind: "ready" });
    } else if (type === T.BLOCK) {
      close(id, t);
      // kind 0: exited, 6: sleeping in a delay (drawn as idle), others: waiting on an object
      state.set(id, { since: t, kind: a === 0 ? "dead" : a === 6 ? "sleeping" : "blocked" });
    } else if (type === T.PRIO || type === T.LOCK || type === T.UNLOCK) {
      if (running === id && byId.has(id) && t > runSince) {
        byId.get(id).run.push([runSince, t, prio.get(id).cur !== prio.get(id).base, (holding.get(id) || {}).count > 0]);
        runSince = t;
      }
      if (type === T.PRIO && prio.has(id)) prio.get(id).cur = b;
      if (type === T.LOCK) holding.set(id, { count: ((holding.get(id) || {}).count || 0) + 1 });
      if (type === T.UNLOCK) holding.set(id, { count: Math.max(0, ((holding.get(id) || {}).count || 0) - 1) });
      if (type === T.PRIO && byId.has(id)) byId.get(id).boost.push([t, a, b]);
    } else if (type === T.RELEASE && byId.has(id)) {
      byId.get(id).releases.push(t);
    } else if (type === T.DONE && byId.has(id)) {
      const info = byId.get(id);
      const rel = info.releases[info.releases.length - 1];
      info.dones.push(t);
      if (info.task.deadline && rel !== undefined && t - rel > info.task.deadline * spt) info.misses.push(t);
    }
  }
  if (running !== null && byId.has(running) && end > runSince)
    byId.get(running).run.push([runSince, end, prio.get(running).cur !== prio.get(running).base, (holding.get(running) || {}).count > 0]);
  for (const id of state.keys()) close(id, end);
  return { spt, end, rows, info: [...byId.values()].sort((x, y) => x.row - y.row) };
}

function setupCanvas(canvas) {
  const dpr = window.devicePixelRatio || 1;
  const w = Math.max(200, canvas.clientWidth), h = canvas.clientHeight;
  canvas.width = Math.round(w * dpr);
  canvas.height = Math.round(h * dpr);
  const ctx = canvas.getContext("2d");
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);
  return { ctx, w, h };
}

function drawGantt(canvas, model, fromTick, toTick) {
  const { ctx, w, h } = setupCanvas(canvas);
  const spt = model.spt;
  const t0 = fromTick * spt, t1 = toTick * spt;
  const labelW = Math.min(90, Math.max(56, w * 0.18));
  const axisH = 18;
  const rowH = (h - axisH - 4) / Math.max(1, model.info.length);
  const x = (t) => labelW + ((t - t0) / (t1 - t0)) * (w - labelW - 6);
  const clip = (a, b) => [Math.max(a, t0), Math.min(b, t1)];
  ctx.font = "11px Verdana, sans-serif";
  ctx.textBaseline = "middle";
  // axis
  ctx.strokeStyle = "#d8dce1";
  ctx.fillStyle = "#5d6670";
  const span = toTick - fromTick;
  const step = [1, 2, 5, 10, 20, 25, 50, 100, 200][[1, 2, 5, 10, 20, 25, 50, 100, 200].findIndex((s) => span / s <= Math.max(4, (w - labelW) / 60))] || 500;
  for (let k = Math.ceil(fromTick / step) * step; k <= toTick; k += step) {
    const px = x(k * spt);
    ctx.beginPath(); ctx.moveTo(px, 0); ctx.lineTo(px, h - axisH); ctx.stroke();
    ctx.textAlign = px > w - 20 ? "right" : "center";
    ctx.fillText(String(k), px, h - axisH / 2);
  }
  model.info.forEach((info, i) => {
    const y = i * rowH + 2, bh = Math.max(6, rowH * 0.56), by = y + (rowH - bh) / 2;
    const color = COLORS[i % COLORS.length];
    ctx.fillStyle = "#1f2328";
    ctx.textAlign = "left";
    ctx.fillText(info.task.name.slice(0, 10), 4, y + rowH / 2 - 6);
    ctx.fillStyle = "#5d6670";
    ctx.fillText("prio " + info.task.prio, 4, y + rowH / 2 + 7);
    for (const [a, b] of info.ready) {
      const [p, q] = clip(a, b);
      if (q <= p) continue;
      ctx.strokeStyle = color;
      ctx.strokeRect(x(p) + 0.5, by + 0.5, Math.max(1, x(q) - x(p) - 1), bh - 1);
    }
    for (const [a, b] of info.blocked) {
      const [p, q] = clip(a, b);
      if (q <= p) continue;
      ctx.fillStyle = "#dde0e4";
      ctx.fillRect(x(p), by + bh * 0.35, x(q) - x(p), bh * 0.3);
    }
    for (const [a, b, boosted, held] of info.run) {
      const [p, q] = clip(a, b);
      if (q <= p) continue;
      ctx.fillStyle = color;
      ctx.fillRect(x(p), by, Math.max(1, x(q) - x(p)), bh);
      if (boosted) { ctx.fillStyle = "#d9822b"; ctx.fillRect(x(p), by, Math.max(1, x(q) - x(p)), Math.max(2, bh * 0.22)); }
      if (held) { ctx.fillStyle = "#23384f"; ctx.fillRect(x(p), by + bh - Math.max(2, bh * 0.22), Math.max(1, x(q) - x(p)), Math.max(2, bh * 0.22)); }
    }
    ctx.fillStyle = "#1f2328";
    for (const r of info.releases) {
      if (r < t0 || r > t1) continue;
      const px = x(r);
      ctx.beginPath(); ctx.moveTo(px, by - 1); ctx.lineTo(px - 3, by - 6); ctx.lineTo(px + 3, by - 6); ctx.fill();
    }
    for (const d of info.dones) {
      if (d < t0 || d > t1) continue;
      ctx.fillRect(x(d) - 0.5, by + bh, 1.5, 4);
    }
    ctx.strokeStyle = "#c0392b";
    ctx.lineWidth = 2;
    for (const m of info.misses) {
      if (m < t0 || m > t1) continue;
      const px = x(m), py = by + bh / 2;
      ctx.beginPath(); ctx.moveTo(px - 4, py - 4); ctx.lineTo(px + 4, py + 4); ctx.moveTo(px + 4, py - 4); ctx.lineTo(px - 4, py + 4); ctx.stroke();
    }
    ctx.lineWidth = 1;
    for (const [t, ob, nb] of info.boost) {
      if (t < t0 || t > t1 || nb > ob) continue; // label raises only
      ctx.fillStyle = "#8a4b16";
      ctx.textAlign = "left";
      ctx.font = "9px Verdana, sans-serif";
      ctx.fillText("p" + nb, Math.min(x(t) + 2, w - 22), by - 4);
      ctx.font = "11px Verdana, sans-serif";
    }
  });
}

function ticks(sub, spt) {
  return Number.isFinite(sub) ? (sub / spt).toFixed(sub % spt ? 1 : 0) : "-";
}

function drawRta(tr) {
  const body = document.querySelector("#rta tbody");
  body.textContent = "";
  const spt = tr.subticks_per_tick;
  const rows = tr.tasks.filter((t) => t.rta).sort((a, b) => a.prio - b.prio);
  for (const t of rows) {
    const tr2 = document.createElement("tr");
    const r = t.rta;
    const pred = !r.applicable ? "n/a" : r.B === null ? "none" : r.R === null ? "> D" : r.R;
    const cells = [t.name, r.C, r.T, r.B === null ? "inf" : r.B, pred, ticks(t.max_response, spt)];
    cells.forEach((c, i) => {
      const td = document.createElement("td");
      td.textContent = String(c);
      if (i === 5 && (t.misses > 0 || (r.applicable && r.R !== null && t.max_response > r.R * spt))) td.className = "bad";
      tr2.appendChild(td);
    });
    body.appendChild(tr2);
  }
  const { ctx, w, h } = setupCanvas(document.getElementById("rta-chart"));
  const maxV = Math.max(1, ...rows.map((t) => Math.max(t.rta.D, t.rta.R || 0, t.max_response / spt)));
  const labelW = Math.min(90, w * 0.22), rowH = (h - 20) / Math.max(1, rows.length);
  const x = (v) => labelW + (v / maxV) * (w - labelW - 10);
  ctx.font = "11px Verdana, sans-serif";
  ctx.textBaseline = "middle";
  rows.forEach((t, i) => {
    const y = 6 + i * rowH;
    ctx.fillStyle = "#1f2328";
    ctx.textAlign = "left";
    ctx.fillText(t.name.slice(0, 10), 4, y + rowH / 2);
    const bh = Math.max(4, rowH * 0.3);
    if (t.rta.R !== null && t.rta.applicable) { ctx.fillStyle = "#b9c7d8"; ctx.fillRect(labelW, y + rowH / 2 - bh, x(t.rta.R) - labelW, bh); }
    ctx.fillStyle = t.misses ? "#c0392b" : "#4f7cac";
    ctx.fillRect(labelW, y + rowH / 2, x(t.max_response / spt) - labelW, bh);
    ctx.strokeStyle = "#8a4b16";
    ctx.beginPath(); ctx.moveTo(x(t.rta.D), y + 2); ctx.lineTo(x(t.rta.D), y + rowH - 2); ctx.stroke();
  });
  ctx.fillStyle = "#5d6670";
  ctx.textAlign = "left";
  ctx.fillText("light: predicted   dark: observed   line: deadline", labelW, h - 8);
}

const scenarioSel = document.getElementById("scenario");
const windowSel = document.getElementById("window");
const startRange = document.getElementById("start");
let model = null, current = null;

function redraw() {
  if (!current) return;
  const total = current.ticks;
  const win = Number(windowSel.value) || total;
  startRange.max = String(Math.max(0, total - win));
  startRange.disabled = win >= total;
  const from = Math.min(Number(startRange.value), Math.max(0, total - win));
  drawGantt(document.getElementById("gantt"), model, from, from + Math.min(win, total));
  drawRta(current);
  const pf = { none: TRACES["pathfinder-none"], inherit: TRACES["pathfinder-inherit"] };
  for (const k of Object.keys(pf)) {
    if (!pf[k]) continue;
    const m = analyse(pf[k]);
    drawGantt(document.getElementById("pf-" + k), m, 0, 120);
    const bc = pf[k].tasks.find((t) => t.name === "bc_dist");
    document.getElementById("cap-" + k).textContent = (k === "none" ? "No protocol" : "Priority inheritance") +
      ": bc_dist worst response " + ticks(bc.max_response, pf[k].subticks_per_tick) + " ticks, " + bc.misses + " missed deadlines";
  }
}

function select(key) {
  current = TRACES[key];
  model = analyse(current);
  startRange.value = "0";
  const misses = current.tasks.reduce((s, t) => s + t.misses, 0);
  document.getElementById("summary").textContent = current.ticks + " ticks, " + current.switches + " context switches, " +
    current.tick_irqs + " tick interrupts" + (current.tickless ? " (tickless idle)" : "") + ", " + misses + " deadline misses, seed " + current.seed + ".";
  redraw();
}

for (const key of Object.keys(TRACES)) {
  const opt = document.createElement("option");
  opt.value = key;
  opt.textContent = LABELS[key] || key;
  scenarioSel.appendChild(opt);
}
scenarioSel.addEventListener("change", () => select(scenarioSel.value));
windowSel.addEventListener("change", redraw);
startRange.addEventListener("input", redraw);
window.addEventListener("resize", redraw);
if (scenarioSel.options.length) select(scenarioSel.value);
