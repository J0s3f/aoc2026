# Advent of Code 2026 — Seed7

Solutions for [Advent of Code](https://adventofcode.com/) in [Seed7](https://seed7.net/).

The workflow (scaffold a day, download input, run it, run it against examples, see an
overview of every day) is modeled after
[fspoettel/advent-of-code-rust](https://github.com/fspoettel/advent-of-code-rust), adapted to
drive the Seed7 interpreter instead of Rust binaries.

## Status

> [!TIP]
> ### ▶ [Run the solutions in your browser](https://j0s3f.github.io/aoc2026/)
> Paste your own puzzle input and get both answers from the Seed7 solutions, compiled to
> WebAssembly. Everything runs locally in your browser, and your input is never uploaded.
> Or pick **Step through** to run a solution in the Seed7 interpreter and step through it line
> by line, forwards and backwards, watching the call stack and every variable.

<!-- status:start -->
**24 ⭐** — every part is run against the puzzle's example by CI on each push (`python aoc.py check`); parts the example cannot check count once adventofcode.com accepted them.

| Day | Part 1 | Part 2 | Solution |
| --: | :----: | :----: | -------- |
| [1](https://adventofcode.com/2026/day/1) | ⭐ | ⭐ | [day01.sd7](solutions/day01.sd7) |
| [2](https://adventofcode.com/2026/day/2) | ⭐ | ⭐ | [day02.sd7](solutions/day02.sd7) |
| [3](https://adventofcode.com/2026/day/3) | ⭐ | ⭐ | [day03.sd7](solutions/day03.sd7) |
| [4](https://adventofcode.com/2026/day/4) | ⭐ | ⭐ | [day04.sd7](solutions/day04.sd7) |
| [5](https://adventofcode.com/2026/day/5) | ⭐ | ⭐ | [day05.sd7](solutions/day05.sd7) |
| [6](https://adventofcode.com/2026/day/6) | ⭐ | ⭐ | [day06.sd7](solutions/day06.sd7) |
| [7](https://adventofcode.com/2026/day/7) | ⭐ | ⭐ | [day07.sd7](solutions/day07.sd7) |
| [8](https://adventofcode.com/2026/day/8) | ⭐ | ⭐ | [day08.sd7](solutions/day08.sd7) |
| [9](https://adventofcode.com/2026/day/9) | ⭐ | ⭐ | [day09.sd7](solutions/day09.sd7) |
| [10](https://adventofcode.com/2026/day/10) | ⭐ | ⭐ | [day10.sd7](solutions/day10.sd7) |
| [11](https://adventofcode.com/2026/day/11) | ⭐ | ⭐ | [day11.sd7](solutions/day11.sd7) |
| [12](https://adventofcode.com/2026/day/12) | ⭐ | ⭐ | [day12.sd7](solutions/day12.sd7) |

⭐ solved (example answer matches, or accepted by AoC where the example cannot check it) · ❌ wrong answer · 💥 crashed · — not solved yet · ❔ no expected answer
<!-- status:end -->

## Setup

1. Install the [Seed7](https://seed7.net/) interpreter/compiler so `s7` is on your `PATH`
   (or set `SEED7_BIN` to its full path).
2. Put your AoC session cookie in a `.session` file at the repo root (gitignored), or set the
   `AOC_SESSION` environment variable. Get the cookie value from your browser's dev tools after
   logging in to adventofcode.com (`Application`/`Storage` → Cookies → `session`).

On Windows the installer puts Seed7 in `C:\seed7\bin`; `aoc.py` finds it there automatically.
`aoc.py` runs solutions with the repo root as working directory and passes *relative* paths,
because Seed7's `open()` fails on absolute Windows paths.

## Usage

```bash
# scaffold day 1: creates solutions/day01.sd7, data/examples/day01.txt, data/answers/day01.json
python aoc.py scaffold 1

# download your personal puzzle input + statement for day 1 (needs .session)
python aoc.py download 1

# re-read the saved puzzle statement
python aoc.py read 1

# scaffold + download today's puzzle (only works Dec 1-25)
python aoc.py today

# paste the example from the puzzle into data/examples/day01.txt, fill in
# data/answers/day01.json, then:
python aoc.py test 1

# run against your real input
python aoc.py solve 1

# submit part 1 (runs your solution and submits its "Part 1:" output, or pass an explicit answer).
# On success the puzzle text is re-fetched, so part 2 shows up in data/puzzles/day01.txt, and
# "part1_solved": true is recorded in data/answers/day01.json (commit it).
python aoc.py submit 1 1
python aoc.py read 1          # now includes part two
python aoc.py submit 1 2

# refresh the puzzle text manually (e.g. after solving on the website)
python aoc.py fetch 1

# run every scaffolded day against real input and show an overview + timings
python aoc.py all

# test every day against its example and print the status table (--readme also writes it
# into the Status section above; exits 1 if a day gives a wrong answer or crashes)
python aoc.py check --readme

# after solving on the website instead of with `submit`: record which parts adventofcode.com
# shows as solved in data/answers/dayNN.json. The Status table counts a part the example cannot
# check (no expected example answer, or the solution prints "?" for it) once it is recorded.
python aoc.py stars
```

All commands accept `--year YYYY` (defaults to 2026, or `$AOC_YEAR`).

## Layout

```
template.sd7          starting point for solutions/dayNN.sd7
lib/aoc.s7i           shared helpers + `main`; each day only defines partOne/partTwo
solutions/dayNN.sd7   one Seed7 program per day; reads argv(PROGRAM)[1], prints "Part 1: .." / "Part 2: .."
data/inputs/          personal puzzle input per day (gitignored, not shared)
data/examples/         the small example from the puzzle text, pasted in by hand (committed)
data/puzzles/          downloaded puzzle statement, text-only (gitignored, not shared)
data/answers/          expected example answers per day, used by `test`, plus which parts AoC accepted (committed)
aoc.py                 the harness itself
web/index.html         the in-browser solver page (published to GitHub Pages)
web/app.css            its Tailwind CSS + daisyUI source (web/package.json pins the versions)
web/stepper.js         the step-through debugger on that page (+ stepper-worker.js)
web/build.py           compiles every day to WebAssembly and assembles the Pages site
ci/seed7-stepper/      step tracer patched into the Seed7 interpreter for the debugger
.github/workflows/ci.yml  CI: example tests + README table, wasm build + Pages deploy
ci/                    the same pipeline in a local container (wslc or docker/podman)
```

## CI and the web page

On every push and pull request, [`.github/workflows/ci.yml`](.github/workflows/ci.yml) builds the
Seed7 interpreter and runs `aoc.py check`. On a push to `main` it commits the refreshed Status
table. It fails if a day gives a wrong example answer or crashes. A day that still prints `?`
does not fail it.

On a push to `main` it also builds Seed7 with Emscripten and compiles every
`solutions/dayNN.sd7` to WebAssembly with `s7c`. Each wasm build is run under node against its
example. It then publishes [`web/index.html`](web/index.html) to GitHub Pages, where anyone can
paste their own puzzle input and run the solution in their browser (the input never leaves the
browser). One-time setup: **Settings → Pages → Source: GitHub Actions**.

The page can also run a day in the Seed7 interpreter (`s7`, built to WebAssembly) instead of
the compiled program, and step through it. For that, [`ci/build-seed7.sh`](ci/build-seed7.sh)
applies [`ci/seed7-stepper`](ci/seed7-stepper) to the Seed7 sources: a tracer hooked into the
interpreter's call and function activation code (options `-y`, `-Y`, `-W`, see the head of
`s7step.c`). It writes every executed line of the solution's files as a compact record. It
writes the variable values only for a window of steps; the page runs the program again to record
the values when you go elsewhere. Compiled programs are not affected. `web/build.py` runs every
day once with tracing under node and fails if an answer or the trace is wrong.

Seed7 and Emscripten are pinned: Seed7 to a commit in [`ci/build-seed7.sh`](ci/build-seed7.sh), and
emsdk 7.0.1 to a commit in [`ci/install-emsdk.sh`](ci/install-emsdk.sh). emsdk is always installed
at the same path, because the Emscripten build of Seed7 remembers where `emcc` was. Seed7 is
pinned to a master commit rather than a release: the Emscripten build of the last release
(2026-07-11) does not compile, which was fixed upstream after
[ThomasMertes/seed7#153](https://github.com/ThomasMertes/seed7/issues/153). Once a release
includes those fixes, the pin can move to it.

The page is styled with [Tailwind CSS](https://tailwindcss.com/) and
[daisyUI](https://daisyui.com/), compiled at build time (no CDN). To work on its design without
an Emscripten toolchain:

```bash
npm ci --prefix web
python web/build.py --page-only     # _site/ with index.html, app.css, days.json, examples
python -m http.server -d _site      # then open http://localhost:8000
```

### Running the pipeline locally in a container

[`ci/Containerfile`](ci/Containerfile) builds the toolchain (native Seed7, Emscripten, and Seed7
built with Emscripten) on the same Ubuntu image and Seed7 release as CI. The repo is mounted
read-only at run time, so your puzzle inputs never end up in an image.
[`ci/container-test.sh`](ci/container-test.sh) runs both CI jobs. It also runs every wasm build
on your real inputs in `data/inputs/` and checks that it gives the same answers as the native
interpreter:

```powershell
wslc build -t aoc2026-ci -f ci/Containerfile ci
wslc run --rm -v "${PWD}:/repo:ro" -v "${PWD}/_container:/out" aoc2026-ci bash /repo/ci/container-test.sh
```

The finished site ends up in `_container/site/` (gitignored).
