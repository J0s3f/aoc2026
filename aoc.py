#!/usr/bin/env python3
"""Advent of Code harness for Seed7 solutions.

Commands:
  scaffold <day> [--year Y] [--overwrite]   create solutions/dayNN.sd7 + example/answers files
  download <day> [--year Y]                 fetch puzzle input + statement from adventofcode.com
  read     <day> [--year Y]                 print the saved puzzle statement
  fetch    <day> [--year Y]                 refresh the puzzle text (shows part 2 once part 1 is solved)
  submit   <day> <1|2> [answer] [--year Y]  submit an answer (default: run the solution and submit its output);
                                            a correct one is recorded as solved in data/answers/dayNN.json
  stars    [--year Y]                        record which parts adventofcode.com shows as solved, for every
                                            scaffolded day, in data/answers/dayNN.json (commit them)
  today                                      scaffold + download for the current December day
  solve    <day> [--year Y] [--example]      run one day, print Part 1 / Part 2 + timing
  test     <day> [--year Y]                  run one day against the example, check against data/answers
  all      [--year Y]                        run every scaffolded day, print an overview table
  check    [--year Y] [--readme]             test every day against its example, print a markdown status
                                            table (--readme: also write it into README.md); exits 1 on
                                            a wrong answer or crash
"""

import argparse
import datetime
import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent
SOLUTIONS = ROOT / "solutions"
TEMPLATE = ROOT / "template.sd7"
DATA = ROOT / "data"
INPUTS = DATA / "inputs"
EXAMPLES = DATA / "examples"
PUZZLES = DATA / "puzzles"
ANSWERS = DATA / "answers"
SESSION_FILE = ROOT / ".session"
README = ROOT / "README.md"
STATUS_START = "<!-- status:start -->"
STATUS_END = "<!-- status:end -->"
DEFAULT_YEAR = 2026
REPO_HINT = "github.com/J0s3f/aoc2026"

PART_RE = re.compile(r"^Part\s+([12])\s*:\s*(.*)$")


def day_str(day: int) -> str:
    return f"{day:02d}"


def find_seed7() -> str:
    env_bin = os.environ.get("SEED7_BIN")
    if env_bin and shutil.which(env_bin):
        return env_bin
    for candidate in ("s7", "s7.exe"):
        found = shutil.which(candidate)
        if found:
            return found
    for guess in (r"C:\seed7\bin\s7.exe", r"C:\Program Files\seed7\bin\s7.exe"):
        if Path(guess).exists():
            return guess
    sys.exit(
        "error: cannot find the Seed7 interpreter 's7' on PATH.\n"
        "       set SEED7_BIN to its full path, or add it to PATH."
    )


def get_session() -> str:
    env = os.environ.get("AOC_SESSION")
    if env:
        return env.strip()
    if SESSION_FILE.exists():
        value = SESSION_FILE.read_text().strip()
        if value:
            return value
    sys.exit(
        "error: no AoC session token found.\n"
        f"       put it in {SESSION_FILE} (gitignored) or set AOC_SESSION."
    )


def http_get(url: str, session: str, form: dict | None = None) -> bytes:
    headers = {
        "Cookie": f"session={session}",
        "User-Agent": f"{REPO_HINT} (personal Advent of Code harness)",
    }
    body = None
    if form is not None:
        body = urllib.parse.urlencode(form).encode()
        headers["Content-Type"] = "application/x-www-form-urlencoded"
    req = urllib.request.Request(url, data=body, headers=headers)
    try:
        with urllib.request.urlopen(req) as resp:
            return resp.read()
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", "replace")[:300]
        sys.exit(f"error: HTTP {e.code} fetching {url}\n{body}")


def html_to_text(html: bytes) -> str:
    text = html.decode("utf-8", "replace")
    articles = re.findall(r'<article[^>]*>(.*?)</article>', text, re.S)
    if articles:
        text = "\n".join(articles)
    text = re.sub(r"<(script|style)[^>]*>.*?</\1>", "", text, flags=re.S)
    text = re.sub(r"</(h\d|p|pre|li|ul|ol)>|<li[^>]*>", lambda m: m.group(0) + "\n", text)
    text = re.sub(r"<[^>]+>", "", text)
    text = text.replace("&lt;", "<").replace("&gt;", ">").replace("&amp;", "&")
    text = text.replace("&quot;", '"').replace("&#39;", "'").replace("&nbsp;", " ")
    lines = [line.strip() for line in text.splitlines()]
    out, blank = [], False
    for line in lines:
        if line == "":
            if not blank:
                out.append("")
            blank = True
        else:
            out.append(line)
            blank = False
    return "\n".join(out).strip() + "\n"


