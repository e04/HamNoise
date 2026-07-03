#include "voice_v2_engine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

#if DENOISE_WEB_TARGET_CW
#include "cw_v2_model_weights.h"
#endif
#if DENOISE_WEB_TARGET_VOICE
#include "voice_v2_model_weights.h"
#endif

#ifdef __wasm_simd128__
#include <wasm_simd128.h>
#endif

namespace {

#if DENOISE_WEB_TARGET_VOICE && DENOISE_WEB_TARGET_CW
static_assert(V2_SAMPLE_RATE == CW_V2_SAMPLE_RATE, "v2 models must share sample rate");
static_assert(V2_N_FFT == CW_V2_N_FFT, "v2 models must share FFT length");
static_assert(V2_HOP == CW_V2_HOP, "v2 models must share hop length");
static_assert(V2_BINS == CW_V2_BINS, "v2 models must share bin count");
#endif

#if DENOISE_WEB_TARGET_VOICE
constexpr int kBsrnnSampleRate = V2_SAMPLE_RATE;
constexpr int kBsrnnNfft = V2_N_FFT;
constexpr int kBsrnnHop = V2_HOP;
constexpr int kBsrnnBins = V2_BINS;
#elif DENOISE_WEB_TARGET_CW
constexpr int kBsrnnSampleRate = CW_V2_SAMPLE_RATE;
constexpr int kBsrnnNfft = CW_V2_N_FFT;
constexpr int kBsrnnHop = CW_V2_HOP;
constexpr int kBsrnnBins = CW_V2_BINS;
#else
#error "At least one denoise web target must be enabled"
#endif

static_assert(kBsrnnSampleRate == 9600, "v2 models must use the web denoise sample rate");

constexpr float kPi = 3.14159265358979323846f;
constexpr int kContext = kBsrnnNfft - kBsrnnHop;
constexpr int kMaxHidden = 96;
constexpr int kMaxBandHidden = kMaxHidden / 2;
constexpr int kMaxBands = 48;
constexpr int kMaxBlocks = 6;
constexpr int kMaxBandWidth = 73;
constexpr float kOlaEps = 1.0e-8f;

enum class MaskMode {
    Tanh,
    ClipMagnitude,
};

struct BsrnnWeights {
    int bands;
    int hidden;
    int blocks;
    float layer_norm_eps;
    MaskMode mask_mode;
    float max_mask_magnitude;
    const int *band_widths;

    const float *const *encoder_proj_weight;
    const float *const *encoder_proj_bias;
    const float *const *encoder_norm_weight;
    const float *const *encoder_norm_bias;

    const float *const *time_norm_weight;
    const float *const *time_norm_bias;
    const float *const *time_lstm_weight_ih;
    const float *const *time_lstm_weight_hh;
    const float *const *time_lstm_bias_ih;
    const float *const *time_lstm_bias_hh;
    const float *const *time_proj_weight;
    const float *const *time_proj_bias;

    const float *const *band_norm_weight;
    const float *const *band_norm_bias;
    const float *const *band_lstm_weight_ih;
    const float *const *band_lstm_weight_hh;
    const float *const *band_lstm_bias_ih;
    const float *const *band_lstm_bias_hh;
    const float *const *band_lstm_weight_ih_reverse;
    const float *const *band_lstm_weight_hh_reverse;
    const float *const *band_lstm_bias_ih_reverse;
    const float *const *band_lstm_bias_hh_reverse;
    const float *const *band_proj_weight;
    const float *const *band_proj_bias;

