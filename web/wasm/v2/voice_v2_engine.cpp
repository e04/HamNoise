#include "voice_v2_engine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

#include "voice_v2_model_weights.h"

#ifdef __wasm_simd128__
#include <wasm_simd128.h>
#endif

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr int kTimeGates = 4 * V2_HIDDEN;
constexpr int kBandHidden = V2_HIDDEN / 2;
constexpr int kBandGates = 4 * kBandHidden;
constexpr int kContext = V2_N_FFT - V2_HOP;
constexpr float kOlaEps = 1.0e-8f;

struct VoiceV2State {
    bool initialized = false;
    float window[V2_N_FFT]{};
    float cos_table[V2_BINS][V2_N_FFT]{};
    float sin_table[V2_BINS][V2_N_FFT]{};
    float input_frame[V2_N_FFT]{};
    float spec_re[V2_BINS]{};
    float spec_im[V2_BINS]{};
    float enhanced_re[V2_BINS]{};
    float enhanced_im[V2_BINS]{};
    float ola[V2_N_FFT]{};
    float ola_norm[V2_N_FFT]{};
    float encoded[V2_BANDS][V2_HIDDEN]{};
    float time_h[V2_BLOCKS][V2_BANDS][V2_HIDDEN]{};
    float time_c[V2_BLOCKS][V2_BANDS][V2_HIDDEN]{};
    float gains[V2_BINS]{};
};

VoiceV2State g_state;

inline float sigmoid(float x)
{
    return 1.0f / (1.0f + std::exp(-x));
}

float dot_product(const float *a, const float *b, int count)
{
#ifdef __wasm_simd128__
    v128_t acc = wasm_f32x4_splat(0.0f);
    int i = 0;
    for (; i + 3 < count; i += 4) {
        const v128_t av = wasm_v128_load(a + i);
        const v128_t bv = wasm_v128_load(b + i);
        acc = wasm_f32x4_add(acc, wasm_f32x4_mul(av, bv));
    }
    float sum = wasm_f32x4_extract_lane(acc, 0) + wasm_f32x4_extract_lane(acc, 1) +
        wasm_f32x4_extract_lane(acc, 2) + wasm_f32x4_extract_lane(acc, 3);
    for (; i < count; ++i) {
        sum += a[i] * b[i];
    }
    return sum;
#else
    float sum = 0.0f;
    for (int i = 0; i < count; ++i) {
        sum += a[i] * b[i];
    }
    return sum;
#endif
}

void linear(const float *weight, const float *bias, const float *input, float *output, int rows, int cols)
{
    for (int row = 0; row < rows; ++row) {
        output[row] = dot_product(weight + (row * cols), input, cols) + bias[row];
    }
}

void layer_norm(const float *input, const float *weight, const float *bias, float *output, int count)
{
    float mean = 0.0f;
    for (int i = 0; i < count; ++i) {
        mean += input[i];
    }
    mean /= static_cast<float>(count);

    float variance = 0.0f;
    for (int i = 0; i < count; ++i) {
        const float centered = input[i] - mean;
        variance += centered * centered;
    }
    const float inv_std = 1.0f / std::sqrt((variance / static_cast<float>(count)) + V2_LAYER_NORM_EPS);
    for (int i = 0; i < count; ++i) {
        output[i] = ((input[i] - mean) * inv_std * weight[i]) + bias[i];
    }
}

