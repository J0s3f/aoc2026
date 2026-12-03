#!/usr/bin/env bash
# Build Seed7 from a pinned commit; used by the CI workflow and by ci/Containerfile.
#
#   ci/build-seed7.sh native <dir>   interpreter s7 (needs gcc, make, libx11-dev, libncurses-dev)
#   ci/build-seed7.sh emcc   <dir>   Emscripten build incl. the compiler s7c.js
#                                    (needs emcc + node on PATH, and gcc for helper tools)
#
# The library path is compiled into the binaries, so <dir> must stay where it is built.
set -euo pipefail

# Seed7_release_2026-07-11 (lightweight tag); pinned by commit so a moved tag cannot
# change what is built. Update both lines together.
SEED7_TAG=Seed7_release_2026-07-11
SEED7_COMMIT=1a7f0748102c216f33a47ef6a62e4d8f39fe0de1

# The Emscripten build of this release does not compile without the fixes from the open
# upstream PR ThomasMertes/seed7#147 (see ci/patches/seed7-emcc-build-fixes.patch);
# reported as ThomasMertes/seed7#153.
# The patch is only applied to the exact files it was written for, and must produce
# exactly the expected files; any other hash stops the build.
PATCH=$(cd "$(dirname "$0")" && pwd)/patches/seed7-emcc-build-fixes.patch
#                    file             sha256 before                                                    sha256 after
PATCHED_FILES=(
  "src/gkb_emc.c    a93146b3a4add721682fd35a2bf77a398880e2f426238ef5b95cd9d134217a9a 37c017f18bc577c2f93ce9e5a69eb5371c000600d3e4fb0c63a1ee5589cb1bca"
  "src/con_emc.c    eb7ef48e0de6c105995744864a465893277310fa6c0eaa8c9bffef14c6e9ae50 4e83023a252d7bccf40f59ae873599a4b90ea0f93c8096494b2318422de7f246"
  "src/fil_emc.c    824bf3b4a0f73d64a73cbbf264658b668e3d23fde045f534a6f26d633ee4a387 9694bce8112b279499e56a7047a858175919874682de515f374be47c56207954"
  "src/chkccomp.c   d38d9fbd983cceb46b09844b23aa5b56f3cd163e0016d64c782405b491c9744d c2d3f1a9795f1779098caa3466895b06cab456edac7c41c49c4c954c7e0cc7aa"
)

kind=$1
dir=$2

sha256() { sha256sum "$1" | cut -d' ' -f1; }

# check_hashes <column: 2 = before, 3 = after>
check_hashes() {
  local entry file expected
  for entry in "${PATCHED_FILES[@]}"; do
    read -r -a fields <<< "$entry"
    file=${fields[0]}
    expected=${fields[$(( $1 - 1 ))]}
    if [ "$(sha256 "$dir/$file")" != "$expected" ]; then
      echo "error: $file has sha256 $(sha256 "$dir/$file"), expected $expected" >&2
      echo "       (the Emscripten patch no longer fits; check whether upstream fixed it)" >&2
      exit 1
    fi
  done
}

git init -q "$dir"
git -C "$dir" fetch -q --depth 1 https://github.com/ThomasMertes/seed7.git "$SEED7_COMMIT"
git -C "$dir" checkout -q FETCH_HEAD
actual=$(git -C "$dir" rev-parse HEAD)
if [ "$actual" != "$SEED7_COMMIT" ]; then
  echo "error: fetched $actual, expected $SEED7_COMMIT ($SEED7_TAG)" >&2
  exit 1
fi
echo "Seed7 $SEED7_TAG at $SEED7_COMMIT"
cd "$dir/src"

case "$kind" in
  native)
    make depend
    make
    ;;
  emcc)
    check_hashes 2
    git -C "$dir" apply "$PATCH"
    check_hashes 3
    echo "applied $(basename "$PATCH") (sha256 of ${#PATCHED_FILES[@]} files verified before and after)"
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
