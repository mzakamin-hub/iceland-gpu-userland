// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define PADAUDIO_BANDS 7
#define PADAUDIO_CFG_PATH "/Users/Shared/PadAudioEQ.cfg"
typedef struct {
    int   enabled;
    float preamp_db;
    float band_db[PADAUDIO_BANDS];
    float hpf_hz;
    float stereo_width;
    int   limiter_on;
    int   standby_on;
    int   standby_ms;
    int   preset_index;
} PadAudioParams;
typedef struct {
    float input_rms_db, output_rms_db, gain_reduction_db;
    uint64_t frames_processed, tap_callbacks, out_callbacks, underruns, overruns;
} PadAudioMeters;
void padaudio_default_params(PadAudioParams *p);
void padaudio_preset_params(int preset_index, PadAudioParams *p);
const char *padaudio_preset_name(int preset_index);
int padaudio_preset_count(void);
void padaudio_dsp_init(double sample_rate);
void padaudio_dsp_reset(void);
void padaudio_dsp_set_params(PadAudioParams p);
PadAudioParams padaudio_dsp_get_params(void);
void padaudio_dsp_process_interleaved(float *lr, uint32_t frames);
void padaudio_dsp_get_meters(PadAudioMeters *out);
void padaudio_ring_reset(void);
void padaudio_ring_push_interleaved(const float *in_lr, uint32_t frames);
void padaudio_ring_push_planar(const float *in_l, const float *in_r, uint32_t frames);
void padaudio_ring_pop_and_process_interleaved(float *out_lr, uint32_t frames);
void padaudio_ring_pop_and_process_planar(float *out_l, float *out_r, uint32_t frames);
bool padaudio_load_cfg(const char *path, PadAudioParams *out);
bool padaudio_save_cfg(const char *path, const PadAudioParams *in);
#ifdef __cplusplus
}
#endif
