#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."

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

build_target() {
  local name="$1"
  local out="$2"
  local target_cw="$3"
  local target_voice="$4"
  local target_tmp="$TMP_DIR/$name"
  mkdir -p "$target_tmp"

  local target_flags=(
    "${COMMON_FLAGS[@]}"
    "-DDENOISE_WEB_TARGET_CW=$target_cw"
    "-DDENOISE_WEB_TARGET_VOICE=$target_voice"
  )

  emcc "${target_flags[@]}" -std=c11 -c wasm/denoise_web.c -o "$target_tmp/denoise_web.o"
  emcc "${target_flags[@]}" -std=c11 -c ../core/src/denoise_audio.c -o "$target_tmp/denoise_audio.o"
  emcc "${target_flags[@]}" -std=c11 -c ../core/src/denoise_gru.c -o "$target_tmp/denoise_gru.o"
  em++ "${target_flags[@]}" -std=c++17 -c wasm/v2/voice_v2_engine.cpp -o "$target_tmp/voice_v2_engine.o"

  em++ \
    "$target_tmp/denoise_web.o" \
    "$target_tmp/denoise_audio.o" \
    "$target_tmp/denoise_gru.o" \
    "$target_tmp/voice_v2_engine.o" \
    --no-entry \
    "${EXPORTS[@]}" \
    -s STANDALONE_WASM=1 \
    -s ERROR_ON_UNDEFINED_SYMBOLS=0 \
    -o "$out"
}

build_target "cw" "public/denoise-cw.wasm" 1 0
build_target "voice" "public/denoise-voice.wasm" 0 1
