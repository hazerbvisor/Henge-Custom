#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
build=${HENGE_AOT_BUILD_DIR:-"$root/build/aot"}
cmake -S "$root/tools/aot" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$build" --parallel
printf '%s\n' "$build/henge-aot"
