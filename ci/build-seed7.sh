#!/usr/bin/env bash
# Build Seed7 from a pinned commit; used by the CI workflow and by ci/Containerfile.
#
#   ci/build-seed7.sh native <dir>   interpreter s7 (needs gcc, make, libx11-dev, libncurses-dev)
#   ci/build-seed7.sh emcc   <dir>   Emscripten build incl. the compiler s7c.js
#                                    (needs emcc + node on PATH, and gcc for helper tools)
#
# Both add the step tracer from ci/seed7-stepper to the interpreter (options -y, -Y, -W;
# used by the step-through debugger on the web page). emcc also links the interpreter and
# s7c config used for the web page (see below). Compiled programs are not traced.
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
    # For the web page: Seed7 links with -g and without -O, so Binaryen's post-link
    # optimizer never runs, and with ASYNCIFY, which only interactive keyboard and graphics
    # input needs (the page has neither). Linked with -O3 instead, without those, the same
    # objects give byte-identical output, at a fraction of the size, up to 20 times faster,
    # and the interpreter needs ~75 KB of JavaScript stack instead of 400-800 KB (worker
    # threads on Android only have ~500 KB). s7 itself keeps the original flags.
    #   bin/s7step.js + s7step.wasm   the interpreter (with the step tracer) for the page
    #   bin/cc_conf_web.prop          s7c config with these link flags (s7c -c web)
    strip_flags='s/(^| )-g( |$)/ /; s/ -gsource-map//; s/ -s ASYNCIFY_STACK_SIZE=[0-9]+//; s/ -s ASYNCIFY//'
    ldflags=$(make -s --eval='web-ldflags: ; @echo $(LDFLAGS)' web-ldflags | sed -E "$strip_flags" | tr -d "'")
    inputs=$(make -s --eval='web-inputs: ; @echo $(OBJ) $(ALL_S7_LIBS) $(ALL_SYSTEM_LIBS) --pre-js ../bin/$(SPECIAL_LIB)' web-inputs)
    set -f  # the flags contain [...]
    # shellcheck disable=SC2086
    emcc -O3 $ldflags $inputs -o ../bin/s7step.js
    set +f
    sed -E "/^LINKER_FLAGS:/{s/(:[[:space:]]*)/\1-O3 /; $strip_flags}" \
      ../bin/cc_conf_emcc.prop > ../bin/cc_conf_web.prop
    echo "web link flags: -O3 $ldflags"
    grep '^LINKER_FLAGS:' ../bin/cc_conf_web.prop
    ;;
  *)
    echo "usage: $0 native|emcc <dir>" >&2
    exit 2
    ;;
esac

rm -f ./*.o
