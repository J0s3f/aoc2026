// Runs the Seed7 interpreter (s7.js, built with Emscripten and the step tracer from
// ci/seed7-stepper) once. The page normally loads this file as a worker and creates a new
// one for every run: the interpreter shuts its runtime down when the program ends
// (EXIT_RUNTIME). Where a worker's stack is too small for the interpreter (Chromium gives
// worker threads about 500 KB, and parsing the Seed7 library alone needs about 400 KB of
// it), the page loads this file in a hidden iframe instead and calls s7stepStart directly.
//
// Job:  { module: WebAssembly.Module (compiled s7.wasm), script: URL of s7.js,
//         lib: { "seed7_05.s7i": text, ... }, files: { "solutions/day01.sd7": text,
//         "lib/aoc.s7i": text, ... }, main: "solutions/day01.sd7", input: text,
//         maxSteps, winFrom, winCount, stopAfterWindow }
// Sent: { type: "out", text, step }   a line the program wrote; step = number of steps
//                                     executed when it was written
//       { type: "trace", jsonl: string, bin: ArrayBuffer }   tracing finished
//       { type: "exit", code }  /  { type: "fail", message }
"use strict";

function s7stepStart(job, send) {
  const inWorker = typeof importScripts === "function";
  const scope = inWorker ? self : window;
  const trace = "/trace.jsonl";
  const stepCount = () =>
    (typeof Module._s7step_count === "function" ? Module._s7step_count() : 0);

  const settings = {
    arguments: [
      "-q", "-l", "/seed7/lib",
      "-y", `${job.maxSteps}:${trace}`, "-Y", "/work/",
      "-W", `${job.winFrom}:${job.winCount}${job.stopAfterWindow ? ":stop" : ""}`,
      job.main, "input.txt",
    ],
    print: text => send({ type: "out", text, step: stepCount() }),
    printErr: text => send({ type: "out", text, step: stepCount(), err: true }),
    instantiateWasm(imports, done) {
      WebAssembly.instantiate(job.module, imports).then(instance => done(instance),
        e => send({ type: "fail", message: "could not start the interpreter: " + e }));
      return {};
    },
    preRun: [() => {
      FS.mkdirTree("/seed7/lib");
      for (const [name, text] of Object.entries(job.lib)) FS.writeFile("/seed7/lib/" + name, text);
      for (const [path, text] of Object.entries(job.files)) {
        const dir = "/work/" + path.split("/").slice(0, -1).join("/");
        FS.mkdirTree(dir);
        FS.writeFile("/work/" + path, text);
      }
      FS.writeFile("/work/input.txt", job.input);
      FS.chdir("/work");
    }],
    s7stepDone() {
      let jsonl = "", bin = new ArrayBuffer(0);
      try {
        jsonl = FS.readFile(trace, { encoding: "utf8" });
        bin = FS.readFile(trace + ".bin").slice().buffer;
      } catch (e) {
        send({ type: "fail", message: "no trace was written: " + e });
        return;
      }
      send({ type: "trace", jsonl, bin }, [bin]);
    },
    onExit: code => send({ type: "exit", code }),
    onAbort: what => send({ type: "fail", message: "aborted: " + what }),
  };
  scope.addEventListener("error", e => send({ type: "fail", message: String(e.message || e) }));
  scope.addEventListener("unhandledrejection", e => send({ type: "fail", message: String(e.reason) }));

  if (inWorker) {
    // s7's pre-js reads the arguments from the <script src> and replaces Module when
    // `document` exists, so `document` is only defined after s7.js has been loaded.
    self.Module = settings;
    try {
      importScripts(job.script);
    } catch (e) {
      send({ type: "fail", message: "could not load the interpreter: " + e });
      return;
    }
    // setupFiles() in s7 sets QUERY_STRING from the last <script> when there is no node.
    self.document = { getElementsByTagName: () => [{ src: job.script }] };
  } else {
    // In a page `document` exists from the start: keep these settings when the pre-js
    // (`var Module = {...}`) or the Emscripten glue assign Module.
    Object.defineProperty(window, "Module", { configurable: true, get: () => settings, set() {} });
    const script = document.createElement("script");
    script.src = job.script;
    script.onerror = () => send({ type: "fail", message: "could not load the interpreter" });
    document.head.append(script);
  }
}

if (typeof importScripts === "function") {
  self.onmessage = ({ data: job }) =>
    s7stepStart(job, (msg, transfer) => self.postMessage(msg, transfer || []));
}