def cmd_scaffold(day: int, year: int, overwrite: bool) -> None:
    SOLUTIONS.mkdir(parents=True, exist_ok=True)
    sol_file = SOLUTIONS / f"day{day_str(day)}.sd7"
    example_file = EXAMPLES / f"day{day_str(day)}.txt"
    answers_file = ANSWERS / f"day{day_str(day)}.json"

    if sol_file.exists() and not overwrite:
        print(f"skip: {sol_file} already exists (use --overwrite)")
    else:
        sol_file.write_text(TEMPLATE.read_text())
        print(f"created {sol_file}")

    if not example_file.exists():
        example_file.write_text("")
        print(f"created {example_file} (paste the example input from the puzzle)")

    if not answers_file.exists():
        answers_file.write_text(
            json.dumps({"part1_example": None, "part2_example": None}, indent=2) + "\n"
        )
        print(f"created {answers_file} (fill in the expected example answers)")

    print(f"\nType `python aoc.py solve {day} --year {year} --example` once you've edited the files.")


def cmd_download(day: int, year: int) -> None:
    session = get_session()
    INPUTS.mkdir(parents=True, exist_ok=True)
    PUZZLES.mkdir(parents=True, exist_ok=True)

    input_file = INPUTS / f"day{day_str(day)}.txt"
    puzzle_file = PUZZLES / f"day{day_str(day)}.txt"

    body = http_get(f"https://adventofcode.com/{year}/day/{day}/input", session)
    input_file.write_bytes(body)
    print(f"downloaded input -> {input_file} ({len(body)} bytes)")

    cmd_fetch(day, year)


def cmd_fetch(day: int, year: int) -> None:
    """Refresh only the puzzle text (part 2 appears here once part 1 is accepted)."""
    session = get_session()
    PUZZLES.mkdir(parents=True, exist_ok=True)
    puzzle_file = PUZZLES / f"day{day_str(day)}.txt"
    html = http_get(f"https://adventofcode.com/{year}/day/{day}", session)
    text = html_to_text(html)
    puzzle_file.write_text(text, encoding="utf-8")
    parts = len(re.findall(r"^--- Part Two ---", text, re.M))
    print(f"fetched puzzle text -> {puzzle_file} (part two {'present' if parts else 'not unlocked'})")


def cmd_read(day: int, year: int) -> None:
    puzzle_file = PUZZLES / f"day{day_str(day)}.txt"
    if not puzzle_file.exists():
        sys.exit(f"error: {puzzle_file} not found, run `download {day}` first")
    print(puzzle_file.read_text(encoding="utf-8"))


def cmd_submit(day: int, year: int, part: int, answer: str | None) -> bool:
    if answer is None:
        parts, _, err = run_seed7(
            SOLUTIONS / f"day{day_str(day)}.sd7", INPUTS / f"day{day_str(day)}.txt"
        )
        answer = parts.get(str(part))
        if err:
            print(f"solution reported: {err}")
    if not answer or answer == "?":
        sys.exit(f"error: no answer for part {part} to submit (got {answer!r})")

    print(f"submitting {year} day {day} part {part}: {answer}")
    html = http_get(
        f"https://adventofcode.com/{year}/day/{day}/answer",
        get_session(),
        form={"level": str(part), "answer": answer},
    )
    reply = html_to_text(html).strip()
    print(reply.splitlines()[0] if reply else "(empty reply)")

    if "That's the right answer" in reply:
        print("CORRECT")
        mark_solved(day, {part})
        cmd_fetch(day, year)
        return True
    if "not the right answer" in reply:
        print("WRONG")
    elif "too recently" in reply:
        print("RATE-LIMITED: wait and retry")
    elif "already complete" in reply or "right level" in reply:
        print("ALREADY SOLVED (or wrong part)")
    else:
        print("UNRECOGNIZED REPLY:\n" + reply)
    return False


