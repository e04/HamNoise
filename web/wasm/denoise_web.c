#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "denoise_audio.h"

#if !defined(DENOISE_WEB_TARGET_CW) && !defined(DENOISE_WEB_TARGET_VOICE)
#define DENOISE_WEB_TARGET_CW 1
#define DENOISE_WEB_TARGET_VOICE 1
#endif

#ifndef DENOISE_WEB_TARGET_CW
#define DENOISE_WEB_TARGET_CW 0
#endif

#ifndef DENOISE_WEB_TARGET_VOICE
#define DENOISE_WEB_TARGET_VOICE 0
#endif

#if !DENOISE_WEB_TARGET_CW && !DENOISE_WEB_TARGET_VOICE
#error "At least one denoise web target must be enabled"
#endif

#if DENOISE_WEB_TARGET_CW
#include "cw_model_weights.h"
#endif
#if DENOISE_WEB_TARGET_VOICE
#include "voice_model_weights.h"
#endif
#include "v2/voice_v2_engine.h"

enum {
    DENOISE_WEB_MODEL_CW = 0,
    DENOISE_WEB_MODEL_VOICE_REDUCTION = 1,
    DENOISE_WEB_MODEL_VOICE_V2 = 2,
    DENOISE_WEB_MODEL_CW_V2 = 3,
    DENOISE_WEB_MAX_HOP_LENGTH = DENOISE_HOP_LENGTH,
    DENOISE_WEB_MAX_INPUT_BINS = 193,
    DENOISE_WEB_VOICE_V2_HOP_LENGTH = 96,
    DENOISE_WEB_VOICE_V2_INPUT_BINS = 193,
    DENOISE_WEB_CLASSIC_LATENCY_HOPS = ((DENOISE_FFT_LENGTH + DENOISE_HOP_LENGTH - 1) / DENOISE_HOP_LENGTH) - 1,
    DENOISE_WEB_VOICE_V2_LATENCY_HOPS = 3,
};

static denoise_stream_t g_stream;
static float g_input_hop[DENOISE_WEB_MAX_HOP_LENGTH];
static float g_output_hop[DENOISE_WEB_MAX_HOP_LENGTH];
static float g_last_gains[DENOISE_WEB_MAX_INPUT_BINS];
static int g_initialized;
#if DENOISE_WEB_TARGET_CW
static int g_model_id = DENOISE_WEB_MODEL_CW;
#else
static int g_model_id = DENOISE_WEB_MODEL_VOICE_V2;
#endif

static int denoise_web_model_supported(int model_id)
{
    switch (model_id) {
#if DENOISE_WEB_TARGET_CW
    case DENOISE_WEB_MODEL_CW:
    case DENOISE_WEB_MODEL_CW_V2:
        return 1;
#endif
#if DENOISE_WEB_TARGET_VOICE
    case DENOISE_WEB_MODEL_VOICE_REDUCTION:
    case DENOISE_WEB_MODEL_VOICE_V2:
        return 1;
#endif
    default:
        return 0;
    }
}

static const denoise_model_t *denoise_web_current_model(void)
{
#if DENOISE_WEB_TARGET_VOICE
    if (g_model_id == DENOISE_WEB_MODEL_VOICE_REDUCTION) {
        return &k_voice_reduction_model;
    }
#endif
#if DENOISE_WEB_TARGET_CW
    if (g_model_id == DENOISE_WEB_MODEL_CW) {
        return &k_denoise_model;
    }
#endif
    return NULL;
}

int denoise_web_init(void)
{
    const int status = denoise_stream_init(&g_stream);
    if (status != 0) {
        g_initialized = 0;
        return status;
    }
    g_initialized = 1;
    memset(g_input_hop, 0, sizeof(g_input_hop));
    memset(g_output_hop, 0, sizeof(g_output_hop));
    memset(g_last_gains, 0, sizeof(g_last_gains));
#if DENOISE_WEB_TARGET_CW
    const int cw_status = denoise_model_validate(&k_denoise_model);
    if (cw_status != 0) {
        return cw_status;
    }
#endif
#if DENOISE_WEB_TARGET_VOICE
    const int voice_status = denoise_model_validate(&k_voice_reduction_model);
    if (voice_status != 0) {
        return voice_status;
    }
    const int voice_v2_status = voice_v2_init();
    if (voice_v2_status != 0) {
        return voice_v2_status;
    }
#endif
#if DENOISE_WEB_TARGET_CW
    return cw_v2_init();
#else
    return 0;
#endif
}

