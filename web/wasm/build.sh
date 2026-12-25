#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
"${WASI_SDK_PATH:?Set WASI_SDK_PATH to wasi-sdk 35}/bin/clang" -Oz -I. -mexec-model=reactor \
    -Wl,--export=begin,--export=next,--export=word,--export=position,--max-memory=4194304,--strip-all \
    web/wasm/bridge.c lexer.c memory.c -o web/public/lexer.wasm
