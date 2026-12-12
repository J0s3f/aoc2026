#!/usr/bin/env python3
"""Compile every solutions/dayNN.sd7 to WebAssembly and assemble the GitHub Pages site.

Needs a Seed7 tree built with Emscripten (src/mk_emccl.mak, then `make s7c`) with the step
tracer from ci/seed7-stepper applied (ci/build-seed7.sh does both), emcc on PATH, node, and
`npm ci` run in web/ (Tailwind CSS + daisyUI for the page). Usage:

  python3 web/build.py --seed7 ~/seed7-emcc [--out _site]
  python3 web/build.py --page-only            # just the page + CSS, to work on the design

For each day it runs the Seed7 compiler (s7c.js, itself running under node), copies
dayNN.js/.wasm into <out>/wasm/, then runs the compiled program under node against
data/examples/dayNN.txt and compares the result with data/answers/dayNN.json, so a
broken wasm build fails CI instead of silently landing on the page.

For the step-through debugger it also copies the Seed7 interpreter (bin/s7step.js + .wasm,
linked for the page by ci/build-seed7.sh), the library files the solutions include
(s7/lib.json) and the sources (src/), and runs every day once in that interpreter with step
tracing under node, checking the answers again and that the trace is complete.

The days are compiled with `s7c -c web` (bin/cc_conf_web.prop, also from ci/build-seed7.sh):
linked with -O3, without debug info and ASYNCIFY, which only keyboard/graphics input needs.
"""

import argparse
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOLUTIONS = ROOT / "solutions"
EXAMPLES = ROOT / "data" / "examples"
ANSWERS = ROOT / "data" / "answers"
WEB = ROOT / "web"
LIB = ROOT / "lib"
PART_RE = re.compile(r"^Part\s+([12])\s*:\s*(.*)$")
INCLUDE_RE = re.compile(r'\binclude\s+"([^"]+)"')
NODE = ["node", "--stack-size=8192"]
TRACE_STACK_KB = 250


def compile_day(seed7: Path, src: Path, out_dir: Path) -> None:
    # -c web: bin/cc_conf_web.prop, link flags for the page (see ci/build-seed7.sh)
    subprocess.run(
        [*NODE, str(seed7 / "bin" / "s7c.js"),
         "-l", str(seed7 / "lib"), "-b", str(seed7 / "bin"), "-c", "web",
         "-O2", src.relative_to(ROOT).as_posix()],
        cwd=ROOT, check=True,
    )
    # s7c writes dayNN.js + dayNN.wasm (+ .wasm.map) next to the source
    produced = [p for p in src.parent.glob(src.stem + ".*") if p.suffix != ".sd7"]
    if not any(p.suffix == ".js" for p in produced):
        sys.exit(f"error: s7c produced no {src.stem}.js for {src}")
    for p in produced:
        if p.suffix in (".js", ".wasm"):
            shutil.copy2(p, out_dir / p.name)
        p.unlink()


def check_emcc_env(seed7: Path) -> None:
    """s7c runs emcc from the PATH saved in bin/emcc_env.ini when Seed7 was built.
    If that emsdk has moved (e.g. a Seed7 build restored from a cache), every compile
    fails with just "The shell command returned -1", so say what is wrong up front."""
    env_file = seed7 / "bin" / "emcc_env.ini"
    if not env_file.exists():
        return
    saved = dict(line.split("=", 1) for line in env_file.read_text().splitlines() if "=" in line)
    emcc_dirs = [d for d in saved.get("PATH", "").split(":") if d and (Path(d) / "emcc").exists()]
    if not emcc_dirs:
        sys.exit(f"error: {seed7} was built with emsdk at {saved.get('EMSDK', '?')}, but no emcc "
                 f"is in the PATH saved in {env_file}; reinstall emsdk at that path or rebuild Seed7")


def smoke_test(js: Path, day: str) -> list[str]:
    """Run the wasm build under node against the example; return a list of problems."""
    example = EXAMPLES / f"day{day}.txt"
    if not example.exists() or example.stat().st_size == 0:
        return []
    proc = subprocess.run(
        [*NODE, str(js), example.relative_to(ROOT).as_posix()],
        cwd=ROOT, capture_output=True, text=True,
    )
    return check_parts(proc, day)


