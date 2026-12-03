# Advent of Code 2026 — Seed7

Solutions for [Advent of Code](https://adventofcode.com/) in [Seed7](https://seed7.net/).

The workflow (scaffold a day, download input, run it, run it against examples, see an
overview of every day) is modeled after
[fspoettel/advent-of-code-rust](https://github.com/fspoettel/advent-of-code-rust), adapted to
drive the Seed7 interpreter instead of Rust binaries.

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
# On success the puzzle text is re-fetched, so part 2 shows up in data/puzzles/day01.txt.
python aoc.py submit 1 1
python aoc.py read 1          # now includes part two
python aoc.py submit 1 2

# refresh the puzzle text manually (e.g. after solving on the website)
python aoc.py fetch 1

# run every scaffolded day against real input and show an overview + timings
python aoc.py all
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
data/answers/          expected example answers per day, used by `test` (committed)
aoc.py                 the harness itself
```
