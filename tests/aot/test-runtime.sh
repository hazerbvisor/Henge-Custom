#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$root"
build=${HENGE_AOT_BUILD_DIR:-"$root/build/aot"}
testdir="$build/runtime"
mkdir -p "$testdir"
"$build/henge-aot" block "$testdir/valid.cache" 0x10000 7 \
    0x10000201 0xf9400022 0x91001440 0xb4000063
"$build/henge-aot" block "$testdir/pac.cache" 0x10100 7 0xdac143e4 0x14000001
python3 - "$testdir" <<'PY'
import pathlib
import sys

directory = pathlib.Path(sys.argv[1])
cache = bytearray((directory / "valid.cache").read_bytes())
corrupt = bytearray(cache)
corrupt[-1] ^= 1
(directory / "corrupt.cache").write_bytes(corrupt)
cache[92] ^= 1  # replace the first native word, then recalculate the file checksum
checksum = 14695981039346656037
for byte in cache[:-8]:
    checksum = ((checksum ^ byte) * 1099511628211) & ((1 << 64) - 1)
cache[-8:] = checksum.to_bytes(8, "little")
(directory / "forged.cache").write_bytes(cache)
PY
case $(uname -s) in
    Darwin)
        make build/test_aot_runtime
        runner=build/test_aot_runtime
        ;;
    Linux)
        cc=${CC:-clang}
        "$cc" -include tests/aot/compat/enter.h -c host/enter.S -o "$testdir/enter.o"
        "$cc" -std=c11 -D_GNU_SOURCE -O2 -Icore -Ihost -Itests/aot/compat \
            -mgeneral-regs-only -c core/mmu.c -o "$testdir/mmu.o"
        build_fingerprint=$(python3 tools/aot/fingerprint.py)
        "$cc" -std=c11 -D_GNU_SOURCE -DHV_TRANSLATOR_BUILD="${build_fingerprint}ULL" \
            -O2 -Icore -Ihost -Itests/aot/compat tests/aot/test_runtime.c tests/aot/compat/ulock.c core/aot_cache.c core/aot_profile.c core/classify.c core/dispatch.c \
            core/exception.c core/machine.c core/mem_decode.c core/memop.c core/operands.c \
            core/sysreg.c core/translate.c host/jit_region.c "$testdir/enter.o" "$testdir/mmu.o" \
            -pthread -ldl -lz -Wl,-z,noexecstack -o "$testdir/test_aot_runtime"
        runner="$testdir/test_aot_runtime"
        ;;
    *)
        echo "The runtime test requires an ARM64 Mac or Linux host." >&2
        exit 1
        ;;
esac
"$runner" "$testdir/valid.cache" "$testdir/corrupt.cache" "$testdir/forged.cache" \
    "$testdir/runtime.hengeprofile" "$testdir/persistent.cache" "$testdir/pac.cache"
"$build/henge-aot" profile "$testdir/runtime.hengeprofile" "$testdir/runtime-offline.cache"
test -s "$testdir/runtime-offline.cache"
