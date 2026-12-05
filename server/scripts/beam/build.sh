#!/usr/bin/env bash
# Build Beam server 2.0 in MSYS2 UCRT64, release, no docs/tests.
set -euo pipefail
export BRANCH=beam2
cd "$(dirname "$0")/../.."
export BUILD_VERSION="${BUILD_VERSION:-$(sed -n 's/^project(Beam VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)}"
[[ "$BUILD_VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
# npm runs package install scripts with plain "node" (esbuild): Node.js must be on PATH
export PATH="/c/Program Files/nodejs:$PATH"
  cmake -B cmake-build-release -G Ninja -S . \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_DOCS=OFF \
    -DBUILD_TESTS=OFF \
    "-DBEAM_RUST_NETWORK_TARGET_DIR=${BEAM_RUST_NETWORK_TARGET_DIR:-}" \
    "-DBEAM_RUST_HOST_TARGET_DIR=${BEAM_RUST_HOST_TARGET_DIR:-}" \
    -DSUNSHINE_PUBLISHER_NAME="Project Beam" \
    -DSUNSHINE_PUBLISHER_WEBSITE=https://jughodorf.github.io/beam-site/ \
    -DSUNSHINE_PUBLISHER_ISSUE_URL= \
    -DNPM="C:/Program Files/nodejs/npm.cmd"
# Few jobs: with 16 GB RAM and a small page file more parallel compilers run out
# of memory ("cc1plus.exe: out of memory"). BEAM_JOBS=8 on a bigger machine.
ninja -C cmake-build-release -j "${BEAM_JOBS:-3}"
echo "SERVER BUILD OK: cmake-build-release/beam-server.exe"