    const float *const *decoder_norm_weight;
    const float *const *decoder_norm_bias;
    const float *const *decoder_proj_weight;
    const float *const *decoder_proj_bias;
};

struct BsrnnState {
    bool initialized = false;
    float window[kBsrnnNfft]{};
    float cos_table[kBsrnnBins][kBsrnnNfft]{};
    float sin_table[kBsrnnBins][kBsrnnNfft]{};
    float input_frame[kBsrnnNfft]{};
    float spec_re[kBsrnnBins]{};
    float spec_im[kBsrnnBins]{};
    float enhanced_re[kBsrnnBins]{};
    float enhanced_im[kBsrnnBins]{};
    float ola[kBsrnnNfft]{};
    float ola_norm[kBsrnnNfft]{};
    float encoded[kMaxBands][kMaxHidden]{};
    float time_h[kMaxBlocks][kMaxBands][kMaxHidden]{};
    float time_c[kMaxBlocks][kMaxBands][kMaxHidden]{};
    float gains[kBsrnnBins]{};
};

#if DENOISE_WEB_TARGET_VOICE
const BsrnnWeights kVoiceWeights = {
    V2_BANDS,
    V2_HIDDEN,
    V2_BLOCKS,
    V2_LAYER_NORM_EPS,
    MaskMode::Tanh,
    0.0f,
    v2_band_widths,
    v2_encoder_proj_weight,
    v2_encoder_proj_bias,
    v2_encoder_norm_weight,
    v2_encoder_norm_bias,
    v2_time_norm_weight,
    v2_time_norm_bias,
    v2_time_lstm_weight_ih,
    v2_time_lstm_weight_hh,
    v2_time_lstm_bias_ih,
    v2_time_lstm_bias_hh,
    v2_time_proj_weight,
    v2_time_proj_bias,
    v2_band_norm_weight,
    v2_band_norm_bias,
    v2_band_lstm_weight_ih,
    v2_band_lstm_weight_hh,
    v2_band_lstm_bias_ih,
    v2_band_lstm_bias_hh,
    v2_band_lstm_weight_ih_reverse,
    v2_band_lstm_weight_hh_reverse,
    v2_band_lstm_bias_ih_reverse,
    v2_band_lstm_bias_hh_reverse,
    v2_band_proj_weight,
    v2_band_proj_bias,
    v2_decoder_norm_weight,
    v2_decoder_norm_bias,
    v2_decoder_proj_weight,
    v2_decoder_proj_bias,
};
#endif

#if DENOISE_WEB_TARGET_CW
const BsrnnWeights kCwWeights = {
    CW_V2_BANDS,
    CW_V2_HIDDEN,
    CW_V2_BLOCKS,
    CW_V2_LAYER_NORM_EPS,
    MaskMode::ClipMagnitude,
    CW_V2_MAX_MASK_MAGNITUDE,
    cw_v2_band_widths,
    cw_v2_encoder_proj_weight,
    cw_v2_encoder_proj_bias,
    cw_v2_encoder_norm_weight,
    cw_v2_encoder_norm_bias,
    cw_v2_time_norm_weight,
    cw_v2_time_norm_bias,
    cw_v2_time_lstm_weight_ih,
    cw_v2_time_lstm_weight_hh,
    cw_v2_time_lstm_bias_ih,
    cw_v2_time_lstm_bias_hh,
    cw_v2_time_proj_weight,
    cw_v2_time_proj_bias,
    cw_v2_band_norm_weight,
    cw_v2_band_norm_bias,
    cw_v2_band_lstm_weight_ih,
    cw_v2_band_lstm_weight_hh,
    cw_v2_band_lstm_bias_ih,
    cw_v2_band_lstm_bias_hh,
    cw_v2_band_lstm_weight_ih_reverse,
    cw_v2_band_lstm_weight_hh_reverse,
    cw_v2_band_lstm_bias_ih_reverse,
    cw_v2_band_lstm_bias_hh_reverse,
    cw_v2_band_proj_weight,
    cw_v2_band_proj_bias,
    cw_v2_decoder_norm_weight,
    cw_v2_decoder_norm_bias,
    cw_v2_decoder_proj_weight,
    cw_v2_decoder_proj_bias,
};
#endif

#if DENOISE_WEB_TARGET_VOICE
BsrnnState g_voice_state;
#endif
#if DENOISE_WEB_TARGET_CW
BsrnnState g_cw_state;
#endif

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

void layer_norm(const float *input, const float *weight, const float *bias, float *output, int count, float eps)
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
    const float inv_std = 1.0f / std::sqrt((variance / static_cast<float>(count)) + eps);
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
    float gates[4 * kMaxHidden];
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

void make_tables(BsrnnState &state)
{
    for (int n = 0; n < kBsrnnNfft; ++n) {
        state.window[n] = 0.5f - (0.5f * std::cos((2.0f * kPi * static_cast<float>(n)) / static_cast<float>(kBsrnnNfft)));
    }
    for (int bin = 0; bin < kBsrnnBins; ++bin) {
        for (int n = 0; n < kBsrnnNfft; ++n) {
            const float angle = (2.0f * kPi * static_cast<float>(bin * n)) / static_cast<float>(kBsrnnNfft);
            state.cos_table[bin][n] = std::cos(angle);
            state.sin_table[bin][n] = std::sin(angle);
        }
    }
}

void analyze_frame(BsrnnState &state)
{
    for (int bin = 0; bin < kBsrnnBins; ++bin) {
        float re = 0.0f;
        float im = 0.0f;
        for (int n = 0; n < kBsrnnNfft; ++n) {
            const float value = state.input_frame[n] * state.window[n];
            re += value * state.cos_table[bin][n];
            im -= value * state.sin_table[bin][n];
        }
        state.spec_re[bin] = re;
        state.spec_im[bin] = im;
    }
}

void synthesize_frame(BsrnnState &state, float *frame_out)
{
    for (int n = 0; n < kBsrnnNfft; ++n) {
        float value = state.enhanced_re[0];
        for (int bin = 1; bin < kBsrnnBins - 1; ++bin) {
            value += 2.0f * (
                (state.enhanced_re[bin] * state.cos_table[bin][n]) -
                (state.enhanced_im[bin] * state.sin_table[bin][n])
            );
        }
        value += (state.enhanced_re[kBsrnnBins - 1] * state.cos_table[kBsrnnBins - 1][n]) -
            (state.enhanced_im[kBsrnnBins - 1] * state.sin_table[kBsrnnBins - 1][n]);
        frame_out[n] = (value / static_cast<float>(kBsrnnNfft)) * state.window[n];
    }
}

void shift_left(float *values, int count, int amount)
{
    std::memmove(values, values + amount, static_cast<std::size_t>(count - amount) * sizeof(float));
    std::memset(values + (count - amount), 0, static_cast<std::size_t>(amount) * sizeof(float));
}

void encode_bands(BsrnnState &state, const BsrnnWeights &weights)
{
    int bin_offset = 0;
    for (int band = 0; band < weights.bands; ++band) {
        const int width = weights.band_widths[band];
        float features[2 * kMaxBandWidth];
        for (int i = 0; i < width; ++i) {
            features[i] = state.spec_re[bin_offset + i];
            features[width + i] = state.spec_im[bin_offset + i];
        }

        float projected[kMaxHidden];
        linear(weights.encoder_proj_weight[band], weights.encoder_proj_bias[band], features, projected, weights.hidden, 2 * width);
        layer_norm(
            projected,
            weights.encoder_norm_weight[band],
            weights.encoder_norm_bias[band],
            state.encoded[band],
            weights.hidden,
            weights.layer_norm_eps
        );
        bin_offset += width;
    }
}

void run_time_path(BsrnnState &state, const BsrnnWeights &weights, int block)
{
    for (int band = 0; band < weights.bands; ++band) {
        float normalized[kMaxHidden];
        float lstm_out[kMaxHidden];
        float projected[kMaxHidden];
        layer_norm(
            state.encoded[band],
            weights.time_norm_weight[block],
            weights.time_norm_bias[block],
            normalized,
            weights.hidden,
            weights.layer_norm_eps
        );
        lstm_step(
            weights.time_lstm_weight_ih[block],
            weights.time_lstm_weight_hh[block],
            weights.time_lstm_bias_ih[block],
            weights.time_lstm_bias_hh[block],
            normalized,
            state.time_h[block][band],
            state.time_c[block][band],
            lstm_out,
            weights.hidden,
            weights.hidden
        );
        linear(weights.time_proj_weight[block], weights.time_proj_bias[block], lstm_out, projected, weights.hidden, weights.hidden);
        for (int i = 0; i < weights.hidden; ++i) {
            state.encoded[band][i] += projected[i];
        }
    }
}

void run_band_path(BsrnnState &state, const BsrnnWeights &weights, int block)
{
    const int band_hidden = weights.hidden / 2;
    float normalized[kMaxBands][kMaxHidden];
    float forward[kMaxBands][kMaxBandHidden];
    float reverse[kMaxBands][kMaxBandHidden];
    float hidden[kMaxBandHidden]{};
    float cell[kMaxBandHidden]{};

    for (int band = 0; band < weights.bands; ++band) {
        layer_norm(
            state.encoded[band],
            weights.band_norm_weight[block],
            weights.band_norm_bias[block],
            normalized[band],
            weights.hidden,
            weights.layer_norm_eps
        );
    }

    for (int band = 0; band < weights.bands; ++band) {
        lstm_step(
            weights.band_lstm_weight_ih[block],
            weights.band_lstm_weight_hh[block],
            weights.band_lstm_bias_ih[block],
            weights.band_lstm_bias_hh[block],
            normalized[band],
            hidden,
            cell,
            forward[band],
            weights.hidden,
            band_hidden
        );
    }

    std::memset(hidden, 0, sizeof(hidden));
    std::memset(cell, 0, sizeof(cell));
    for (int band = weights.bands - 1; band >= 0; --band) {
        lstm_step(
            weights.band_lstm_weight_ih_reverse[block],
            weights.band_lstm_weight_hh_reverse[block],
            weights.band_lstm_bias_ih_reverse[block],
            weights.band_lstm_bias_hh_reverse[block],
            normalized[band],
            hidden,
            cell,
            reverse[band],
            weights.hidden,
            band_hidden
        );
    }

    for (int band = 0; band < weights.bands; ++band) {
        float bi_out[kMaxHidden];
        float projected[kMaxHidden];
        for (int i = 0; i < band_hidden; ++i) {
            bi_out[i] = forward[band][i];
            bi_out[band_hidden + i] = reverse[band][i];
        }
        linear(weights.band_proj_weight[block], weights.band_proj_bias[block], bi_out, projected, weights.hidden, weights.hidden);
        for (int i = 0; i < weights.hidden; ++i) {
            state.encoded[band][i] += projected[i];
        }
    }
}

float mask_gain(const BsrnnWeights &weights, float magnitude)
{
    if (weights.mask_mode == MaskMode::Tanh) {
        return std::tanh(magnitude);
    }
    return std::min(magnitude, weights.max_mask_magnitude);
}

void decode_mask_and_apply(BsrnnState &state, const BsrnnWeights &weights, int enabled)
{
    if (!enabled) {
        for (int bin = 0; bin < kBsrnnBins; ++bin) {
            state.enhanced_re[bin] = state.spec_re[bin];
            state.enhanced_im[bin] = state.spec_im[bin];
            state.gains[bin] = 1.0f;
        }
        return;
    }

    int bin_offset = 0;
    for (int band = 0; band < weights.bands; ++band) {
        const int width = weights.band_widths[band];
        const int proj_outputs = 4 * width;
        float normalized[kMaxHidden];
        float projected[4 * kMaxBandWidth];
        float raw[2 * kMaxBandWidth];

        layer_norm(
            state.encoded[band],
            weights.decoder_norm_weight[band],
            weights.decoder_norm_bias[band],
            normalized,
            weights.hidden,
            weights.layer_norm_eps
        );
        linear(weights.decoder_proj_weight[band], weights.decoder_proj_bias[band], normalized, projected, proj_outputs, weights.hidden);
        for (int i = 0; i < 2 * width; ++i) {
            raw[i] = projected[i] * sigmoid(projected[(2 * width) + i]);
        }

        for (int i = 0; i < width; ++i) {
            const int bin = bin_offset + i;
            const float raw_re = raw[i] + 1.0f;
            const float raw_im = raw[width + i];
            const float magnitude = std::max(std::sqrt((raw_re * raw_re) + (raw_im * raw_im)), 1.0e-8f);
            const float gain = mask_gain(weights, magnitude);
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

void process_model_frame(BsrnnState &state, const BsrnnWeights &weights, int enabled)
{
    if (enabled) {
        encode_bands(state, weights);
        for (int block = 0; block < weights.blocks; ++block) {
            run_time_path(state, weights, block);
            run_band_path(state, weights, block);
        }
    }
    decode_mask_and_apply(state, weights, enabled);
}

int bsrnn_init(BsrnnState &state)
{
    if (!state.initialized) {
        std::memset(&state, 0, sizeof(state));
        make_tables(state);
        state.initialized = true;
    }
    return 0;
}

void bsrnn_reset(BsrnnState &state)
{
    if (!state.initialized) {
        std::memset(&state, 0, sizeof(state));
        return;
    }
    std::memset(state.input_frame, 0, sizeof(state.input_frame));
    std::memset(state.spec_re, 0, sizeof(state.spec_re));
    std::memset(state.spec_im, 0, sizeof(state.spec_im));
    std::memset(state.enhanced_re, 0, sizeof(state.enhanced_re));
    std::memset(state.enhanced_im, 0, sizeof(state.enhanced_im));
    std::memset(state.ola, 0, sizeof(state.ola));
    std::memset(state.ola_norm, 0, sizeof(state.ola_norm));
    std::memset(state.encoded, 0, sizeof(state.encoded));
    std::memset(state.time_h, 0, sizeof(state.time_h));
    std::memset(state.time_c, 0, sizeof(state.time_c));
    std::memset(state.gains, 0, sizeof(state.gains));
}

int bsrnn_process_hop(BsrnnState &state, const BsrnnWeights &weights, int enabled, const float *input_hop, float *output_hop, float *gains)
{
    if (input_hop == nullptr || output_hop == nullptr || gains == nullptr) {
        return -1;
    }
    const int status = bsrnn_init(state);
    if (status != 0) {
        return status;
    }

    shift_left(state.input_frame, kBsrnnNfft, kBsrnnHop);
    std::memcpy(state.input_frame + kContext, input_hop, kBsrnnHop * sizeof(float));

    analyze_frame(state);
    process_model_frame(state, weights, enabled != 0);

    float frame_out[kBsrnnNfft];
    synthesize_frame(state, frame_out);
    for (int i = 0; i < kBsrnnNfft; ++i) {
        state.ola[i] += frame_out[i];
        state.ola_norm[i] += state.window[i] * state.window[i];
    }

    for (int i = 0; i < kBsrnnHop; ++i) {
        output_hop[i] = (state.ola_norm[i] > kOlaEps) ? (state.ola[i] / state.ola_norm[i]) : 0.0f;
    }
    std::memcpy(gains, state.gains, kBsrnnBins * sizeof(float));

    shift_left(state.ola, kBsrnnNfft, kBsrnnHop);
    shift_left(state.ola_norm, kBsrnnNfft, kBsrnnHop);
    return 1;
}

} // namespace

#if DENOISE_WEB_TARGET_VOICE
extern "C" int voice_v2_init(void)
{
    return bsrnn_init(g_voice_state);
}

extern "C" void voice_v2_reset(void)
{
    bsrnn_reset(g_voice_state);
}

extern "C" int voice_v2_process_hop(int enabled, const float *input_hop, float *output_hop, float *gains)
{
    return bsrnn_process_hop(g_voice_state, kVoiceWeights, enabled, input_hop, output_hop, gains);
}
#endif

#if DENOISE_WEB_TARGET_CW
extern "C" int cw_v2_init(void)
{
    return bsrnn_init(g_cw_state);
}

extern "C" void cw_v2_reset(void)
{
    bsrnn_reset(g_cw_state);
}

extern "C" int cw_v2_process_hop(int enabled, const float *input_hop, float *output_hop, float *gains)
{
    return bsrnn_process_hop(g_cw_state, kCwWeights, enabled, input_hop, output_hop, gains);
}
#endif
