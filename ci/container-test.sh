#!/usr/bin/env bash
# Runs the CI pipeline inside the aoc2026-ci image (see ci/Containerfile):
#   1. the `test` job: aoc.py check --readme with the native interpreter
#   2. the `pages` job: Tailwind/daisyUI CSS + wasm build of every day (+ example smoke test)
#   3. extra, local only: if data/inputs/dayNN.txt exists, run the wasm build on it under
#      node and require the same answers as the native interpreter.
# The repo is mounted read-only at /repo and copied to /work, so the Linux node_modules
# and build output stay inside the container; the finished site is copied to /out.
set -euo pipefail

. /opt/emsdk/emsdk_env.sh >/dev/null 2>&1

mkdir -p /work
tar -C /repo --exclude=./web/node_modules --exclude=./_site --exclude=./.git -cf - . | tar -C /work -xf -
cd /work

echo "== test job: aoc.py check --readme"
check_status=0
python3 aoc.py check --readme || check_status=$?
if ! cmp -s README.md /repo/README.md; then
  echo "note: README.md status table would change:"
  diff /repo/README.md README.md || true
fi

echo "== pages job: npm ci + web/build.py"
npm ci --prefix web --no-audit --no-fund
python3 web/build.py --seed7 /root/seed7-emcc --out _site

echo "== wasm vs native on real inputs (not part of CI: inputs are not in the repo)"
real_status=0
for input in data/inputs/day[0-9][0-9].txt; do
  [ -s "$input" ] || continue
  day=$(basename "$input" .txt)
  native=$(s7 -q "solutions/$day.sd7" "$input" | grep '^Part')
  wasm=$(node --stack-size=8192 "_site/wasm/$day.js" "$input" | grep '^Part')
  if [ "$native" = "$wasm" ]; then
    echo "$day: ok (same answers native and wasm)"
  else
    echo "$day: MISMATCH"; echo "  native: $native"; echo "  wasm:   $wasm"
    real_status=1
  fi
done

rm -rf /out/site && cp -r _site /out/site
echo "== site copied to /out/site"
exit $(( check_status || real_status ))