void lstm_step(
    const float *weight_ih,
    const float *weight_hh,
    const float *bias_ih,
    const float *bias_hh,
    const float *input,
    float *hidden,
    float *cell,
    float *output,
    int input_size,
    int hidden_size
)
{
    float gates[4 * V2_HIDDEN];
    const int gate_count = 4 * hidden_size;
    for (int gate = 0; gate < gate_count; ++gate) {
        gates[gate] = bias_ih[gate] + bias_hh[gate] +
            dot_product(weight_ih + (gate * input_size), input, input_size) +
            dot_product(weight_hh + (gate * hidden_size), hidden, hidden_size);
    }

    for (int i = 0; i < hidden_size; ++i) {
        const float in_gate = sigmoid(gates[i]);
        const float forget_gate = sigmoid(gates[hidden_size + i]);
        const float cell_gate = std::tanh(gates[(2 * hidden_size) + i]);
        const float out_gate = sigmoid(gates[(3 * hidden_size) + i]);
        cell[i] = (forget_gate * cell[i]) + (in_gate * cell_gate);
        hidden[i] = out_gate * std::tanh(cell[i]);
        output[i] = hidden[i];
    }
}

void make_tables(VoiceV2State &state)
{
    for (int n = 0; n < V2_N_FFT; ++n) {
        state.window[n] = 0.5f - (0.5f * std::cos((2.0f * kPi * static_cast<float>(n)) / static_cast<float>(V2_N_FFT)));
    }
    for (int bin = 0; bin < V2_BINS; ++bin) {
        for (int n = 0; n < V2_N_FFT; ++n) {
            const float angle = (2.0f * kPi * static_cast<float>(bin * n)) / static_cast<float>(V2_N_FFT);
            state.cos_table[bin][n] = std::cos(angle);
            state.sin_table[bin][n] = std::sin(angle);
        }
    }
}

void analyze_frame(VoiceV2State &state)
{
    for (int bin = 0; bin < V2_BINS; ++bin) {
        float re = 0.0f;
        float im = 0.0f;
        for (int n = 0; n < V2_N_FFT; ++n) {
            const float value = state.input_frame[n] * state.window[n];
            re += value * state.cos_table[bin][n];
            im -= value * state.sin_table[bin][n];
        }
        state.spec_re[bin] = re;
        state.spec_im[bin] = im;
    }
}

void synthesize_frame(VoiceV2State &state, float *frame_out)
{
    for (int n = 0; n < V2_N_FFT; ++n) {
        float value = state.enhanced_re[0];
        for (int bin = 1; bin < V2_BINS - 1; ++bin) {
            value += 2.0f * (
                (state.enhanced_re[bin] * state.cos_table[bin][n]) -
                (state.enhanced_im[bin] * state.sin_table[bin][n])
            );
        }
        value += (state.enhanced_re[V2_BINS - 1] * state.cos_table[V2_BINS - 1][n]) -
            (state.enhanced_im[V2_BINS - 1] * state.sin_table[V2_BINS - 1][n]);
        frame_out[n] = (value / static_cast<float>(V2_N_FFT)) * state.window[n];
    }
}

void shift_left(float *values, int count, int amount)
{
    std::memmove(values, values + amount, static_cast<std::size_t>(count - amount) * sizeof(float));
    std::memset(values + (count - amount), 0, static_cast<std::size_t>(amount) * sizeof(float));
}

void encode_bands(VoiceV2State &state)
{
    int bin_offset = 0;
    for (int band = 0; band < V2_BANDS; ++band) {
        const int width = v2_band_widths[band];
        float features[2 * 73];
        for (int i = 0; i < width; ++i) {
            features[i] = state.spec_re[bin_offset + i];
            features[width + i] = state.spec_im[bin_offset + i];
        }

        float projected[V2_HIDDEN];
        linear(v2_encoder_proj_weight[band], v2_encoder_proj_bias[band], features, projected, V2_HIDDEN, 2 * width);
        layer_norm(projected, v2_encoder_norm_weight[band], v2_encoder_norm_bias[band], state.encoded[band], V2_HIDDEN);
        bin_offset += width;
    }
}