def mark_solved(day: int, parts: set[int]) -> bool:
    """Record in data/answers/dayNN.json that AoC accepted these parts; True if it changed.
    Only the fact is stored (never the answer), so `check` can show the star even for a
    part whose example cannot be checked (no expected example answer, or the solution
    prints "?" on the example because the puzzle's part 2 does not apply to it)."""
    answers_file = ANSWERS / f"day{day_str(day)}.json"
    answers = json.loads(answers_file.read_text()) if answers_file.exists() else {}
    before = dict(answers)
    for part in parts:
        answers[f"part{part}_solved"] = True
    if answers == before:
        return False
    ANSWERS.mkdir(parents=True, exist_ok=True)
    answers_file.write_text(json.dumps(answers, indent=2) + "\n")
    return True


def solved_on_aoc(day: int, year: int, session: str) -> set[int]:
    """Which parts of a day the session's account has solved, read from the puzzle page."""
    html = http_get(f"https://adventofcode.com/{year}/day/{day}", session).decode("utf-8", "replace")
    if "Both parts of this puzzle are complete" in html:
        return {1, 2}  # also covers a free last-day part 2, which has no answer of its own
    return set(range(1, min(html.count("Your puzzle answer was"), 2) + 1))


def cmd_stars(year: int) -> None:
    session = get_session()
    for day in scaffolded_days():
        parts = solved_on_aoc(day, year, session)
        changed = mark_solved(day, parts)
        shown = ", ".join(f"part {p}" for p in sorted(parts)) or "nothing"
        print(f"day {day}: {shown} solved{' (recorded)' if changed else ''}")
        time.sleep(0.5)  # be gentle with adventofcode.com


def cmd_today() -> None:
    now = datetime.date.today()
    if now.month != 12 or now.day > 25:
        sys.exit("`today` only works between Dec 1 and Dec 25. Use `scaffold <day>` instead.")
    day = now.day
    year = now.year
    cmd_scaffold(day, year, overwrite=False)
    cmd_download(day, year)


def relative_to_root(path: Path) -> str:
    # the Seed7 build on this machine fails to open() absolute paths
    # (even with forward slashes), so solutions are always invoked
    # with paths relative to the repo root (= the subprocess cwd).
    return path.resolve().relative_to(ROOT).as_posix()


def run_seed7(sol_file: Path, input_file: Path) -> tuple[dict, float, str]:
    seed7 = find_seed7()
    start = time.perf_counter()
    proc = subprocess.run(
        [seed7, "-q", relative_to_root(sol_file), relative_to_root(input_file)],
        capture_output=True,
        text=True,
        cwd=ROOT,
    )
    elapsed = time.perf_counter() - start
    parts: dict[str, str] = {}
    for line in proc.stdout.splitlines():
        m = PART_RE.match(line.strip())
        if m:
            parts[m.group(1)] = m.group(2).strip()
    stderr = proc.stderr.strip()
    if proc.returncode != 0 and not parts:
        stderr = f"(exit {proc.returncode}) {stderr}"
    return parts, elapsed, stderr


def cmd_solve(day: int, year: int, example: bool) -> tuple[dict, float, str]:
    sol_file = SOLUTIONS / f"day{day_str(day)}.sd7"
    if not sol_file.exists():
        sys.exit(f"error: {sol_file} not found, run `scaffold {day}` first")

    input_file = (EXAMPLES if example else INPUTS) / f"day{day_str(day)}.txt"
    if not input_file.exists() or input_file.stat().st_size == 0:
        kind = "example" if example else "input"
        sys.exit(f"error: {input_file} is missing or empty ({kind} data not set up yet)")

    parts, elapsed, err = run_seed7(sol_file, input_file)
    label = "example" if example else "input"
    print(f"Day {day} ({label}):")
    print(f"  Part 1: {parts.get('1', '(no output)')}")
    print(f"  Part 2: {parts.get('2', '(no output)')}")
    print(f"  Time:   {elapsed * 1000:.1f} ms")
    if err:
        print(f"  stderr: {err}")
    return parts, elapsed, err


