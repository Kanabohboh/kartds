#!/bin/sh
# core.wasm の作り直し（普段は不要）。clang と lld (wasm-ld) があれば他は何も要らない。
cd "$(dirname "$0")/src" || exit 1
clang++ --target=wasm32 -std=c++17 -O3 -w -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdlib \
  -mbulk-memory -mnontrapping-fptoint -msign-ext -Wl,--no-entry -Wl,--lto-O3 -flto -Wl,-z,stack-size=262144 -Wl,--strip-all \
  cpu.cpp system.cpp bios.cpp cart.cpp gpu2d.cpp gpu3d.cpp spu.cpp wasm.cpp -o ../core.wasm && ls -l ../core.wasm
