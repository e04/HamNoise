#include <stddef.h>
#include <string.h>

#include "mptf_engine.h"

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

enum {
    DENOISE_WEB_MODEL_CW = 0,
    DENOISE_WEB_MODEL_VOICE = 1,
    DENOISE_WEB_SAMPLE_RATE = 9600,
    DENOISE_WEB_HOP_LENGTH = 96,
    DENOISE_WEB_INPUT_BINS = 193,
};

static float g_input_hop[DENOISE_WEB_HOP_LENGTH];
static float g_output_hop[DENOISE_WEB_HOP_LENGTH];
static float g_last_gains[DENOISE_WEB_INPUT_BINS];
static int g_initialized;
#if DENOISE_WEB_TARGET_CW
static int g_model_id = DENOISE_WEB_MODEL_CW;
#else
static int g_model_id = DENOISE_WEB_MODEL_VOICE;
#endif

static int denoise_web_model_supported(int model_id)
{
    switch (model_id) {
#if DENOISE_WEB_TARGET_CW
    case DENOISE_WEB_MODEL_CW:
        return 1;
#endif
#if DENOISE_WEB_TARGET_VOICE
    case DENOISE_WEB_MODEL_VOICE:
        return 1;
#endif
    default:
        return 0;
    }
}

int denoise_web_init(void)
{
    memset(g_input_hop, 0, sizeof(g_input_hop));
    memset(g_output_hop, 0, sizeof(g_output_hop));
    memset(g_last_gains, 0, sizeof(g_last_gains));
#if DENOISE_WEB_TARGET_CW
    const int cw_status = cw_mptf_init();
    if (cw_status != 0) {
        g_initialized = 0;
        return cw_status;
    }
#endif
#if DENOISE_WEB_TARGET_VOICE
    const int voice_status = voice_mptf_init();
    if (voice_status != 0) {
        g_initialized = 0;
        return voice_status;
    }
#endif
    g_initialized = 1;
    return 0;
}

void denoise_web_reset(void)
{
    if (!g_initialized) {
        (void)denoise_web_init();
        return;
    }
    memset(g_input_hop, 0, sizeof(g_input_hop));
    memset(g_output_hop, 0, sizeof(g_output_hop));
    memset(g_last_gains, 0, sizeof(g_last_gains));
#if DENOISE_WEB_TARGET_CW
    cw_mptf_reset();
#endif
#if DENOISE_WEB_TARGET_VOICE
    voice_mptf_reset();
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

const float *denoise_web_in_spec_ptr(void)
{
#if DENOISE_WEB_TARGET_CW
    if (g_model_id == DENOISE_WEB_MODEL_CW) {
        return cw_mptf_in_spec_ptr();
    }
#endif
#if DENOISE_WEB_TARGET_VOICE
    if (g_model_id == DENOISE_WEB_MODEL_VOICE) {
        return voice_mptf_in_spec_ptr();
    }
#endif
    return g_last_gains;
}

const float *denoise_web_out_spec_ptr(void)
{
#if DENOISE_WEB_TARGET_CW
    if (g_model_id == DENOISE_WEB_MODEL_CW) {
        return cw_mptf_out_spec_ptr();
    }
#endif
#if DENOISE_WEB_TARGET_VOICE
    if (g_model_id == DENOISE_WEB_MODEL_VOICE) {
        return voice_mptf_out_spec_ptr();
    }
#endif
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
#if DENOISE_WEB_TARGET_CW
        cw_mptf_reset();
#endif
#if DENOISE_WEB_TARGET_VOICE
        voice_mptf_reset();
#endif
    }
    return 0;
}

int denoise_web_process_hop(int enabled)
{
    if (!g_initialized) {
        const int status = denoise_web_init();
        if (status != 0) {
            return status;
        }
    }

#if DENOISE_WEB_TARGET_CW
    if (g_model_id == DENOISE_WEB_MODEL_CW) {
        return cw_mptf_process_hop(enabled, g_input_hop, g_output_hop, g_last_gains);
    }
#endif
#if DENOISE_WEB_TARGET_VOICE
    if (g_model_id == DENOISE_WEB_MODEL_VOICE) {
        return voice_mptf_process_hop(enabled, g_input_hop, g_output_hop, g_last_gains);
    }
#endif
    return -1;
}

int denoise_web_sample_rate(void)
{
    return DENOISE_WEB_SAMPLE_RATE;
}

int denoise_web_hop_length(void)
{
    return DENOISE_WEB_HOP_LENGTH;
}

int denoise_web_input_bins(void)
{
    return DENOISE_WEB_INPUT_BINS;
}

int denoise_web_algorithmic_latency_hops(void)
{
#if DENOISE_WEB_TARGET_CW
    if (g_model_id == DENOISE_WEB_MODEL_CW) {
        return cw_mptf_latency_hops();
    }
#endif
#if DENOISE_WEB_TARGET_VOICE
    if (g_model_id == DENOISE_WEB_MODEL_VOICE) {
        return voice_mptf_latency_hops();
    }
#endif
    return 0;
}
