#!/bin/bash
# Builds html/tar1090.wasm and html/egm96.bin.
#   Needs clang with the wasm32 target and wasm-ld (LLVM 15+); no Emscripten.
#   The prebuilt outputs are committed, so installs do not need a compiler.
set -euo pipefail
cd "$(dirname "$0")"
CLANG=${CLANG:-clang}
"$CLANG" --target=wasm32 -O3 -nostdlib -ffreestanding -fno-builtin -mbulk-memory \
    -Wall -Wextra -Werror -Wno-unused-parameter \
    -Wl,--no-entry -Wl,--strip-all -Wl,--export-dynamic -Wl,--initial-memory=131072 \
    -Wl,-z,stack-size=32768 \
    -o ../html/tar1090.wasm tar1090.c
echo "html/tar1090.wasm: $(stat -c %s ../html/tar1090.wasm) bytes"
if [[ ! -f ../html/egm96.bin || "${REBUILD_GEOID:-}" == 1 ]]; then
    node pack-egm96.js ../html/libs/egm96-universal-1.1.0.min.js ../html/egm96.bin
fi
