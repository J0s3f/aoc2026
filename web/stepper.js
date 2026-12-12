// Step-through debugger for the Seed7 solutions: runs the Seed7 interpreter (built to
// WebAssembly with the step tracer from ci/seed7-stepper) in a Web Worker and shows the
// recorded run: the current line, the call stack with the values of all parameters,
// local variables and results, and the program output up to that step.
//
// The tracer writes two files (format described in ci/seed7-stepper/s7step.c):
//  - a binary "skeleton" with one word per step, call and return of the whole run, so
//    the position and the call stack are known for every step;
//  - JSON events with the variable values, but only for a window of steps (WINDOW).
// Going to a step outside the window runs the program again, recording a new window
// around that step (and stopping after it). The program is deterministic, so the
// second run reaches the same steps in the same order.
"use strict";

window.Stepper = (() => {
  const MAX_STEPS = 5000000;   // steps recorded in the skeleton
  const WINDOW = 20000;        // steps with values recorded by the first run
  const REWINDOW = 6000;       // ... and by a run for another part of the program
  const WINDOW_BEFORE = 1500;  // when recording values around step k, start this far before k
  const SHOWN_FRAMES = 24;     // the tracer keeps values for the innermost frames only (s7step.c)
  const TAG_STEP = 0, TAG_RET = 1, TAG_EXC = 2, TAG_CALL = 3, TAG_POP = 4;

  const $ = id => document.getElementById(id);
  const esc = s => String(s).replace(/[&<>"]/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);

  // ---------- assets (loaded once) ----------

  let assets = null;
  function loadAssets() {
    if (!assets) {
      const wasm = fetch("s7/s7step.wasm").then(res => {
        if (!res.ok) throw new Error("s7step.wasm: HTTP " + res.status);
        return WebAssembly.compileStreaming
          ? WebAssembly.compileStreaming(res).catch(() => fetch("s7/s7step.wasm")
            .then(r => r.arrayBuffer()).then(b => WebAssembly.compile(b)))
          : res.arrayBuffer().then(b => WebAssembly.compile(b));
      });
      const lib = fetch("s7/lib.json").then(res => {
        if (!res.ok) throw new Error("lib.json: HTTP " + res.status);
        return res.json();
      });
      assets = Promise.all([wasm, lib]).then(([module, libFiles]) => ({ module, libFiles }));
      assets.catch(() => { assets = null; });
    }
    return assets;
  }

  const sourceCache = new Map();
  async function loadSources(day) {
    const files = {};
    for (const url of day.files) {
      if (!sourceCache.has(url)) {
        const res = await fetch(url);
        if (!res.ok) throw new Error(url + ": HTTP " + res.status);
        sourceCache.set(url, await res.text());
      }
      files[url.replace(/^src\//, "")] = sourceCache.get(url);
    }
    return files;
  }

  // ---------- running the interpreter ----------

  // The interpreter runs in a worker, so the page stays responsive. Workers get less of
  // the JavaScript engine's stack (about 500 KB in Chromium on Android); the interpreter
  // as linked for the page needs about 75 KB, but a deeply recursive solution can need
  // more. After a stack overflow in a worker, before the program wrote anything, it runs
  // on the page's own thread (in a hidden iframe) from then on, like the compiled
  // programs: there it has about 1 MB, but the page cannot react while it runs.
  // ?runner=page in the URL forces that.
  let runOnPage = new URLSearchParams(location.search).get("runner") === "page";
  const STACK_OVERFLOW = /call stack|too much recursion|stack overflow/i;

  function runInterpreter(job, handlers) {
    job = { ...job, script: new URL("s7/s7step.js", location.href).href };
    let current = null, stopped = false, wroteSomething = false;
    const relay = data => {
      if (stopped) return;
      if (data.type === "out" || data.type === "trace") wroteSomething = true;
      if (data.type === "fail" && !runOnPage && !wroteSomething && STACK_OVERFLOW.test(data.message)) {
        current.terminate();
        runOnPage = true;
        handlers.note?.("This browser gives background threads too little stack for the " +
          "interpreter, so it runs on the page itself: the page does not react until it is done.");
        current = startOnPage(job, relay);
        return;
      }
      handlers[data.type]?.(data);
    };
    current = runOnPage ? startOnPage(job, relay) : startWorker(job, relay);
    return { terminate() { stopped = true; current.terminate(); } };
  }

  function startWorker(job, relay) {
    const worker = new Worker("stepper-worker.js");
    worker.onmessage = ({ data }) => relay(data);
    worker.onerror = e => relay({ type: "fail", message: e.message || "worker error" });
    worker.postMessage(job);
    return worker;
  }

  const pageRuns = new Map();
  let pageRunId = 0;
  // called by the iframe (same origin)
  window.s7stepPageRun = id => pageRuns.get(id);

  function startOnPage(job, relay) {
    const id = ++pageRunId;
    pageRuns.set(id, { job, send: relay });
    const iframe = document.createElement("iframe");
    iframe.hidden = true;
    iframe.setAttribute("aria-hidden", "true");
    const worker = new URL("stepper-worker.js", location.href).href;
    iframe.srcdoc = `<!DOCTYPE html><meta charset="utf-8"><script src="${esc(worker)}"><\/script>` +
      `<script>{ const job = parent.s7stepPageRun(${id}); if (job) s7stepStart(job.job, job.send); }<\/script>`;
    // let the page paint its status before the interpreter blocks it
    setTimeout(() => document.body.append(iframe), 30);
    return {
      terminate() {
        pageRuns.delete(id);
        // later: this is often called from inside the iframe's own call (the trace event)
        setTimeout(() => iframe.remove(), 0);
      },
    };
  }

  // ---------- the recorded run ----------

  function parseEvents(jsonl) {
    const events = [];
    for (const line of jsonl.split("\n")) {
      if (line) events.push(JSON.parse(line));
    }
    return events;
  }

  class Run {
    constructor(jsonl, bin) {
      this.files = new Map();     // id -> { path, name, lines }
      this.funcs = [];            // id -> { name, f, l, vars }
      this.exceptions = new Map(); // step -> name
      this.end = null;
      for (const e of parseEvents(jsonl)) this.addMeta(e);
      this.buildSkeleton(new Uint32Array(bin));
      this.window = null;
      this.addWindow(jsonl);
    }

    addMeta(e) {
      if (e.t === "file") {
        const name = e.path.replace(/^\/work\//, "");
        this.files.set(e.id, { path: e.path, name, lines: e.src.replace(/\n$/, "").split("\n") });
      } else if (e.t === "fn") {
        this.funcs[e.id] = e;
      } else if (e.t === "x") {
        this.exceptions.set(e.n, e.x);
      } else if (e.t === "end") {
        this.end = e;
      }
    }

    buildSkeleton(words) {
      let numSteps = 0, numCalls = 0;
      for (let i = 0; i < words.length; i++) {
        const tag = words[i] >>> 29;
        if (tag <= TAG_EXC) numSteps++;
        else if (tag === TAG_CALL) numCalls++;
      }
      this.numSteps = numSteps;
      this.stepWord = new Uint32Array(numSteps);   // file << 20 | line, tag in the top bits
      this.stepFrame = new Int32Array(numSteps);   // innermost frame at that step
      this.frameFunc = new Int32Array(numCalls);
      this.frameParent = new Int32Array(numCalls);
      this.frameDepth = new Int32Array(numCalls);
      let step = 0, frames = 0, cur = -1;
      for (let i = 0; i < words.length; i++) {
        const w = words[i], tag = w >>> 29;
        if (tag <= TAG_EXC) {
          this.stepWord[step] = w;
          this.stepFrame[step++] = cur;
        } else if (tag === TAG_CALL) {
          this.frameFunc[frames] = w & 0x1FFFFFFF;
          this.frameParent[frames] = cur;
          this.frameDepth[frames] = cur < 0 ? 0 : this.frameDepth[cur] + 1;
          cur = frames++;
        } else if (tag === TAG_POP) {
          cur = cur < 0 ? -1 : this.frameParent[cur];
        }
      }
    }

    tag(k) { return this.stepWord[k] >>> 29; }
    file(k) { return (this.stepWord[k] >>> 20) & 0x1FF; }
    line(k) { return this.stepWord[k] & 0xFFFFF; }
    depth(k) { const f = this.stepFrame[k]; return f < 0 ? -1 : this.frameDepth[f]; }

    // frames from outermost (index 0) to innermost
    stack(k) {
      const frames = [];
      for (let f = this.stepFrame[k]; f >= 0; f = this.frameParent[f]) frames.push(f);
      return frames.reverse();
    }

    // Variable values of one window of steps.
    addWindow(jsonl) {
      const events = parseEvents(jsonl);
      const end = events.find(e => e.t === "end");
      const win = {
        from: end ? end.from : 0,
        to: end ? Math.min(end.to, end.steps) : 0,
        values: new Map(),   // frame -> [var -> [[step, value], ...]]
        returns: new Map(),  // step -> value
      };
      for (const e of events) {
        if (e.t !== "s") continue;
        if (e.n >= this.numSteps) break;
        const stack = this.stack(e.n);
        for (const [depthIdx, varIdx, raw] of e.c) {
          const frame = stack[depthIdx];
          if (frame === undefined) continue;
          let vars = win.values.get(frame);
          if (!vars) win.values.set(frame, vars = []);
          const changes = vars[varIdx] || (vars[varIdx] = []);
          let value = raw;
          if (Array.isArray(raw) && raw[0] === "d") {
            value = applyDiff(changes.length ? changes[changes.length - 1][1] : null, raw);
          }
          changes.push([e.n, value]);
        }
        if ("rv" in e) win.returns.set(e.n, e.rv);
      }
      this.window = win;
    }

    hasValues(k) {
      return this.window && k >= this.window.from && k < this.window.to;
    }

    // value of variable varIdx of frame at step k (undefined: not recorded)
    value(frame, varIdx, k) {
      const changes = this.window.values.get(frame)?.[varIdx];
      if (!changes) return undefined;
      let lo = 0, hi = changes.length - 1, found = -1;
      while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        if (changes[mid][0] <= k) { found = mid; lo = mid + 1; } else hi = mid - 1;
      }
      return found < 0 ? undefined : changes[found][1];
    }
  }

  function applyDiff(old, [, length, changes]) {
    if (!Array.isArray(old) || (old[0] !== "a" && old[0] !== "h")) return ["?", "?"];
    const isArray = old[0] === "a";
    const elems = (isArray ? old[3] : old[2]).slice(0, length);
    for (const [pos, v] of changes) elems[pos] = v;
    return isArray ? ["a", old[1], length, elems] : ["h", length, elems];
  }

  // ---------- rendering values ----------

  const isScalar = v => v === null || typeof v === "number" ||
    (Array.isArray(v) && "IscefS?~".includes(v[0]) && v[0] !== "S");

  function scalarText(v) {
    if (v === null || v === undefined) return '<span class="opacity-50">—</span>';
    if (typeof v === "number") return `<span class="text-info">${v}</span>`;
    switch (v[0]) {
      case "I": return `<span class="text-info">${esc(v[1])}</span>`;
      case "f": return `<span class="text-info">${esc(v[1])}</span>`;
      case "s": return `<span class="text-success">"${esc(v[1])}${v.length > 2 ? `…</span><span class="opacity-50"> (${v[2]} chars)` : ""}"</span>`;
      case "c": return `<span class="text-success">'${esc(v[1])}'</span>`;
      case "e": return `<span class="text-secondary">${esc(v[1])}</span>`;
      case "~": return '<span class="opacity-50">…</span>';
      default: return `<span class="opacity-50">${esc(v[1] ?? "?")}</span>`;
    }
  }

  function renderValue(v, depth = 0) {
    if (isScalar(v)) return scalarText(v);
    switch (v[0]) {
      case "a": return renderArray(v, depth);
      case "h": return renderHash(v, depth);
      case "r": return renderStruct(v, depth);
      case "S": {
        const more = v[2] > v[1].length ? ` <span class="opacity-50">… ${v[2] - v[1].length} more</span>` : "";
        return `{${v[1].map(e => scalarText(e)).join(", ")}${more}}`;
      }
      case "p": return `<span class="opacity-50">→</span> ${renderValue(v[2], depth + 1)}`;
      default: return scalarText(v);
    }
  }

  const more = (shown, total) => total > shown
    ? `<div class="opacity-50">… ${total - shown} more (only the first ${shown} are recorded)</div>` : "";

  function renderArray([, min, len, elems], depth) {
    if (len === 0) return '<span class="opacity-50">empty array</span>';
    const strings = elems.every(e => Array.isArray(e) && e[0] === "s");
    if (strings && elems.length > 1) {
      // array of strings (puzzle input lines, grids): one row each, no quotes
      const rows = elems.map((e, i) =>
        `<tr><td class="pr-2 text-right opacity-50">${min + i}</td><td class="whitespace-pre">${esc(e[1])}${e.length > 2 ? "…" : ""}</td></tr>`);
      return `<div class="max-h-64 overflow-auto"><table class="font-mono">${rows.join("")}</table>${more(elems.length, len)}</div>`;
    }
    if (elems.every(isScalar)) {
      const cells = elems.map((e, i) =>
        `<span class="inline-flex flex-col items-center rounded border border-base-300 px-1">` +
        `<span class="text-[0.6rem] opacity-50">${min + i}</span><span>${scalarText(e)}</span></span>`);
      return `<div class="flex max-h-48 flex-wrap gap-0.5 overflow-auto">${cells.join("")}</div>${more(elems.length, len)}`;
    }
    const rows = elems.map((e, i) =>
      `<tr><td class="pr-2 align-top text-right opacity-50">${min + i}</td><td>${renderValue(e, depth + 1)}</td></tr>`);
    return `<div class="max-h-80 overflow-auto"><table>${rows.join("")}</table>${more(elems.length, len)}</div>`;
  }

  function renderHash([, size, entries], depth) {
    if (size === 0) return '<span class="opacity-50">empty hash</span>';
    const rows = entries.map(([k, d]) =>
      `<tr><td class="pr-2 align-top">${renderValue(k, depth + 1)}</td><td class="pr-1 align-top opacity-50">↦</td><td>${renderValue(d, depth + 1)}</td></tr>`);
    return `<div class="max-h-80 overflow-auto"><table>${rows.join("")}</table>${more(entries.length, size)}</div>`;
  }

  function renderStruct([, type, fields], depth) {
    const rows = fields.map(([name, value]) =>
      `<tr><td class="pr-2 align-top opacity-70">${esc(name)}</td><td>${renderValue(value, depth + 1)}</td></tr>`);
    const caption = type && !/^TEST_\d+$/.test(type) ? `<div class="text-[0.65rem] opacity-50">${esc(type)}</div>` : "";
    return `<div class="inline-block rounded border border-base-300 px-1">${caption}<table>${rows.join("")}</table></div>`;
  }

  // ---------- Seed7 syntax highlighting ----------

  const KEYWORDS = new Set(("const var func proc result local begin end if then elsif else while do for " +
    "range to downto repeat until case when otherwise return in inout ref is include array hash set of " +
    "struct new times key exception catch raise and or not div rem mod mdiv step noop sub interface " +
    "enum type value syntax system forward attr").split(" "));
  const TYPES = new Set(("integer string char boolean float bigInteger bitset void file text " +
    "TRUE FALSE").split(" "));

  function highlight(lines) {
    let inComment = false;
    return lines.map(line => {
      let out = "", i = 0;
      while (i < line.length) {
        if (inComment) {
          const endPos = line.indexOf("*)", i);
          const stop = endPos < 0 ? line.length : endPos + 2;
          out += `<span class="opacity-50 italic">${esc(line.slice(i, stop))}</span>`;
          i = stop;
          if (endPos >= 0) inComment = false;
          continue;
        }
        const rest = line.slice(i);
        let m;
        if (rest.startsWith("(*")) { inComment = true; continue; }
        if (rest[0] === "#") { out += `<span class="opacity-50 italic">${esc(rest)}</span>`; break; }
        if ((m = /^"(?:[^"\\]|\\.)*"?/.exec(rest)) || (m = /^'(?:[^'\\]|\\.)'/.exec(rest))) {
          out += `<span class="text-success">${esc(m[0])}</span>`;
        } else if ((m = /^\d+(?:\.\d+)?(?:_)?/.exec(rest))) {
          out += `<span class="text-info">${esc(m[0])}</span>`;
        } else if ((m = /^[A-Za-z_][A-Za-z0-9_]*/.exec(rest))) {
          out += KEYWORDS.has(m[0]) ? `<span class="font-semibold text-primary">${m[0]}</span>`
            : TYPES.has(m[0]) ? `<span class="text-secondary">${m[0]}</span>` : m[0];
        } else {
          m = [rest[0]];
          out += esc(m[0]);
        }
        i += m[0].length;
      }
      return out;
    });
  }

  // ---------- the debugger view ----------

  let run = null;          // the recorded Run
  let output = [];         // [{ text, step, err }]
  let k = 0;               // current step
  let shownFile = null;    // file id shown in the code view
  let codeLines = [];      // line elements of the shown file
  const breakpoints = new Set();   // "file:line"
  let windowWorker = null;
  let pendingWindowStep = null;
  let mainWorker = null;
  let ui = null;           // callbacks into the page: status, part

  function showStatus(text) { $("dbgStatus").textContent = text; }

  function renderFileTabs() {
    const tabs = $("dbgFiles");
    tabs.innerHTML = "";
    if (run.files.size < 2) return;
    for (const [id, f] of run.files) {
      const tab = document.createElement("button");
      tab.type = "button";
      tab.className = "tab" + (id === shownFile ? " tab-active" : "");
      tab.textContent = f.name;
      tab.addEventListener("click", () => { showFile(id); markLines(); });
      tabs.append(tab);
    }
  }

  function showFile(id) {
    if (id === shownFile || !run.files.has(id)) return;
    shownFile = id;
    const file = run.files.get(id);
    const html = highlight(file.lines);
    const code = $("dbgCode");
    code.innerHTML = html.map((h, i) =>
      `<div class="dbg-line flex" data-line="${i + 1}">` +
      `<span class="dbg-gutter flex w-16 shrink-0 cursor-pointer select-none pr-2" title="Toggle breakpoint">` +
      `<span class="dbg-mark w-5 text-center"></span><span class="dbg-num flex-1 text-right opacity-50">${i + 1}</span></span>` +
      `<span class="whitespace-pre pr-4">${h || " "}</span></div>`).join("");
    codeLines = [...code.children];
    for (const bp of breakpoints) {
      const [f, l] = bp.split(":").map(Number);
      if (f === id) codeLines[l - 1]?.classList.add("dbg-bp");
    }
    renderFileTabs();
  }

  function markLines() {
    for (const el of $("dbgCode").querySelectorAll(".dbg-cur, .dbg-prev")) {
      el.classList.remove("dbg-cur", "dbg-prev", "bg-warning/30", "bg-error/30", "bg-base-300/60");
    }
    if (k > 0 && run.file(k - 1) === shownFile) {
      codeLines[run.line(k - 1) - 1]?.classList.add("dbg-prev", "bg-base-300/60");
    }
    if (run.file(k) === shownFile) {
      const el = codeLines[run.line(k) - 1];
      if (el) {
        el.classList.remove("dbg-prev", "bg-base-300/60");
        el.classList.add("dbg-cur", run.tag(k) === TAG_EXC ? "bg-error/30" : "bg-warning/30");
        const box = $("dbgCode");
        const top = el.offsetTop - box.offsetTop;
        if (top < box.scrollTop + 20 || top > box.scrollTop + box.clientHeight - 40) {
          box.scrollTop = top - box.clientHeight / 3;
        }
      }
    }
  }

  function renderFrames() {
    const stack = run.stack(k);
    const withValues = run.hasValues(k);
    const parts = [];
    const tag = run.tag(k);
    if (tag === TAG_EXC) {
      parts.push(`<div class="alert alert-error alert-soft py-2">Exception ${esc(run.exceptions.get(k) || "")} leaves this function</div>`);
    }
    for (let i = stack.length - 1; i >= 0; i--) {
      const frame = stack[i];
      const fn = run.funcs[run.frameFunc[frame]] || { name: "?", vars: [] };
      const inner = i === stack.length - 1;
      const fileName = run.files.get(fn.f)?.name || "";
      let body = "";
      if (stack.length - i > SHOWN_FRAMES) {
        if (i === stack.length - 1 - SHOWN_FRAMES) {
          parts.push(`<div class="text-sm opacity-60">… ${i + 1} more outer calls (values are recorded for the innermost ${SHOWN_FRAMES} only):
            ${stack.slice(0, i + 1).reverse().slice(0, 12).map(f => esc(run.funcs[run.frameFunc[f]]?.name || "?")).join(" ← ")}${i + 1 > 12 ? " ← …" : ""}</div>`);
        }
        continue;
      }
      if (!withValues) {
        body = `<div class="text-sm opacity-60">values not loaded</div>`;
      } else {
        const prevStack = k > run.window.from ? run.stack(k - 1) : [];
        const rows = fn.vars.map(([name, kind], v) => {
          const value = run.value(frame, v, k);
          const changed = prevStack.includes(frame) && value !== run.value(frame, v, k - 1);
          const kindLabel = kind === "local" ? "" : `<span class="badge badge-ghost badge-xs ml-1" title="${
            { in: "parameter", inout: "in out parameter: changes go to the caller's variable", result: "the function result" }[kind] || ""}">${
            kind === "inout" ? "in out" : kind === "in" ? "param" : kind}</span>`;
          return `<tr class="${changed ? "bg-warning/20" : ""}"><td class="w-1 whitespace-nowrap pr-3 align-top font-semibold">${esc(name)}${kindLabel}</td>` +
            `<td class="font-mono">${value === undefined ? '<span class="opacity-50">?</span>' : renderValue(value)}</td></tr>`;
        });
        body = rows.length ? `<table class="w-full text-xs">${rows.join("")}</table>`
          : `<div class="text-sm opacity-60">no parameters or local variables</div>`;
        if (inner && tag === TAG_RET) {
          const rv = run.window.returns.get(k);
          body += `<div class="mt-1 text-sm"><span class="badge badge-success badge-sm">returns</span> <span class="font-mono text-xs">${rv === null || rv === undefined ? "(nothing)" : renderValue(rv)}</span></div>`;
        }
      }
      parts.push(`<div class="rounded-box border ${inner ? "border-primary" : "border-base-300"} p-2">
        <div class="mb-1 flex items-baseline justify-between gap-2"><span class="font-mono font-bold">${esc(fn.name)}</span>
        <span class="text-xs opacity-50">${esc(fileName)}:${fn.l}</span></div>${body}</div>`);
    }
    if (!stack.length) parts.push(`<div class="text-sm opacity-60">not inside a function of the solution</div>`);
    $("dbgFrames").innerHTML = parts.join("");
  }

  function renderOutput() {
    let n = 0;
    while (n < output.length && output[n].step <= k) n++;
    const pre = $("dbgOutput");
    pre.textContent = output.slice(0, n).map(o => o.text).join("\n");
    pre.scrollTop = pre.scrollHeight;
  }

  function render() {
    if (!run || run.numSteps === 0) return;
    k = Math.max(0, Math.min(k, run.numSteps - 1));
    if (run.file(k) !== shownFile) showFile(run.file(k));
    markLines();
    renderFrames();
    renderOutput();
    $("dbgSlider").value = String(k);
    const kind = run.tag(k) === TAG_RET ? " (return)" : run.tag(k) === TAG_EXC ? " (exception)" : "";
    $("dbgStep").textContent = `Step ${(k + 1).toLocaleString()} of ${run.numSteps.toLocaleString()}${kind} · line ${run.line(k)}`;
    if (!run.hasValues(k)) requestWindow(k);
  }

  function goTo(step) {
    if (!run) return;
    k = Math.max(0, Math.min(step, run.numSteps - 1));
    render();
  }

  // ---------- navigation ----------

  const nav = {
    first: () => goTo(0),
    last: () => goTo(run.numSteps - 1),
    back: () => goTo(k - 1),
    next: () => goTo(k + 1),
    over() {
      const d = run.depth(k);
      for (let s = k + 1; s < run.numSteps; s++) if (run.depth(s) <= d) return goTo(s);
      goTo(run.numSteps - 1);
    },
    backOver() {
      const d = run.depth(k);
      for (let s = k - 1; s >= 0; s--) if (run.depth(s) <= d) return goTo(s);
      goTo(0);
    },
    out() {
      const d = run.depth(k);
      for (let s = k + 1; s < run.numSteps; s++) if (run.depth(s) < d) return goTo(s);
      goTo(run.numSteps - 1);
    },
    continue() {
      if (!breakpoints.size) return nav.last();
      for (let s = k + 1; s < run.numSteps; s++) {
        if (run.tag(s) === TAG_STEP && breakpoints.has(run.file(s) + ":" + run.line(s))) return goTo(s);
      }
      goTo(run.numSteps - 1);
    },
    reverse() {
      if (!breakpoints.size) return nav.first();
      for (let s = k - 1; s >= 0; s--) {
        if (run.tag(s) === TAG_STEP && breakpoints.has(run.file(s) + ":" + run.line(s))) return goTo(s);
      }
      goTo(0);
    },
  };

  // ---------- loading another window of values ----------

  let job = null;   // the job of the main run, reused for window runs

  function requestWindow(step) {
    if (pendingWindowStep !== null && step >= pendingWindowStep - WINDOW_BEFORE &&
        step < pendingWindowStep - WINDOW_BEFORE + REWINDOW) return;
    pendingWindowStep = step;
    clearTimeout(requestWindow.timer);
    // wait until the slider rests, so dragging it does not start a run per position
    requestWindow.timer = setTimeout(() => loadWindow(step), 150);
  }

  function loadWindow(step) {
    windowWorker?.terminate();
    const from = Math.max(0, step - WINDOW_BEFORE);
    showStatus(`Running the program again to record the values of steps ${(from + 1).toLocaleString()}–${(from + REWINDOW).toLocaleString()}…`);
    $("dbgLoading").classList.remove("hidden");
    const started = performance.now();
    const worker = runInterpreter({ ...job, winFrom: from, winCount: REWINDOW, stopAfterWindow: true }, {
      note: showStatus,
      trace({ jsonl }) {
        worker.terminate();
        if (worker !== windowWorker) return;
        windowWorker = null;
        pendingWindowStep = null;
        $("dbgLoading").classList.add("hidden");
        run.addWindow(jsonl);
        showStatus(windowStatus() + ` (recorded in ${((performance.now() - started) / 1000).toFixed(1)} s)`);
        render();
      },
      fail({ message }) {
        worker.terminate();
        if (worker !== windowWorker) return;
        windowWorker = null;
        $("dbgLoading").classList.add("hidden");
        showStatus("Could not record the values: " + message);
      },
    });
    windowWorker = worker;
  }

  function windowStatus() {
    const w = run.window;
    return `Values recorded for steps ${(w.from + 1).toLocaleString()}–${w.to.toLocaleString()}; other steps are recorded again when you go there.`;
  }

  // ---------- start ----------

  function stop() {
    mainWorker?.terminate();
    windowWorker?.terminate();
    mainWorker = windowWorker = null;
    pendingWindowStep = null;
  }

  // ui: { onStatus(text, isError), onPart(n, value), onDone(message, isError), onLog(text) }
  async function start(day, input, callbacks) {
    stop();
    ui = callbacks;
    run = null;
    output = [];
    k = 0;
    shownFile = null;
    $("dbg").classList.add("hidden");
    ui.onStatus("Loading the Seed7 interpreter…");
    let loaded;
    try {
      const [a, files] = await Promise.all([loadAssets(), loadSources(day)]);
      loaded = { ...a, files };
    } catch (e) {
      ui.onDone("Could not load the interpreter: " + e.message, true);
      return;
    }
    job = {
      module: loaded.module, lib: loaded.libFiles, files: loaded.files,
      main: day.main, input, maxSteps: MAX_STEPS,
    };
    ui.onStatus(`Running day ${day.day} in the interpreter, recording every step…`);
    const started = performance.now();
    let traced = false;
    const worker = runInterpreter({ ...job, winFrom: 0, winCount: WINDOW, stopAfterWindow: false }, {
      note: text => ui.onStatus(text),
      out({ text, step, err }) {
        output.push({ text, step, err });
        ui.onLog(text);
        const m = !err && /^Part\s+([12])\s*:\s*(.*)$/.exec(text.trim());
        if (m) ui.onPart(m[1], m[2]);
        if (run) renderOutput();
      },
      trace({ jsonl, bin }) {
        traced = true;
        try {
          run = new Run(jsonl, bin);
        } catch (e) {
          ui.onDone("Could not read the recorded steps: " + e.message, true);
          return;
        }
        if (run.numSteps === 0) {
          ui.onStatus("The program finished without executing a line of the solution.");
          return;
        }
        $("dbg").classList.remove("hidden");
        $("dbgSlider").max = String(run.numSteps - 1);
        const secs = ((performance.now() - started) / 1000).toFixed(1);
        showStatus((run.end?.limit
          ? `Recorded the first ${run.numSteps.toLocaleString()} steps (the limit) in ${secs} s; the program keeps running for the answers. `
          : `Recorded ${run.numSteps.toLocaleString()} steps in ${secs} s. `) + windowStatus());
        render();
        $("dbg").scrollIntoView({ behavior: "smooth", block: "start" });
      },
      exit({ code }) {
        worker.terminate();
        mainWorker = null;
        const secs = ((performance.now() - started) / 1000).toFixed(1);
        if (code === 0) ui.onDone(`Done in ${secs} s (interpreted, with recording).` + (traced ? "" : " No steps were recorded."), false);
        else ui.onDone(`Program exited with code ${code}.`, true);
      },
      fail({ message }) {
        worker.terminate();
        mainWorker = null;
        ui.onLog(message);
        ui.onDone("The program failed: " + message, true);
      },
    });
    mainWorker = worker;
  }

  // ---------- wiring ----------

  function init() {
    const buttons = {
      dbgFirst: nav.first, dbgReverse: nav.reverse, dbgBackOver: nav.backOver, dbgBack: nav.back,
      dbgNext: nav.next, dbgOver: nav.over, dbgOut: nav.out, dbgContinue: nav.continue, dbgLast: nav.last,
    };
    for (const [id, fn] of Object.entries(buttons)) $(id).addEventListener("click", () => run && fn());
    $("dbgSlider").addEventListener("input", e => goTo(Number(e.target.value)));
    $("dbgCode").addEventListener("click", e => {
      const gutter = e.target.closest(".dbg-gutter");
      if (!gutter || shownFile === null) return;
      const lineEl = gutter.parentElement;
      const key = shownFile + ":" + lineEl.dataset.line;
      if (breakpoints.has(key)) breakpoints.delete(key); else breakpoints.add(key);
      lineEl.classList.toggle("dbg-bp", breakpoints.has(key));
    });
    document.addEventListener("keydown", e => {
      if (!run || $("dbg").classList.contains("hidden")) return;
      if (e.target.closest("input, textarea, select") && e.target.type !== "range") return;
      const keys = {
        ArrowRight: e.shiftKey ? nav.over : nav.next,
        ArrowLeft: e.shiftKey ? nav.backOver : nav.back,
        ArrowUp: nav.out,
        Home: nav.first, End: nav.last,
        F8: e.shiftKey ? nav.reverse : nav.continue,
      };
      const fn = keys[e.key];
      if (fn) { e.preventDefault(); fn(); }
    });
  }

  return { start, stop, init };
})();
