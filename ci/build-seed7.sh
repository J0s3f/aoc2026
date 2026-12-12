#!/usr/bin/env bash
# Build Seed7 from a pinned commit; used by the CI workflow and by ci/Containerfile.
#
#   ci/build-seed7.sh native <dir>   interpreter s7 (needs gcc, make, libx11-dev, libncurses-dev)
#   ci/build-seed7.sh emcc   <dir>   Emscripten build incl. the compiler s7c.js
#                                    (needs emcc + node on PATH, and gcc for helper tools)
#
# Both add the step tracer from ci/seed7-stepper to the interpreter s7 (options -y, -Y, -W;
# used by the step-through debugger on the web page). It does not change compiled programs.
#
# The library path is compiled into the binaries, so <dir> must stay where it is built.
set -euo pipefail

# A master commit, not a release: the Emscripten build of the last release
# (Seed7_release_2026-07-11) does not compile. This is the last of the four upstream fixes
# for that (242c0dc, 312ea78, f033718, 70619c2; reported as ThomasMertes/seed7#153).
# Move to the next release tag once there is one. Pinned by commit, so what is built
# cannot change; update both lines together.
SEED7_REF="master (Emscripten build fixes for ThomasMertes/seed7#153)"
SEED7_COMMIT=70619c2e6ba0316a919c4604d598820173c5c4e9

kind=$1
dir=$2
here=$(cd "$(dirname "$0")" && pwd)

git init -q "$dir"
git -C "$dir" fetch -q --depth 1 https://github.com/ThomasMertes/seed7.git "$SEED7_COMMIT"
git -C "$dir" checkout -q FETCH_HEAD
actual=$(git -C "$dir" rev-parse HEAD)
if [ "$actual" != "$SEED7_COMMIT" ]; then
  echo "error: fetched $actual, expected $SEED7_COMMIT ($SEED7_REF)" >&2
  exit 1
fi
echo "Seed7 $SEED7_REF at $SEED7_COMMIT"
python3 "$here/seed7-stepper/apply.py" "$dir/src"
cd "$dir/src"

case "$kind" in
  native)
    make depend
    make
    ;;
  emcc)
    cp mk_emccl.mak makefile
    make depend
    make
    make s7c
    ;;
  *)
    echo "usage: $0 native|emcc <dir>" >&2
    exit 2
    ;;
esac

rm -f ./*.o