def check_parts(proc: subprocess.CompletedProcess, day: str) -> list[str]:
    """Compare the "Part N: answer" lines of a run with data/answers/dayNN.json."""
    parts = {m.group(1): m.group(2).strip()
             for line in proc.stdout.splitlines() if (m := PART_RE.match(line.strip()))}
    answers_file = ANSWERS / f"day{day}.json"
    expected = json.loads(answers_file.read_text()) if answers_file.exists() else {}
    problems = []
    for n in ("1", "2"):
        want, got = expected.get(f"part{n}_example"), parts.get(n)
        if got is None:
            problems.append(f"day {day} part {n}: no output (stderr: {proc.stderr.strip()[:300]})")
        elif want is not None and got != "?" and str(want) != got:
            problems.append(f"day {day} part {n}: wasm build printed {got!r}, expected {want!r}")
    return problems


def library_closure(seed7_lib: Path) -> dict[str, str]:
    """The Seed7 library files the solutions include, directly or indirectly."""
    todo = [p for p in sorted(SOLUTIONS.glob("day[0-9][0-9].sd7")) + sorted(LIB.glob("*.s7i"))]
    seen: dict[str, str] = {}
    while todo:
        text = todo.pop().read_text(encoding="utf-8", errors="replace")
        for name in INCLUDE_RE.findall(text):
            path = seed7_lib / name
            if name not in seen and "/" not in name and path.is_file():
                seen[name] = path.read_text(encoding="utf-8", errors="replace")
                todo.append(path)
    return seen


def check_web_build(seed7: Path) -> None:
    """ci/build-seed7.sh links bin/s7step.js (the interpreter with the step tracer) and
    writes bin/cc_conf_web.prop (s7c link flags) for the page: optimized, no ASYNCIFY."""
    bin_dir = seed7 / "bin"
    missing = [n for n in ("s7step.js", "s7step.wasm", "cc_conf_web.prop") if not (bin_dir / n).exists()]
    if missing:
        sys.exit(f"error: {bin_dir} has no {', '.join(missing)}; build Seed7 with ci/build-seed7.sh")
    if "s7step_count" not in (bin_dir / "s7step.js").read_text(encoding="utf-8"):
        sys.exit(f"error: {bin_dir}/s7step.js has no step tracer; build Seed7 with ci/build-seed7.sh")


def copy_interpreter(seed7: Path, out: Path) -> None:
    """s7step.js/s7step.wasm (the interpreter with the step tracer) and the library bundle."""
    s7_dir = out / "s7"
    s7_dir.mkdir()
    for name in ("s7step.js", "s7step.wasm"):
        shutil.copy2(seed7 / "bin" / name, s7_dir / name)
    lib = library_closure(seed7 / "lib")
    (s7_dir / "lib.json").write_text(json.dumps(lib, separators=(",", ":")), encoding="utf-8")
    print(f"interpreter: s7step.wasm {(s7_dir / 's7step.wasm').stat().st_size // 1024} KiB, "
          f"{len(lib)} library files", flush=True)


