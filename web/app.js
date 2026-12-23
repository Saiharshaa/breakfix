// The page. All the thinking is done in C++: this asks how things are, and draws them.

const $ = (id) => document.getElementById(id);
const make = (tag, className = "", text = "") => Object.assign(document.createElement(tag), { className, textContent: text });
const clamp = (v, low, high) => Math.min(Math.max(v, low), high);
const clock = (ms) => `${Math.floor(ms / 60000)}:${String(Math.floor(ms / 1000) % 60).padStart(2, "0")}`;

// ---------- the C++ side ----------

function engine() {
  const worker = new Worker("worker.js", { type: "module" });
  const waiting = new Map();
  let last = 0;
  worker.onmessage = ({ data }) => {
    waiting.get(data.id)(data.answer);
    waiting.delete(data.id);
  };
  return (name, ...args) =>
    new Promise((done) => {
      waiting.set(++last, done);
      worker.postMessage({ id: last, name, args });
    });
}
const live = engine(); // runs what's on the screen
const lab = engine(); // looks for bugs meanwhile

const [SAY, TROUBLE] = [0, 1]; // kinds of notes
const [FLYING, ARRIVED, LOST, DAMAGED] = [0, 1, 2, 3]; // and what became of a message
const toNote = ([kind, fate, from, to, at, until, seq, type, text, again, raw]) => ({ kind, fate, from, to, at, until, seq, type, text, again, raw });

// ---------- what's on the stage ----------

// A plan is everything a run depends on. Same plan, same run, down to the last bit. That's why time can go backwards here:
// we start again from zero and stop earlier. Adding or removing a disaster is a different plan.
// The text of a plan is also the end of the link, so anyone who opens the link sees the same run. Times are in nanoseconds.
const SETTINGS = ["seed", "clients", "beat", "storm", "pace", "distance", "disk"];
const FAULT = ["kind", "at", "who", "size", "dice"];
const newPlan = () => readPlan(`${Math.floor(Math.random() * 1e9)}.2.3000000000.3600000000000.1500000000.330000000.60000000`);
const planText = (p) => [SETTINGS.map((k) => p[k]).join("."), ...p.faults.map((f) => FAULT.map((k) => f[k]).join("."))].join("~");
function readPlan(text) {
  const [plan, ...faults] = text.split("~").map((part, i) => Object.fromEntries(part.split(".").map((v, j) => [(i ? FAULT : SETTINGS)[j], v])));
  return { ...plan, clients: Number(plan.clients), faults: faults.map((f) => ({ ...f, at: Number(f.at), who: Number(f.who) })) };
}
const ns = (ms) => Math.floor(ms * 1000) * 1000; // the engine counts in the same steps

const newStage = (plan) => ({ plan, text: planText(plan), bug: 0, clients: plan.clients, now: 0, end: 0, notes: [], open: 0, view: null, story: null });
const DAY = 3590e3; // the engine's plans last an hour at most. Then the exchange closes by itself
let home = newStage(newPlan()); // the exchange you play with
let hunt = null; // the smallest disaster that shows a planted bug
let stage = home;
let playing = true;
let speed = 2;

let turn = Promise.resolve(); // one conversation with the engine at a time
const inTurn = (job) => (turn = turn.then(job).catch((e) => console.error(e)));

async function refresh(s) {
  s.view = await live("look", s.open);
  s.notes.splice(s.open, Infinity, ...s.view.notes.map(toNote));
  const flying = s.notes.findIndex((n, i) => i >= s.open && n.kind === SAY && n.fate === FLYING);
  s.open = flying < 0 ? s.notes.length : flying;
}

async function goTo(s, ms) {
  s.now = ms;
  if (!s.story) {
    await live("open", s.text, s.bug);
    await live("runTo", ms);
    s.open = 0;
    s.notes = [];
    await refresh(s);
    s.end = Math.max(s.end, ms);
  }
  if (s === stage) redraw();
}

async function move(s, ms) {
  if (!s.story) {
    s.now += ms;
    await live("runTo", s.now);
    await refresh(s);
    s.end = Math.max(s.end, s.now);
    return;
  }
  // A finished run is only shown again: slowly enough to follow, but without the quiet parts.
  s.now += ms * s.pace;
  const next = s.notes.find((n) => n.at > s.now);
  const busy = s.notes.some((n) => n.at <= s.now && n.until > s.now);
  if (!busy) s.now = Math.max(s.now, next ? next.at - 400 * s.pace : s.end);
  s.now = Math.min(s.now, s.end);
}

