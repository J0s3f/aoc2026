#!/usr/bin/env python3
"""Compile every solutions/dayNN.sd7 to WebAssembly and assemble the GitHub Pages site.

Needs a Seed7 tree built with Emscripten (src/mk_emccl.mak, then `make s7c`), emcc on
PATH, node, and `npm ci` run in web/ (Tailwind CSS + daisyUI for the page). Usage:

  python3 web/build.py --seed7 ~/seed7-emcc [--out _site]
  python3 web/build.py --page-only            # just the page + CSS, to work on the design

For each day it runs the Seed7 compiler (s7c.js, itself running under node), copies
dayNN.js/.wasm into <out>/wasm/, then runs the compiled program under node against
data/examples/dayNN.txt and compares the result with data/answers/dayNN.json, so a
broken wasm build fails CI instead of silently landing on the page.
"""

import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOLUTIONS = ROOT / "solutions"
EXAMPLES = ROOT / "data" / "examples"
ANSWERS = ROOT / "data" / "answers"
WEB = ROOT / "web"
PART_RE = re.compile(r"^Part\s+([12])\s*:\s*(.*)$")
NODE = ["node", "--stack-size=8192"]


def compile_day(seed7: Path, src: Path, out_dir: Path) -> None:
    subprocess.run(
        [*NODE, str(seed7 / "bin" / "s7c.js"),
         "-l", str(seed7 / "lib"), "-b", str(seed7 / "bin"),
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

    out = args.out.resolve()
    shutil.rmtree(out, ignore_errors=True)
    (out / "wasm").mkdir(parents=True)
    (out / "examples").mkdir()

    days, problems = [], []
    for src in sorted(SOLUTIONS.glob("day[0-9][0-9].sd7")):
        day = src.stem[3:]
        if not args.page_only:
            print(f"compiling {src.name}", flush=True)
            compile_day(args.seed7.expanduser().resolve(), src, out / "wasm")
            problems += smoke_test(out / "wasm" / f"day{day}.js", day)
        entry = {"day": int(day), "script": f"wasm/day{day}.js"}
        example = EXAMPLES / f"day{day}.txt"
        if example.exists() and example.stat().st_size > 0:
            shutil.copy2(example, out / "examples" / example.name)
            entry["example"] = f"examples/{example.name}"
        days.append(entry)

    (out / "days.json").write_text(json.dumps(days, indent=2) + "\n")
    shutil.copy2(WEB / "index.html", out / "index.html")
    build_css(out)
    (out / ".nojekyll").write_text("")

    if problems:
        sys.exit("wasm smoke test failed:\n  " + "\n  ".join(problems))
    print(f"built {len(days)} day(s) into {out}")


if __name__ == "__main__":
    main()