def cmd_test(day: int, year: int) -> bool:
    answers_file = ANSWERS / f"day{day_str(day)}.json"
    expected = {"part1_example": None, "part2_example": None}
    if answers_file.exists():
        expected = json.loads(answers_file.read_text())

    parts, elapsed, err = cmd_solve(day, year, example=True)
    ok = True
    for part_num, key in (("1", "part1_example"), ("2", "part2_example")):
        want = expected.get(key)
        got = parts.get(part_num)
        if want is None:
            print(f"  Part {part_num}: no expected value set in {answers_file}, skipping check")
            continue
        if str(want) == str(got):
            print(f"  Part {part_num}: PASS")
        else:
            print(f"  Part {part_num}: FAIL (expected {want!r}, got {got!r})")
            ok = False
    return ok


def scaffolded_days() -> list[int]:
    if not SOLUTIONS.exists():
        return []
    return sorted(
        int(m.group(1))
        for f in SOLUTIONS.glob("day*.sd7")
        if (m := re.match(r"day(\d{2})\.sd7$", f.name))
    )


def cmd_all(year: int) -> None:
    days = scaffolded_days()
    if not days:
        print("no solutions scaffolded yet")
        return

    rows = []
    total = 0.0
    for day in days:
        input_file = INPUTS / f"day{day_str(day)}.txt"
        if not input_file.exists() or input_file.stat().st_size == 0:
            rows.append((day, "-", "-", "-", "no input"))
            continue
        parts, elapsed, err = run_seed7(SOLUTIONS / f"day{day_str(day)}.sd7", input_file)
        total += elapsed
        status = "ok" if not err else "ERROR"
        rows.append((day, parts.get("1", "-"), parts.get("2", "-"), f"{elapsed * 1000:.1f} ms", status))

    width1 = max([len(str(r[1])) for r in rows] + [6])
    width2 = max([len(str(r[2])) for r in rows] + [6])
    print(f"{'Day':<4} {'Part 1':<{width1}} {'Part 2':<{width2}} {'Time':>10}  Status")
    print("-" * (4 + width1 + width2 + 10 + 12))
    for day, p1, p2, t, status in rows:
        print(f"{day:<4} {p1:<{width1}} {p2:<{width2}} {t:>10}  {status}")
    print("-" * (4 + width1 + width2 + 10 + 12))
    print(f"Total time: {total * 1000:.1f} ms across {len(days)} day(s)")


# per-part outcome of `check`: (README symbol, counts as a CI failure)
STATUS_SYMBOLS = {
    "solved": ("⭐", False),     # example output matches data/answers, or (where the example
                                #   cannot check it) data/answers records it as solved on AoC
    "wrong": ("❌", True),       # example output differs from data/answers
    "error": ("💥", True),       # the solution crashed / printed nothing
    "unsolved": ("—", False),   # solution still prints "?" (template default)
    "unchecked": ("❔", False),  # no example or no expected example answer yet
}


def check_day(day: int) -> list[str]:
    """Run one day against its example; return the status of part 1 and part 2."""
    answers_file = ANSWERS / f"day{day_str(day)}.json"
    expected = json.loads(answers_file.read_text()) if answers_file.exists() else {}
    result = check_example(day, expected)
    # A part the example cannot check still gets its star once AoC accepted it
    # (`aoc.py submit` / `aoc.py stars` record that). A wrong answer or a crash on
    # the example is never hidden by this.
    return [
        "solved" if status in ("unsolved", "unchecked") and expected.get(f"part{n}_solved")
        else status
        for n, status in zip((1, 2), result)
    ]


def check_example(day: int, expected: dict) -> list[str]:
    example_file = EXAMPLES / f"day{day_str(day)}.txt"
    if not example_file.exists() or example_file.stat().st_size == 0:
        return ["unchecked", "unchecked"]

    parts, _, err = run_seed7(SOLUTIONS / f"day{day_str(day)}.sd7", example_file)
    result = []
    for part_num in ("1", "2"):
        want = expected.get(f"part{part_num}_example")
        got = parts.get(part_num)
        if got is None:
            status = "error"
        elif got == "?":
            status = "unsolved"
        elif want is None:
            status = "unchecked"
        elif str(want) == got:
            status = "solved"
        else:
            status = "wrong"
        if status in ("error", "wrong"):
            detail = err if status == "error" else f"expected {want!r}, got {got!r}"
            print(f"day {day} part {part_num}: {status}: {detail}", file=sys.stderr)
        result.append(status)
    return result