// Runs a plan to the very end, with the comparison of the books, and keeps the whole story.
async function wholeStory(text, bug, clients) {
  await live("open", text, bug);
  await live("runAll");
  const view = await live("look", 0);
  const notes = view.notes.map(toNote);
  const trips = notes.filter((n) => n.kind === SAY).map((n) => n.until - n.at);
  const pace = trips.reduce((a, b) => a + b, 0) / Math.max(trips.length, 1) / 400; // how much slower than here messages travel
  return { text, bug, clients, notes, pace, now: 0, end: view.now + 1000 * pace, view, story: { wrong: view.wrong, detail: view.detail } };
}

// ---------- the columns: who stands where ----------

function columns(clients) {
  const left = Math.ceil(clients / 2);
  const edge = isNarrow() ? 6 : clients === 1 ? 22 : 10;
  const x = [];
  for (let i = 0; i <= clients; ++i) x[i < left ? i + 1 : i === left ? 0 : i] = edge + ((100 - 2 * edge) * i) / clients;
  return x;
}
const nameOf = (n) => (n ? `T${n}` : "The exchange");
const isNarrow = () => $("rows").clientWidth < 560;

// What a message says, in as few words as possible. For phones: a click shows the rest.
function inShort(note) {
  const field = Object.fromEntries(note.raw.split("|").map((f) => f.split("=")));
  const id = field[11];
  switch (note.type) {
    case "NewOrder": return `${field[54] === "1" ? "buy" : "sell"} ${field[38]} ${field[55]}`;
    case "ExecutionReport": return { 0: `got ${id}`, 4: `${field[41] ?? id} ended`, 8: `${id} refused`, F: `${id}: ${field[54] === "1" ? "+" : "\u2212"}${field[32]}` }[field[150]] ?? note.text;
    case "ResendRequest": return `resend ${field[7]}${field[16] === "0" ? " on" : field[16] === field[7] ? "" : `\u2013${field[16]}`}`;
    case "SequenceReset": return `skip to ${field[36]}`;
    case "TestRequest": return "still there?";
    case "Heartbeat": return "still here";
    case "Logout": return "goodbye";
    case "CancelReject": return `${field[41]} too late`;
    default: return note.text;
  }
}

// ---------- the rows: every message is an arrow ----------

let x = [];
let drawn = []; // {note, row, arrow}
let lanes; // which machines run and which lines work, at the last row
let stick = true; // follow the newest row, unless someone scrolled up
let top = 0; // where we left the list. If it's higher than that, a person moved it
const MOST_ROWS = 300;

function redraw() {
  x = columns(stage.clients);
  drawn = [];
  lanes = { on: x.map(() => true), up: x.map(() => false) };
  $("rows").replaceChildren();
  buildScene();
  buildLevers();
  draw();
  stick = true;
  $("rows").scrollTop = $("rows").scrollHeight;
}

function newRow(className = "") {
  const row = make("li", className);
  lanes.up.forEach((up, n) => {
    if (!n || up) return;
    const cut = row.appendChild(make("i", "cut"));
    cut.style.setProperty("--a", `${Math.min(x[0], x[n])}%`);
    cut.style.setProperty("--b", `${Math.max(x[0], x[n])}%`);
  });
  x.forEach((at, n) => {
    const lane = row.appendChild(make("i", lanes.on[n] ? "lane" : "lane off"));
    lane.style.setProperty("--x", `${at}%`);
  });
  return $("rows").appendChild(row);
}

function sentence(n, text) {
  if (/^(a stranger|one bit)/.test(text)) return text.startsWith("one") ? `The next message on ${nameOf(n)}'s line will lose a bit` : text.replace("a", "A");
  return text.startsWith("the ") ? `${nameOf(n)}'s ${text.slice(4)}` : `${nameOf(n)} ${text}`;
}

