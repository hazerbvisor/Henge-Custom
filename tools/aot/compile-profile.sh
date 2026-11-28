#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
build=${HENGE_AOT_BUILD_DIR:-"$root/build/aot"}
if [ ! -x "$build/henge-aot" ]; then
    "$root/tools/aot/build-termux.sh"
fi
exec "$build/henge-aot" profile "$@"