def trace_test(seed7: Path, out: Path, day: str) -> list[str]:
    """Run the day in the interpreter with step tracing (under node, like the page does in a
    worker) on the example; check the answers and that the trace files are complete.
    It runs with TRACE_STACK_KB of stack: browsers give a worker ~500 KB (Chromium on
    Android), and the interpreter needs ~75 KB, so this catches a build that needs much more."""
    example = EXAMPLES / f"day{day}.txt"
    if not example.exists() or example.stat().st_size == 0:
        return []
    with tempfile.TemporaryDirectory() as tmp:
        trace = Path(tmp) / "trace.jsonl"
        proc = subprocess.run(
            ["node", f"--stack-size={TRACE_STACK_KB}", str(out / "s7" / "s7step.js"),
             "-q", "-l", str(seed7 / "lib"),
             "-y", f"200000:{trace.as_posix()}", "-Y", ROOT.as_posix() + "/",
             f"solutions/day{day}.sd7", example.relative_to(ROOT).as_posix()],
            cwd=ROOT, capture_output=True, text=True,
        )
        problems = [p.replace("wasm build", "interpreter") for p in check_parts(proc, day)]
        try:
            events = [json.loads(line) for line in trace.read_text(encoding="utf-8").splitlines()]
            words = struct.unpack(f"<{trace.with_suffix('.jsonl.bin').stat().st_size // 4}I",
                                  trace.with_suffix(".jsonl.bin").read_bytes())
        except (OSError, ValueError) as e:
            return problems + [f"day {day}: step trace unreadable: {e}"]
        end = events[-1] if events else {}
        steps = sum(1 for w in words if w >> 29 <= 2)
        if end.get("t") != "end" or end.get("steps") != steps or steps == 0:
            problems.append(f"day {day}: step trace incomplete (end={end}, {steps} steps in .bin)")
        elif not any(e.get("t") == "file" and e["path"].endswith(f"/solutions/day{day}.sd7") for e in events):
            problems.append(f"day {day}: step trace does not contain the solution's source")
        return problems


def build_css(out: Path) -> None:
    npx = shutil.which("npx")
    if npx is None:
        sys.exit("error: npx not found; install node and run `npm ci` in web/")
    subprocess.run(
        [npx, "--no-install", "tailwindcss", "-i", "app.css", "-o", str(out / "app.css"), "--minify"],
        cwd=WEB, check=True,
    )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--seed7", type=Path, help="Seed7 tree built with emcc")
    parser.add_argument("--out", type=Path, default=ROOT / "_site")
    parser.add_argument("--page-only", action="store_true",
                        help="skip compiling the solutions (days.json still lists them)")
    args = parser.parse_args()
    if not args.page_only and args.seed7 is None:
        parser.error("--seed7 is required unless --page-only is given")

    if not args.page_only:
        check_emcc_env(args.seed7.expanduser().resolve())
        check_web_build(args.seed7.expanduser().resolve())

    out = args.out.resolve()
    shutil.rmtree(out, ignore_errors=True)
    (out / "wasm").mkdir(parents=True)
    (out / "examples").mkdir()
    (out / "src" / "solutions").mkdir(parents=True)
    (out / "src" / "lib").mkdir()
    lib_sources = sorted(LIB.glob("*.s7i"))
    for path in lib_sources:
        shutil.copy2(path, out / "src" / "lib" / path.name)
    if not args.page_only:
        copy_interpreter(args.seed7.expanduser().resolve(), out)

    days, problems = [], []
    for src in sorted(SOLUTIONS.glob("day[0-9][0-9].sd7")):
        day = src.stem[3:]
        if not args.page_only:
            print(f"compiling {src.name}", flush=True)
            compile_day(args.seed7.expanduser().resolve(), src, out / "wasm")
            problems += smoke_test(out / "wasm" / f"day{day}.js", day)
            print(f"tracing {src.name} in the interpreter", flush=True)
            problems += trace_test(args.seed7.expanduser().resolve(), out, day)
        shutil.copy2(src, out / "src" / "solutions" / src.name)
        entry = {
            "day": int(day), "script": f"wasm/day{day}.js",
            # for the step-through debugger: files written into the interpreter's file system
            "main": f"solutions/{src.name}",
            "files": [f"src/solutions/{src.name}"] + [f"src/lib/{p.name}" for p in lib_sources],
        }
        example = EXAMPLES / f"day{day}.txt"
        if example.exists() and example.stat().st_size > 0:
            shutil.copy2(example, out / "examples" / example.name)
            entry["example"] = f"examples/{example.name}"
        days.append(entry)

    (out / "days.json").write_text(json.dumps(days, indent=2) + "\n")
    for name in ("index.html", "stepper.js", "stepper-worker.js"):
        shutil.copy2(WEB / name, out / name)
    build_css(out)
    (out / ".nojekyll").write_text("")

    if problems:
        sys.exit("wasm smoke test failed:\n  " + "\n  ".join(problems))
    print(f"built {len(days)} day(s) into {out}")


if __name__ == "__main__":
    main()
