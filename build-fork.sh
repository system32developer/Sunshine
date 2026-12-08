#!/bin/bash
# Builds the Remote Control Sunshine fork and its MSI (run inside MSYS2 UCRT64).
# Usage: ./build-fork.sh 2026.1208.1
set -e
cd "$(dirname "$0")"
# CMake reads the CPU from this; it is missing when MSYS2 is started from another shell.
export PROCESSOR_ARCHITECTURE="${PROCESSOR_ARCHITECTURE:-AMD64}"
# The web UI needs native Windows Node.js (not the MSYS2 package).
export PATH="/c/Program Files/nodejs:$PATH"
export BRANCH=remote BUILD_VERSION="${1:?version, e.g. 2026.1208.1}"
cmake -B cmake-build-release -G Ninja -S . -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF -DBUILD_DOCS=OFF
ninja -C cmake-build-release
cd cmake-build-release
cpack -G WIX