function addRow(note) {
  const before = drawn.at(-1)?.note;
  if (before && note.at - before.at > 1500) newRow("gap").append(make("p", "", `${((note.at - before.at) / 1000).toFixed(1)} s later`));
  if (note.kind !== SAY) {
    const { from: n, text } = note;
    if (/crashes|won't start/.test(text)) lanes.on[n] = false;
    if (/is back/.test(text)) lanes.on[n] = true;
    if (/crashes|breaks|pulled/.test(text)) lanes.up = lanes.up.map((up, i) => up && n !== 0 && i !== n);
    if (text === "hangs up") lanes.up[n || note.to] = false;
    const quiet = note.kind !== TROUBLE;
    const row = newRow(quiet ? "gap" : `trouble${/is back|right again/.test(text) ? " good" : ""}`);
    const p = row.appendChild(make("p", "", sentence(n, text)));
    const at = x[Math.max(n, 0)];
    p.style.setProperty("--x", `${at}%`);
    p.style.setProperty("--shift", at < 34 ? "-12px" : at > 66 ? "calc(-100% + 12px)" : "-50%");
    if (quiet) Object.assign(p.style, { left: `${at}%`, transform: `translateX(${at < 34 ? "-6px" : at > 66 ? "calc(-100% + 6px)" : "-50%"})` });
    drawn.push({ note, row });
    return;
  }
  const row = newRow();
  const back = x[note.to] < x[note.from];
  const arrow = row.appendChild(make("button", `say${back ? " back" : ""}`));
  arrow.style.setProperty("--a", `${Math.min(x[note.from], x[note.to])}%`);
  arrow.style.setProperty("--b", `${Math.max(x[note.from], x[note.to])}%`);
  arrow.append(make("span", "n", note.seq), make("span", "", isNarrow() ? inShort(note) : note.text), make("i", "tip"));
  arrow.title = `${note.type}, number ${note.seq}`;
  arrow.tabIndex = -1; // the arrow keys move between messages
  if (/^(Heartbeat|TestRequest|Logon|Logout)$/.test(note.type)) arrow.classList.add("small");
  if (note.again || /^(ResendRequest|SequenceReset)$/.test(note.type)) arrow.classList.add("again");
  arrow.onclick = () => toggleFields(row, note);
  if (note.type === "Logon" && note.from === 0 && note.fate !== LOST) lanes.up[note.to] = true;
  if (note.type === "Logout") lanes.up[note.from || note.to] = false;
  drawn.push({ note, row, arrow, moving: true });
}

function moveArrow(d) {
  const { note, arrow } = d;
  const p = clamp((stage.now - note.at) / Math.max(note.until - note.at, 1), 0, 1);
  const lost = note.fate === LOST && p >= 0.5;
  const there = p >= 1 && (note.fate === ARRIVED || note.fate === DAMAGED);
  arrow.style.setProperty("--p", lost ? 0.5 : there ? 1 : Math.min(p, 0.97));
  if (!lost && !there) return;
  d.moving = false;
  arrow.classList.toggle("there", note.fate === ARRIVED);
  if (note.fate === ARRIVED) return;
  arrow.classList.add("lost");
  const back = arrow.classList.contains("back");
  const stop = note.fate === LOST ? 50 : back ? 3 : 97;
  arrow.append(make("span", "end", "\u00d7"));
  arrow.style.setProperty("--stop", `${stop}%`);
  arrow.title = note.fate === LOST ? "Lost on the way" : "Damaged on the way, so it will be ignored";
}

function draw() {
  const s = stage;
  const rows = $("rows");
  let shown = s.notes.length;
  if (s.story) {
    shown = s.notes.findIndex((n) => n.at > s.now);
    if (shown < 0) shown = s.notes.length;
  }
  const first = Math.max(drawn.length ? drawn[0].index : 0, drawn.length ? 0 : shown - MOST_ROWS);
  let next = drawn.length ? drawn.at(-1).index + 1 : first;
  for (let i = drawn[0]?.index ?? next; i < next; ++i) drawn[i - drawn[0].index].note = s.notes[i]; // what became of it may have changed
  for (; next < shown; ++next) {
    addRow(s.notes[next]);
    drawn.at(-1).index = next;
  }
  for (const d of drawn) if (d.moving) moveArrow(d);
  while (drawn.length > MOST_ROWS && stick) {
    let old = drawn.shift().row;
    while (old && old.previousElementSibling) old.previousElementSibling.remove();
    old.remove();
  }
  if (s.story && s.now >= s.end && !rows.querySelector(".end-of-story")) {
    const { wrong, detail } = s.story;
    const text = wrong ? `Broken: ${wrong}.${detail ? ` ${detail}.` : ""}` : s.view.over && s.view.nodes.some((n) => !n.on) ? "It stopped safely, and nobody was told anything untrue." : "Everyone agrees. Nothing was lost, and nothing happened twice.";
    if (s.view.more) newRow("gap").append(make("p", "", `and ${s.view.more.toLocaleString("en-US")} more like these`));
    rows.append(make("li", `end-of-story${wrong ? " bad" : ""}`, text));
    if (/one sequence number/.test(wrong)) markClash();
    playing = false;
    storyOver(s);
  }
  if (stick) rows.scrollTop += Math.ceil((rows.scrollHeight - rows.clientHeight - rows.scrollTop) * 0.25);
  top = rows.scrollTop;
  drawScene();
  if (document.activeElement !== $("time") || playing) $("time").value = s.end ? (1000 * s.now) / s.end : 1000;
  $("now").value = clock(s.now);
  $("play").textContent = playing ? "Pause" : s.story && s.now >= s.end ? "Again" : "Play";
  if (!s.story || s.now >= s.end) drawBooks(s);
}

$("rows").addEventListener("keydown", (e) => {
  const step = { ArrowUp: -1, ArrowDown: 1 }[e.key];
  if (!step) return;
  const all = [...$("rows").querySelectorAll(".say")];
  const here = all.indexOf(document.activeElement);
  all.at(here < 0 ? -1 : clamp(here + step, 0, all.length - 1))?.focus();
  e.preventDefault();
});

// One number, two messages: that's what broke. Shows which two.
function markClash() {
  const seen = new Map();
  for (const { note, arrow } of drawn) {
    if (!arrow || note.again || note.type === "SequenceReset") continue;
    const line = `${note.from} ${note.to} ${note.seq}`;
    for (const a of seen.has(line) ? [seen.get(line), arrow] : []) a.classList.add("clash");
    seen.set(line, arrow);
  }
}

$("rows").addEventListener("scroll", () => {
  const r = $("rows");
  if (r.scrollHeight - r.clientHeight - r.scrollTop < 30) stick = true;
  else if (r.scrollTop < top - 1) stick = false;
});

// ---------- a message, field by field ----------

const FIELDS = {
  6: "AvgPx", 7: "BeginSeqNo", 8: "BeginString", 9: "BodyLength", 10: "CheckSum", 11: "ClOrdID", 14: "CumQty", 16: "EndSeqNo", 17: "ExecID",
  31: "LastPx", 32: "LastQty", 34: "MsgSeqNum", 35: "MsgType", 36: "NewSeqNo", 37: "OrderID", 38: "OrderQty", 39: "OrdStatus", 40: "OrdType",
  41: "OrigClOrdID", 43: "PossDupFlag", 44: "Price", 45: "RefSeqNum", 49: "SenderCompID", 52: "SendingTime", 54: "Side", 55: "Symbol",
  56: "TargetCompID", 58: "Text", 59: "TimeInForce", 60: "TransactTime", 98: "EncryptMethod", 102: "CxlRejReason", 103: "OrdRejReason",
  108: "HeartBtInt", 112: "TestReqID", 122: "OrigSendingTime", 123: "GapFillFlag", 150: "ExecType", 151: "LeavesQty", 371: "RefTagID",
  372: "RefMsgType", 373: "SessionRejectReason", 380: "BusinessRejectReason", 434: "CxlRejResponseTo", 554: "Password",
};
const MEANINGS = {
  35: { 0: "heartbeat", 1: "test request", 2: "resend request", 3: "reject", 4: "sequence reset", 5: "logout", 8: "execution report", 9: "cancel reject", A: "logon", D: "new order", F: "cancel", j: "business reject" },
  39: { 0: "new", 1: "partly filled", 2: "filled", 4: "cancelled", 8: "refused" },
  40: { 1: "at any price", 2: "limit" },
  54: { 1: "buy", 2: "sell" },
  59: { 0: "today", 3: "now or never" },
  150: { 0: "new", 4: "cancelled", 8: "refused", F: "trade" },
};
function toggleFields(row, note) {
  const open = row.querySelector(".raw");
  if (open) return open.remove();
  const box = row.appendChild(make("div", "raw"));
  box.append(make("h3", "", `${note.type} from ${nameOf(note.from)} to ${nameOf(note.to)}`.replace(/The/g, "the")));
  if (isNarrow()) box.append(make("p", "", note.text));
  for (const field of note.raw.split("|").filter(Boolean)) {
    const [tag, value] = [field.slice(0, field.indexOf("=")), field.slice(field.indexOf("=") + 1)];
    const line = box.appendChild(make("div"));
    const meaning = MEANINGS[tag]?.[value];
    line.append(make("code", "", `${tag}=${value} `), make("i", "", (FIELDS[tag] ?? "") + (meaning ? `: ${meaning}` : "")));
  }
  box.scrollIntoView({ block: "nearest" });
}

// ---------- the scene: machines and cables ----------

const svg = (tag, attributes, ...children) => {
  const e = document.createElementNS("http://www.w3.org/2000/svg", tag);
  for (const [k, v] of Object.entries(attributes)) e.setAttribute(k, v);
  e.append(...children);
  return e;
};
let scene; // {machines, cables, pulses}
const INK = "#141414", YELLOW = "#ffd21f", RED = "#d3240f";

function buildScene() {
  const box = $("scene");
  const [W, H] = [box.clientWidth, box.clientHeight];
  const k = Math.min(1, W / 620, H / 164);
  const root = svg("svg", { viewBox: `0 0 ${W} ${H}` });
  const layer = { cables: svg("g", {}), machines: svg("g", {}), pulses: svg("g", {}) };
  root.append(layer.cables, layer.machines, layer.pulses);
  const floor = H - 6;
  const machines = x.map((at, n) => {
    const g = svg("g", { transform: `translate(${(at / 100) * W} ${floor}) scale(${k})` });
    const label = (size) => svg("text", { "text-anchor": "middle", fill: YELLOW, "font-size": size, "font-weight": 700, "font-family": "B612, sans-serif" });
    let screen, text;
    if (n) {
      text = label(24);
      screen = svg("rect", { x: -41, y: -112, width: 82, height: 54, rx: 3, fill: "#2f2d28" });
      g.append(svg("rect", { x: -49, y: -120, width: 98, height: 70, rx: 8, fill: INK }), svg("path", { d: "M-11 -50h22l5 40h-32z", fill: INK }), svg("rect", { x: -32, y: -12, width: 64, height: 12, rx: 4, fill: INK }), screen, text);
      text.setAttribute("y", -77);
    } else {
      text = label(17);
      screen = svg("rect", { x: -66, y: -146, width: 132, height: 38, rx: 3, fill: "#2f2d28" });
      g.append(svg("rect", { x: -76, y: -156, width: 152, height: 156, rx: 9, fill: INK }), screen, text);
      text.setAttribute("y", -121);
      for (const y of [-98, -66, -34]) {
        g.append(svg("rect", { x: -66, y, width: 132, height: 25, rx: 3, fill: "#2f2d28" }), svg("path", { d: `M-20 ${y + 8.5}h74M-20 ${y + 16.5}h74`, stroke: INK, "stroke-width": 3.5, "stroke-linecap": "round" }), svg("circle", { cx: -52, cy: y + 12.5, r: 4.5, fill: YELLOW, class: "lamp" }), svg("circle", { cx: -37, cy: y + 12.5, r: 4.5, fill: "#6b675c" }));
      }
    }
    layer.machines.append(g);
    return { g, screen, text, lamps: [...g.querySelectorAll(".lamp")], on: null };
  });
  const cables = x.map((at, n) => {
    if (!n) return null;
    const side = at < x[0] ? 1 : -1;
    const start = [(at / 100) * W + side * 49 * k, floor - 84 * k];
    const socket = [(x[0] / 100) * W - side * 76 * k, floor - 52 * k];
    const line = svg("path", { fill: "none", stroke: INK, "stroke-width": 7 * k, "stroke-linecap": "round" });
    const plug = svg("g", {}, svg("rect", { x: -27, y: -10, width: 25, height: 20, rx: 4, fill: INK }), svg("path", { d: "M-2 -5h9M-2 5h9", stroke: INK, "stroke-width": 4 }));
    layer.cables.append(line, plug);
    return { side, start, socket, line, plug, out: 0, k };
  });
  box.replaceChildren(root);
  scene = { machines, cables, pulses: layer.pulses, floor };
}

function drawScene() {
  if (!scene) return;
  const flying = stage.notes.filter((n, i) => i >= stage.notes.length - 400 && n.kind === SAY && n.at <= stage.now && stage.now < n.until);
  scene.machines.forEach((m, n) => {
    const on = lanes.on[n];
    if (on !== m.on) {
      m.on = on;
      m.screen.setAttribute("fill", on ? "#2f2d28" : RED);
      m.text.setAttribute("fill", on ? YELLOW : "#fff");
      m.text.textContent = on ? (n ? `T${n}` : "Exchange") : "down";
    }
    m.lamps.forEach((lamp, i) => lamp.setAttribute("fill", on && (Math.floor(stage.now / 170) * 7 + i * 5) % 11 > 3 ? YELLOW : "#6b675c"));
  });
  const dots = [];
  scene.cables.forEach((c, n) => {
    if (!n) return;
    const pulled = isPulled(n);
    c.out += (pulled - c.out) * 0.22;
    if (Math.abs(pulled - c.out) < 0.004) c.out = pulled;
    const [sx, sy] = c.start;
    const ex = c.socket[0] - c.side * 9 * c.k - c.side * c.out * 74 * c.k;
    const ey = c.socket[1] + c.out * (scene.floor - 12 * c.k - c.socket[1]);
    const inner = [ex - c.side * 26 * c.k, ey];
    const reach = Math.abs(inner[0] - sx) * 0.42;
    const sag = 34 * c.k + c.out * 20 * c.k;
    const [a, b] = [[sx + c.side * reach, sy + sag], [inner[0] - c.side * reach, inner[1] + sag * (1 - c.out)]];
    c.line.setAttribute("d", `M${sx} ${sy}C${a} ${b} ${inner}`);
    c.plug.setAttribute("transform", `translate(${ex} ${ey}) scale(${c.side * c.k} ${c.k}) rotate(${c.out * 9})`);
    for (const note of flying) {
      if (note.from !== n && note.to !== n) continue;
      let p = (stage.now - note.at) / (note.until - note.at);
      if (note.fate === LOST && p > 0.5) continue;
      if (note.from === 0) p = 1 - p;
      const q = 1 - p;
      const point = (i) => q * q * q * c.start[i] + 3 * q * q * p * a[i] + 3 * q * p * p * b[i] + p * p * p * inner[i];
      dots.push(svg("circle", { cx: point(0), cy: point(1), r: 7.5 * c.k, fill: "#fff", stroke: note.fate >= LOST ? RED : INK, "stroke-width": 3 * c.k }));
    }
  });
  scene.pulses.replaceChildren(...dots);
}

// The cable is out from the moment someone pulls it until they put it back.
function isPulled(n) {
  let out = 0;
  for (const note of stage.notes) {
    if (note.at > stage.now) break;
    if (note.kind !== TROUBLE || note.from !== n) continue;
    const pulled = /pulled out for ([\d.]+) s/.exec(note.text);
    if (pulled) out = note.at + pulled[1] * 1000;
  }
  return out > stage.now ? 1 : 0;
}

// ---------- the levers: things to break ----------

function buildLevers() {
  const box = $("levers");
  box.replaceChildren();
  if (stage.story) {
    const b = box.appendChild(make("button", "", stage === hunt ? "Back to the live exchange" : "Open the exchange again"));
    b.style.setProperty("--x", "50%");
    b.onclick = () => (stage === hunt ? showTab("books") : reopen());
    return;
  }
  const lever = (className, at, text, fault) => {
    const b = box.appendChild(make("button", className, text));
    b.style.setProperty("--x", at);
    b.onclick = () => strike(fault);
  };
  const near = (at) => `clamp(var(--edge, 44px), ${at}%, calc(100% - var(--edge, 44px)))`;
  x.forEach((at, n) => {
    if (n) lever("cable", `${(at + x[0]) / 2}%`, "Pull the cable", { kind: "unplug", who: n, size: 8e9 });
    lever("machine", near(at), n ? `Crash T${n}` : "Crash the exchange", { kind: "crash", who: n, size: 3e9 });
  });
}

function strike(fault) {
  const s = stage;
  inTurn(async () => {
    s.plan.faults.push({ ...fault, at: ns(s.now) + 1000, dice: Math.floor(Math.random() * 2 ** 31) });
    s.plan.faults.sort((a, b) => a.at - b.at);
    await changed(s);
  });
  playing = true;
}

// The plan has changed, so the future has too. Everything up to now stays as it was.
async function changed(s) {
  s.text = planText(s.plan);
  s.end = s.now;
  await goTo(s, s.now);
  listFaults();
  setLink();
}

function listFaults() {
  const list = $("faults");
  list.replaceChildren();
  if (stage.story) return;
  if (!stage.plan.faults.length) return list.append(make("li", "", "Drag the slider to go back in time. Click a message to see it field by field."));
  list.append(make("li", "", "Undo:"));
  for (const f of stage.plan.faults.slice(-6)) {
    const b = make("button", "", `${f.kind === "unplug" ? `${nameOf(f.who)}'s cable` : `${nameOf(f.who).replace("The", "the")} crash`} at ${clock(f.at / 1e6)}`);
    b.onclick = () =>
      inTurn(async () => {
        home.plan.faults.splice(home.plan.faults.indexOf(f), 1);
        await changed(home);
      });
    list.append(make("li"));
    list.lastChild.append(b);
  }
}

// ---------- the clock ----------

$("play").onclick = () => {
  if (stage.story && stage.now >= stage.end) inTurn(() => goTo(stage, 0));
  playing = !playing;
};
$("speed").onclick = () => {
  speed = { 1: 2, 2: 5, 5: 1 }[speed];
  $("speed").textContent = `${speed}x`;
};
$("time").oninput = () => {
  playing = false;
  const s = stage;
  const wanted = (s.end * $("time").value) / 1000;
  s.wanted = wanted;
  inTurn(async () => {
    if (s.wanted === wanted) await goTo(s, wanted); // skip the ones that were overtaken while we were busy
  });
};

// ---------- the books ----------

const words = (status, done) =>
  ({ A: "no answer", 0: "waiting", 1: `${done} done`, 2: "all done", 4: done ? `${done}, ended` : "cancelled", 8: "refused", R: "refused", "-": "not here yet" })[status] ?? status;

let written = "";
function drawBooks(s) {
  if (!s.view || s === hunt) return;
  const news = JSON.stringify([s.view.nodes, Boolean(s.story)]);
  if (news === written) return;
  written = news;
  const [exchange, ...traders] = s.view.nodes;
  let total = 0, behind = 0;
  const tables = traders.map((t, i) => {
    const table = make("table");
    const head = table.createTHead().insertRow();
    for (const title of [`T${i + 1}'s orders`, `T${i + 1} says`, "Exchange says"]) head.append(make("th", "", title));
    const body = table.createTBody();
    if (!t.on) {
      const cell = body.insertRow().insertCell();
      cell.colSpan = 3;
      cell.textContent = `T${i + 1} is down. Its journal is safe on disk.`;
      return table;
    }
    total += t.count;
    const rows = t.orders.map(([id, side, qty, share, cents, mine, done, theirs, theirDone]) => ({ id, what: `${side ? "sell" : "buy"} ${qty} ${share}`, mine, done, theirs, theirDone, differs: exchange.on && (theirs === "-" ? mine !== "R" : mine !== theirs || done !== theirDone) }));
    behind += rows.filter((r) => r.differs).length;
    const show = [...rows.filter((r) => r.differs), ...rows.filter((r) => !r.differs).slice(-5)].slice(0, 6).sort((a, b) => b.id - a.id);
    for (const r of show) {
      const row = body.insertRow();
      if (r.differs) row.className = s.story ? "wrong" : "behind";
      for (const text of [`${r.id}: ${r.what}`, words(r.mine, r.done), exchange.on ? words(r.theirs, r.theirDone) : "down"]) row.insertCell().textContent = text;
    }
    return table;
  });
  $("ledgers").replaceChildren(...tables);
  $("sum").textContent = !exchange.on
    ? "The exchange is down. New orders wait at the traders."
    : behind
      ? `${total} orders. ${behind} still on the way, both sides agree on the rest.`
      : `${total} orders. Both sides agree on every one.`;
  $("close").textContent = s.story ? "Open the exchange again" : "Close the exchange and compare";
}

$("close").onclick = () => (home.story ? reopen() : closeUp());

function closeUp() {
  inTurn(async () => {
    const now = home.now;
    const done = await wholeStory(planText({ ...home.plan, storm: ns(Math.min(now, 3600e3)) }), 0, home.clients);
    home = stage = Object.assign(done, { now });
    playing = true;
    listFaults();
    redraw();
  });
}
function reopen() {
  inTurn(async () => {
    home = stage = newStage(newPlan());
    playing = true;
    listFaults();
    setLink();
    await goTo(home, 7000);
  });
}

// ---------- planting bugs ----------

const GROUPS = { "Crashes and the journal": "sends_before_disk", "Missing messages": "ignores_gap", "Sending again": "no_dup_flag", "Dead lines and clocks": "never_hangs_up", "The order book": "newest_first" };
let bugs = [];
const step = (text, className = "") => $("progress").appendChild(make("li", className, text));
const count = (n, what) => `${n} ${what}${n === 1 ? "" : "s"}`;

const bugList = lab("bugs").then((list) => {
  bugs = list;
  let group;
  list.forEach(([name, title], i) => {
    if (!i) return; // number 0 is "no bug"
    const start = Object.entries(GROUPS).find(([, first]) => first === name);
    if (start) group = $("bug").appendChild(Object.assign(make("optgroup"), { label: start[0] }));
    group.append(new Option(title, i));
  });
  $("bug").onchange();
  return list;
});
function forgetHunt() {
  $("progress").replaceChildren();
  $("fixed").hidden = true;
  if (hunt) hunt.told = true; // it may still be playing, and its ending doesn't belong to whatever comes next
}
$("bug").onchange = () => {
  $("story").textContent = bugs[$("bug").value]?.[2] ?? "";
  forgetHunt();
};

$("find").onclick = async () => {
  const bug = Number($("bug").value);
  $("find").disabled = $("bug").disabled = true;
  forgetHunt();
  const line = step("Storm 1");
  let seed = 1, found;
  for (;;) {
    found = await lab("search", seed, 10, bug);
    seed += found.ran;
    line.textContent = found.wrong ? `Storm ${found.seed} breaks it: ${found.wrong}.` : `Storm ${seed}, nothing yet`;
    if (found.wrong || seed > 5000) break;
  }
  if (found.wrong) {
    const next = step("Making the storm smaller");
    const small = await lab("shrink", found.seed, bug);
    const size = (p) => `${count(p.faults.length, "disaster")} and ${count(p.clients, "trader")}`;
    next.textContent = `That storm had ${size(small.before)}. ${count(small.tries, "try").replace("trys", "tries")} later: ${size(small.after)} ${small.after.faults.length + small.after.clients === 1 ? "is" : "are"} enough.`;
    await inTurn(async () => {
      hunt = stage = Object.assign(await wholeStory(small.after.text, bug, small.after.clients), { found: bug });
      playing = true;
      listFaults();
      redraw();
      setLink();
    });
  }
  $("find").disabled = $("bug").disabled = false;
};
$("fixed").onclick = () => {
  $("fixed").hidden = true;
  inTurn(async () => {
    hunt = stage = Object.assign(await wholeStory(hunt.text, 0, hunt.clients), { found: hunt.found });
    playing = true;
    redraw();
  });
};
function storyOver(s) {
  if (s !== hunt || s.told) return;
  s.told = true;
  if (s.story.wrong) {
    step(`Broken: ${s.story.wrong}.`, "bad");
    $("fixed").hidden = false;
  } else step("Without the mistake, the same disaster does no harm.");
}

function showTab(name) {
  for (const t of ["books", "bugs"]) {
    $(t).hidden = t !== name;
    $(`tab-${t}`).setAttribute("aria-selected", t === name);
  }
  const next = name === "bugs" && hunt ? hunt : home;
  if (next === stage) return;
  stage = next;
  playing = true;
  listFaults();
  setLink();
  inTurn(() => goTo(stage, stage.view ? stage.now : 7000));
}
$("tab-books").onclick = () => showTab("books");
$("tab-bugs").onclick = () => showTab("bugs");

// ---------- links ----------

// #plan opens the live exchange with that plan. #bug/plan shows the end of a hunt.
function setLink() {
  const link = stage === hunt ? `${bugs[hunt.found][0]}/${hunt.text}` : stage.plan?.faults.length ? stage.text : "";
  history.replaceState(null, "", link ? `#${link}` : location.pathname);
}
async function openLink() {
  const [, bug, text] = /^#(?:([a-z_]+)\/)?([\w.~-]+)$/.exec(location.hash) ?? [];
  if (!text || !(await live("open", text, 0))) return false;
  if (!bug) {
    home = stage = newStage(readPlan(text));
    await inTurn(() => goTo(home, Math.max(7000, (home.plan.faults[0]?.at ?? 0) / 1e6 - 1500)));
    return true;
  }
  const number = (await bugList).findIndex(([name]) => name === bug);
  if (number < 1) return false;
  $("bug").value = number;
  $("bug").onchange();
  hunt = Object.assign(await wholeStory(text, number, readPlan(text).clients), { found: number });
  showTab("bugs");
  return true;
}

// ---------- and go ----------

let width = 0;
new ResizeObserver(() => {
  if (Math.abs($("rows").clientWidth - width) < 2) return;
  width = $("rows").clientWidth;
  document.documentElement.style.setProperty("--rows", `${width}px`);
  if (stage.view) redraw();
}).observe($("rows"));

if (!(await openLink())) await inTurn(() => goTo(home, 7000));
listFaults();
for (let before = performance.now(); ; ) {
  const now = await new Promise(requestAnimationFrame);
  const passed = Math.min(now - before, 100);
  before = now;
  if (playing) await inTurn(() => move(stage, passed * speed));
  if (stage === home && !home.story && home.now > DAY) closeUp();
  draw();
}