void run_time_path(VoiceV2State &state, int block)
{
    for (int band = 0; band < V2_BANDS; ++band) {
        float normalized[V2_HIDDEN];
        float lstm_out[V2_HIDDEN];
        float projected[V2_HIDDEN];
        layer_norm(state.encoded[band], v2_time_norm_weight[block], v2_time_norm_bias[block], normalized, V2_HIDDEN);
        lstm_step(
            v2_time_lstm_weight_ih[block],
            v2_time_lstm_weight_hh[block],
            v2_time_lstm_bias_ih[block],
            v2_time_lstm_bias_hh[block],
            normalized,
            state.time_h[block][band],
            state.time_c[block][band],
            lstm_out,
            V2_HIDDEN,
            V2_HIDDEN
        );
        linear(v2_time_proj_weight[block], v2_time_proj_bias[block], lstm_out, projected, V2_HIDDEN, V2_HIDDEN);
        for (int i = 0; i < V2_HIDDEN; ++i) {
            state.encoded[band][i] += projected[i];
        }
    }
}

void run_band_path(VoiceV2State &state, int block)
{
    float normalized[V2_BANDS][V2_HIDDEN];
    float forward[V2_BANDS][kBandHidden];
    float reverse[V2_BANDS][kBandHidden];
    float hidden[kBandHidden]{};
    float cell[kBandHidden]{};

    for (int band = 0; band < V2_BANDS; ++band) {
        layer_norm(state.encoded[band], v2_band_norm_weight[block], v2_band_norm_bias[block], normalized[band], V2_HIDDEN);
    }

    for (int band = 0; band < V2_BANDS; ++band) {
        lstm_step(
            v2_band_lstm_weight_ih[block],
            v2_band_lstm_weight_hh[block],
            v2_band_lstm_bias_ih[block],
            v2_band_lstm_bias_hh[block],
            normalized[band],
            hidden,
            cell,
            forward[band],
            V2_HIDDEN,
            kBandHidden
        );
    }

    std::memset(hidden, 0, sizeof(hidden));
    std::memset(cell, 0, sizeof(cell));
    for (int band = V2_BANDS - 1; band >= 0; --band) {
        lstm_step(
            v2_band_lstm_weight_ih_reverse[block],
            v2_band_lstm_weight_hh_reverse[block],
            v2_band_lstm_bias_ih_reverse[block],
            v2_band_lstm_bias_hh_reverse[block],
            normalized[band],
            hidden,
            cell,
            reverse[band],
            V2_HIDDEN,
            kBandHidden
        );
    }

    for (int band = 0; band < V2_BANDS; ++band) {
        float bi_out[V2_HIDDEN];
        float projected[V2_HIDDEN];
        for (int i = 0; i < kBandHidden; ++i) {
            bi_out[i] = forward[band][i];
            bi_out[kBandHidden + i] = reverse[band][i];
        }
        linear(v2_band_proj_weight[block], v2_band_proj_bias[block], bi_out, projected, V2_HIDDEN, V2_HIDDEN);
        for (int i = 0; i < V2_HIDDEN; ++i) {
            state.encoded[band][i] += projected[i];
        }
    }
}

void decode_mask_and_apply(VoiceV2State &state, int enabled)
{
    if (!enabled) {
        for (int bin = 0; bin < V2_BINS; ++bin) {
            state.enhanced_re[bin] = state.spec_re[bin];
            state.enhanced_im[bin] = state.spec_im[bin];
            state.gains[bin] = 1.0f;
        }
        return;
    }

    int bin_offset = 0;
    for (int band = 0; band < V2_BANDS; ++band) {
        const int width = v2_band_widths[band];
        const int proj_outputs = 4 * width;
        float normalized[V2_HIDDEN];
        float projected[4 * 73];
        float raw[2 * 73];

        layer_norm(state.encoded[band], v2_decoder_norm_weight[band], v2_decoder_norm_bias[band], normalized, V2_HIDDEN);
        linear(v2_decoder_proj_weight[band], v2_decoder_proj_bias[band], normalized, projected, proj_outputs, V2_HIDDEN);
        for (int i = 0; i < 2 * width; ++i) {
            raw[i] = projected[i] * sigmoid(projected[(2 * width) + i]);
        }

        for (int i = 0; i < width; ++i) {
            const int bin = bin_offset + i;
            const float raw_re = raw[i] + 1.0f;
            const float raw_im = raw[width + i];
            const float magnitude = std::max(std::sqrt((raw_re * raw_re) + (raw_im * raw_im)), 1.0e-8f);
            const float gain = std::tanh(magnitude);
            const float scale = gain / magnitude;
            const float mask_re = raw_re * scale;
            const float mask_im = raw_im * scale;
            state.enhanced_re[bin] = (mask_re * state.spec_re[bin]) - (mask_im * state.spec_im[bin]);
            state.enhanced_im[bin] = (mask_re * state.spec_im[bin]) + (mask_im * state.spec_re[bin]);
            state.gains[bin] = gain;
        }
        bin_offset += width;
    }
}

