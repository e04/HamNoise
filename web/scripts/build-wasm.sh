#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."

OUT="public/denoise.wasm"
TMP_DIR="${TMPDIR:-/tmp}/hamnoise-wasm-build"
mkdir -p "$TMP_DIR"

COMMON_FLAGS=(
  -O3
  -msimd128
  -I../core/include
  -I../core/generated
  -Iwasm
  -Iwasm/v2
  -Iwasm/v2/generated
)

EXPORTS=(
  -Wl,--export=denoise_web_init
  -Wl,--export=denoise_web_reset
  -Wl,--export=denoise_web_input_ptr
  -Wl,--export=denoise_web_output_ptr
  -Wl,--export=denoise_web_gains_ptr
  -Wl,--export=denoise_web_set_model
  -Wl,--export=denoise_web_process_hop
  -Wl,--export=denoise_web_sample_rate
  -Wl,--export=denoise_web_hop_length
  -Wl,--export=denoise_web_input_bins
  -Wl,--export=denoise_web_algorithmic_latency_hops
)

emcc "${COMMON_FLAGS[@]}" -std=c11 -c wasm/denoise_web.c -o "$TMP_DIR/denoise_web.o"
emcc "${COMMON_FLAGS[@]}" -std=c11 -c ../core/src/denoise_audio.c -o "$TMP_DIR/denoise_audio.o"
emcc "${COMMON_FLAGS[@]}" -std=c11 -c ../core/src/denoise_gru.c -o "$TMP_DIR/denoise_gru.o"
em++ "${COMMON_FLAGS[@]}" -std=c++17 -c wasm/v2/voice_v2_engine.cpp -o "$TMP_DIR/voice_v2_engine.o"

em++ \
  "$TMP_DIR/denoise_web.o" \
  "$TMP_DIR/denoise_audio.o" \
  "$TMP_DIR/denoise_gru.o" \
  "$TMP_DIR/voice_v2_engine.o" \
  --no-entry \
  "${EXPORTS[@]}" \
  -s STANDALONE_WASM=1 \
  -s ERROR_ON_UNDEFINED_SYMBOLS=0 \
  -o "$OUT"
