#ifndef VOICE_V2_ENGINE_H
#define VOICE_V2_ENGINE_H

#ifdef __cplusplus
extern "C" {
#endif

int voice_v2_init(void);
void voice_v2_reset(void);
int voice_v2_process_hop(int enabled, const float *input_hop, float *output_hop, float *gains);
int cw_v2_init(void);
void cw_v2_reset(void);
int cw_v2_process_hop(int enabled, const float *input_hop, float *output_hop, float *gains);

#ifdef __cplusplus
}
#endif

#endif