void process_model_frame(VoiceV2State &state, int enabled)
{
    if (enabled) {
        encode_bands(state);
        for (int block = 0; block < V2_BLOCKS; ++block) {
            run_time_path(state, block);
            run_band_path(state, block);
        }
    }
    decode_mask_and_apply(state, enabled);
}

} // namespace

extern "C" int voice_v2_init(void)
{
    if (!g_state.initialized) {
        std::memset(&g_state, 0, sizeof(g_state));
        make_tables(g_state);
        g_state.initialized = true;
    }
    return 0;
}

extern "C" void voice_v2_reset(void)
{
    if (!g_state.initialized) {
        std::memset(&g_state, 0, sizeof(g_state));
        return;
    }
    std::memset(g_state.input_frame, 0, sizeof(g_state.input_frame));
    std::memset(g_state.spec_re, 0, sizeof(g_state.spec_re));
    std::memset(g_state.spec_im, 0, sizeof(g_state.spec_im));
    std::memset(g_state.enhanced_re, 0, sizeof(g_state.enhanced_re));
    std::memset(g_state.enhanced_im, 0, sizeof(g_state.enhanced_im));
    std::memset(g_state.ola, 0, sizeof(g_state.ola));
    std::memset(g_state.ola_norm, 0, sizeof(g_state.ola_norm));
    std::memset(g_state.encoded, 0, sizeof(g_state.encoded));
    std::memset(g_state.time_h, 0, sizeof(g_state.time_h));
    std::memset(g_state.time_c, 0, sizeof(g_state.time_c));
    std::memset(g_state.gains, 0, sizeof(g_state.gains));
}

extern "C" int voice_v2_process_hop(int enabled, const float *input_hop, float *output_hop, float *gains)
{
    if (input_hop == nullptr || output_hop == nullptr || gains == nullptr) {
        return -1;
    }
    if (!g_state.initialized) {
        const int status = voice_v2_init();
        if (status != 0) {
            return status;
        }
    }

    shift_left(g_state.input_frame, V2_N_FFT, V2_HOP);
    std::memcpy(g_state.input_frame + kContext, input_hop, V2_HOP * sizeof(float));

    analyze_frame(g_state);
    process_model_frame(g_state, enabled != 0);

    float frame_out[V2_N_FFT];
    synthesize_frame(g_state, frame_out);
    for (int i = 0; i < V2_N_FFT; ++i) {
        g_state.ola[i] += frame_out[i];
        g_state.ola_norm[i] += g_state.window[i] * g_state.window[i];
    }

    for (int i = 0; i < V2_HOP; ++i) {
        output_hop[i] = (g_state.ola_norm[i] > kOlaEps) ? (g_state.ola[i] / g_state.ola_norm[i]) : 0.0f;
    }
    std::memcpy(gains, g_state.gains, V2_BINS * sizeof(float));

    shift_left(g_state.ola, V2_N_FFT, V2_HOP);
    shift_left(g_state.ola_norm, V2_N_FFT, V2_HOP);
    return 1;
}
