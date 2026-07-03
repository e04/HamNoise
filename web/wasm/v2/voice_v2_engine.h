#ifndef VOICE_V2_ENGINE_H
#define VOICE_V2_ENGINE_H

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

#ifdef __cplusplus
extern "C" {
#endif

#if DENOISE_WEB_TARGET_VOICE
int voice_v2_init(void);
void voice_v2_reset(void);
int voice_v2_process_hop(int enabled, const float *input_hop, float *output_hop, float *gains);
#endif

#if DENOISE_WEB_TARGET_CW
int cw_v2_init(void);
void cw_v2_reset(void);
int cw_v2_process_hop(int enabled, const float *input_hop, float *output_hop, float *gains);
#endif

#ifdef __cplusplus
}
#endif

#endif