def status_table(year: int, statuses: dict[int, list[str]]) -> str:
    stars = sum(s == "solved" for parts in statuses.values() for s in parts)
    lines = [
        f"**{stars} ⭐** — every part is run against the puzzle's example by CI on each push "
        "(`python aoc.py check`); parts the example cannot check count once adventofcode.com "
        "accepted them.",
        "",
        "| Day | Part 1 | Part 2 | Solution |",
        "| --: | :----: | :----: | -------- |",
    ]
    for day, parts in statuses.items():
        name = f"day{day_str(day)}.sd7"
        lines.append(
            f"| [{day}](https://adventofcode.com/{year}/day/{day}) "
            f"| {STATUS_SYMBOLS[parts[0]][0]} | {STATUS_SYMBOLS[parts[1]][0]} "
            f"| [{name}](solutions/{name}) |"
        )
    lines += [
        "",
        "⭐ solved (example answer matches, or accepted by AoC where the example cannot check it) "
        "· ❌ wrong answer · 💥 crashed · — not solved yet · ❔ no expected answer",
    ]
    return "\n".join(lines) + "\n"


def update_readme(table: str) -> bool:
    """Replace the block between the status markers in README.md; return True if it changed."""
    text = README.read_text(encoding="utf-8")
    start, end = text.find(STATUS_START), text.find(STATUS_END)
    if start == -1 or end == -1 or end < start:
        sys.exit(f"error: README.md needs a {STATUS_START} ... {STATUS_END} block")
    new = text[: start + len(STATUS_START)] + "\n" + table + text[end:]
    if new != text:
        README.write_bytes(new.encode("utf-8"))
    return new != text


def cmd_check(year: int, readme: bool) -> bool:
    statuses = {day: check_day(day) for day in scaffolded_days()}
    table = status_table(year, statuses)
    sys.stdout.reconfigure(encoding="utf-8")  # emoji on a cp1252 Windows console
    print(table, end="")
    if readme:
        changed = update_readme(table)
        print(f"README.md {'updated' if changed else 'already up to date'}", file=sys.stderr)
    return not any(STATUS_SYMBOLS[s][1] for parts in statuses.values() for s in parts)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--year", type=int, default=int(os.environ.get("AOC_YEAR", DEFAULT_YEAR)))
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("scaffold")
    p.add_argument("day", type=int)
    p.add_argument("--overwrite", action="store_true")

    p = sub.add_parser("download")
    p.add_argument("day", type=int)

    p = sub.add_parser("read")
    p.add_argument("day", type=int)

    p = sub.add_parser("fetch")
    p.add_argument("day", type=int)

    p = sub.add_parser("submit")
    p.add_argument("day", type=int)
    p.add_argument("part", type=int, choices=[1, 2])
    p.add_argument("answer", nargs="?", default=None)

    sub.add_parser("today")

    p = sub.add_parser("solve")
    p.add_argument("day", type=int)
    p.add_argument("--example", action="store_true")

    p = sub.add_parser("test")
    p.add_argument("day", type=int)

    sub.add_parser("all")

    p = sub.add_parser("check")
    p.add_argument("--readme", action="store_true", help="write the status table into README.md")

    sub.add_parser("stars")

    args = parser.parse_args()

    if args.command == "scaffold":
        cmd_scaffold(args.day, args.year, args.overwrite)
    elif args.command == "download":
        cmd_download(args.day, args.year)
    elif args.command == "read":
        cmd_read(args.day, args.year)
    elif args.command == "fetch":
        cmd_fetch(args.day, args.year)
    elif args.command == "submit":
        sys.exit(0 if cmd_submit(args.day, args.year, args.part, args.answer) else 1)
    elif args.command == "today":
        cmd_today()
    elif args.command == "solve":
        cmd_solve(args.day, args.year, args.example)
    elif args.command == "test":
        ok = cmd_test(args.day, args.year)
        sys.exit(0 if ok else 1)
    elif args.command == "all":
        cmd_all(args.year)
    elif args.command == "check":
        sys.exit(0 if cmd_check(args.year, args.readme) else 1)
    elif args.command == "stars":
        cmd_stars(args.year)


if __name__ == "__main__":
    main()
