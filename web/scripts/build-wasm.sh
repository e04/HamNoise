#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."

TMP_DIR="${TMPDIR:-/tmp}/hamnoise-wasm-build"
mkdir -p "$TMP_DIR"

# Regenerate INT8 quantized weight headers if missing
if [[ ! -f wasm/generated/cw_model_weights_q8.h || ! -f wasm/generated/voice_model_weights_q8.h ]]; then
  python3 wasm/quantize_weights.py
fi

COMMON_FLAGS=(
  -O3
  -msimd128
  -fno-math-errno
  -ffp-contract=fast
  -DMPTF_USE_INT8=1
  -DDENOISE_WEB_TARGET_CW=1
  -DDENOISE_WEB_TARGET_VOICE=1
  -Iwasm
  -Iwasm/generated
)

EXPORTS=(
  -Wl,--export=denoise_web_init
  -Wl,--export=denoise_web_reset
  -Wl,--export=denoise_web_input_ptr
  -Wl,--export=denoise_web_output_ptr
  -Wl,--export=denoise_web_gains_ptr
  -Wl,--export=denoise_web_in_spec_ptr
  -Wl,--export=denoise_web_out_spec_ptr
  -Wl,--export=denoise_web_set_model
  -Wl,--export=denoise_web_process_hop
  -Wl,--export=denoise_web_sample_rate
  -Wl,--export=denoise_web_hop_length
  -Wl,--export=denoise_web_input_bins
  -Wl,--export=denoise_web_algorithmic_latency_hops
)

emcc "${COMMON_FLAGS[@]}" -std=c11 -c wasm/denoise_web.c -o "$TMP_DIR/denoise_web.o"
em++ "${COMMON_FLAGS[@]}" -std=c++17 -fno-exceptions -fno-rtti -c wasm/mptf_engine.cpp -o "$TMP_DIR/mptf_engine.o"

em++ \
  "$TMP_DIR/denoise_web.o" \
  "$TMP_DIR/mptf_engine.o" \
  --no-entry \
  "${EXPORTS[@]}" \
  -Wl,--strip-all \
  -s STANDALONE_WASM=1 \
  -s ERROR_ON_UNDEFINED_SYMBOLS=0 \
  -o "public/denoise.wasm"

ls -lh public/denoise.wasm
