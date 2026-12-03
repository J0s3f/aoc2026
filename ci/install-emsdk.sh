#!/usr/bin/env bash
# Install a pinned Emscripten SDK into <dir>; used by the CI workflow and by ci/Containerfile.
#
#   ci/install-emsdk.sh <dir>
#
# <dir> must be the same path every time: the Emscripten build of Seed7 saves the
# environment it was built in (bin/emcc_env.ini, including PATH and EMSDK), and its s7c
# runs emcc from that saved PATH. A Seed7 build cached from an emsdk in another place
# cannot find emcc ("The shell command returned -1").
set -euo pipefail

# emsdk 7.0.1 = tag 7.0.1 of emscripten-core/emsdk; pinned by commit so a moved tag cannot
# change what is installed. Update both lines together.
EMSDK_VERSION=7.0.1
EMSDK_COMMIT=a7c808831a666cc903fedb906c171a718cd97341

dir=$1

git init -q "$dir"
git -C "$dir" fetch -q --depth 1 https://github.com/emscripten-core/emsdk.git "$EMSDK_COMMIT"
git -C "$dir" checkout -q FETCH_HEAD
actual=$(git -C "$dir" rev-parse HEAD)
if [ "$actual" != "$EMSDK_COMMIT" ]; then
  echo "error: fetched $actual, expected $EMSDK_COMMIT (emsdk $EMSDK_VERSION)" >&2
  exit 1
fi
cd "$dir"
./emsdk install "$EMSDK_VERSION"
./emsdk activate "$EMSDK_VERSION"
rm -rf downloads   # the unpacked SDK is all that is needed