void denoise_web_reset(void)
{
    if (!g_initialized) {
        (void)denoise_web_init();
        return;
    }
    denoise_stream_reset(&g_stream);
    memset(g_input_hop, 0, sizeof(g_input_hop));
    memset(g_output_hop, 0, sizeof(g_output_hop));
    memset(g_last_gains, 0, sizeof(g_last_gains));
#if DENOISE_WEB_TARGET_VOICE
    voice_v2_reset();
#endif
#if DENOISE_WEB_TARGET_CW
    cw_v2_reset();
#endif
}

float *denoise_web_input_ptr(void)
{
    return g_input_hop;
}

float *denoise_web_output_ptr(void)
{
    return g_output_hop;
}

float *denoise_web_gains_ptr(void)
{
    return g_last_gains;
}

int denoise_web_set_model(int model_id)
{
    if (!denoise_web_model_supported(model_id)) {
        return -1;
    }
    if (g_model_id == model_id) {
        return 0;
    }
    g_model_id = model_id;
    if (g_initialized) {
        denoise_gru_reset(&g_stream.gru);
#if DENOISE_WEB_TARGET_VOICE
        voice_v2_reset();
#endif
#if DENOISE_WEB_TARGET_CW
        cw_v2_reset();
#endif
    }
#if DENOISE_WEB_TARGET_VOICE
    if (g_model_id == DENOISE_WEB_MODEL_VOICE_V2) {
        return voice_v2_init();
    }
#endif
#if DENOISE_WEB_TARGET_CW
    if (g_model_id == DENOISE_WEB_MODEL_CW_V2) {
        return cw_v2_init();
    }
#endif
    const denoise_model_t *model = denoise_web_current_model();
    return model ? denoise_model_validate(model) : -1;
}

int denoise_web_process_hop(int enabled)
{
    if (!g_initialized) {
        const int status = denoise_web_init();
        if (status != 0) {
            return status;
        }
    }

#if DENOISE_WEB_TARGET_VOICE
    if (g_model_id == DENOISE_WEB_MODEL_VOICE_V2) {
        return voice_v2_process_hop(enabled, g_input_hop, g_output_hop, g_last_gains);
    }
#endif
#if DENOISE_WEB_TARGET_CW
    if (g_model_id == DENOISE_WEB_MODEL_CW_V2) {
        return cw_v2_process_hop(enabled, g_input_hop, g_output_hop, g_last_gains);
    }
#endif

    const denoise_model_t *model = denoise_web_current_model();
    if (!model) {
        return -1;
    }

    if (!enabled) {
        bool produced = false;
        const int status = denoise_stream_process_hop_bandpass(&g_stream, g_input_hop, g_output_hop, &produced);
        if (status != 0) {
            return status;
        }
        memcpy(g_last_gains, g_stream.gains, DENOISE_INPUT_BINS * sizeof(float));
        return produced ? 1 : 0;
    }

    bool produced = false;
    const int status = denoise_stream_process_hop(
        &g_stream,
        model,
        g_input_hop,
        g_output_hop,
        &produced
    );
    if (status != 0) {
        return status;
    }
    memcpy(g_last_gains, g_stream.gains, DENOISE_INPUT_BINS * sizeof(float));
    return produced ? 1 : 0;
}

int denoise_web_sample_rate(void)
{
    return DENOISE_SAMPLE_RATE;
}

int denoise_web_hop_length(void)
{
    if (g_model_id == DENOISE_WEB_MODEL_VOICE_V2 || g_model_id == DENOISE_WEB_MODEL_CW_V2) {
        return DENOISE_WEB_VOICE_V2_HOP_LENGTH;
    }
    return DENOISE_HOP_LENGTH;
}

int denoise_web_input_bins(void)
{
    if (g_model_id == DENOISE_WEB_MODEL_VOICE_V2 || g_model_id == DENOISE_WEB_MODEL_CW_V2) {
        return DENOISE_WEB_VOICE_V2_INPUT_BINS;
    }
    return DENOISE_INPUT_BINS;
}

int denoise_web_algorithmic_latency_hops(void)
{
    if (g_model_id == DENOISE_WEB_MODEL_VOICE_V2 || g_model_id == DENOISE_WEB_MODEL_CW_V2) {
        return DENOISE_WEB_VOICE_V2_LATENCY_HOPS;
    }
    return DENOISE_WEB_CLASSIC_LATENCY_HOPS;
}
