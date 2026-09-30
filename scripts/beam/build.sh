#!/usr/bin/env bash
# Build Beam server 2.0 (Apollo fork) in MSYS2 UCRT64, release, no docs/tests.
set -euo pipefail
cd "$(dirname "$0")/../.."
# npm runs package install scripts with plain "node" (esbuild): Node.js must be on PATH
export PATH="/c/Program Files/nodejs:$PATH"
if [ ! -f cmake-build-release/build.ninja ]; then
  cmake -B cmake-build-release -G Ninja -S . \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_DOCS=OFF \
    -DBUILD_TESTS=OFF \
    -DNPM="C:/Program Files/nodejs/npm.cmd"
fi
# Few jobs: with 16 GB RAM and a small page file more parallel compilers run out
# of memory ("cc1plus.exe: out of memory"). BEAM_JOBS=8 on a bigger machine.
ninja -C cmake-build-release -j "${BEAM_JOBS:-3}"
echo "SERVER BUILD OK: cmake-build-release/beam-server.exe"
