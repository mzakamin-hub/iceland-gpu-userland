// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared live EQ & anti-buzz silence gate configuration between PadAudio.app and ShengAudio.driver.
#ifndef PAD_AUDIO_CONFIG_H
#define PAD_AUDIO_CONFIG_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PAD_AUDIO_CFG_PATH    "/Users/Shared/PadAudioEQ.cfg"
#define PAD_AUDIO_PROP_EQ     ((uint32_t)'PAEQ')
#define PAD_AUDIO_BANDS       7

static const double kPadAudioBandFreqs[PAD_AUDIO_BANDS] = {
    60.0, 120.0, 250.0, 1000.0, 3000.0, 6000.0, 12000.0
};
static const double kPadAudioBandQs[PAD_AUDIO_BANDS] = {
    0.7071, 0.95, 1.00, 1.00, 1.10, 1.10, 0.7071
};

typedef struct {
    int   enabled;                      // 1 = EQ/DSP on, 0 = flat bypass
    float preampDb;                     // -12.0 .. +9.0 dB
    float bandDb[PAD_AUDIO_BANDS];      // -12.0 .. +12.0 dB (60, 120, 250, 1k, 3k, 6k, 12k Hz)
    float hpfHz;                        // 0 (off) or 25..150 Hz
    float stereoWidth;                  // 0.5 .. 1.8 (1.0 = normal)
    int   limiterOn;                    // 1 = soft limiter active
    int   standbyOn;                    // 1 = auto silence gate + amp standby when idle
    int   standbyMs;                    // ms of silence before powering down amps (default 1500)
    int   presetIndex;                  // UI preset tracker (0..5, -1 = custom)
} PadAudioConfig;

static inline float padAudioClampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline void padAudioDefaultConfig(PadAudioConfig *c) {
    c->enabled = 1;
    c->preampDb = -0.5f;
    c->bandDb[0] =  3.5f;  // 60 Hz low shelf
    c->bandDb[1] =  2.5f;  // 120 Hz bass punch
    c->bandDb[2] =  0.5f;  // 250 Hz warmth
    c->bandDb[3] =  0.5f;  // 1 kHz vocals
    c->bandDb[4] = -0.5f;  // 3 kHz clarity
    c->bandDb[5] =  1.0f;  // 6 kHz detail
    c->bandDb[6] =  1.5f;  // 12 kHz air high shelf
    c->hpfHz = 35.0f;
    c->stereoWidth = 1.15f;
    c->limiterOn = 1;
    c->standbyOn = 1;
    c->standbyMs = 1500;
    c->presetIndex = 0;
}

static inline void padAudioSanitize(PadAudioConfig *c) {
    c->enabled = c->enabled ? 1 : 0;
    c->preampDb = padAudioClampf(c->preampDb, -12.0f, 9.0f);
    for (int i = 0; i < PAD_AUDIO_BANDS; ++i) {
        c->bandDb[i] = padAudioClampf(c->bandDb[i], -12.0f, 12.0f);
    }
    if (c->hpfHz < 20.0f) c->hpfHz = 0.0f;
    else c->hpfHz = padAudioClampf(c->hpfHz, 20.0f, 160.0f);
    c->stereoWidth = padAudioClampf(c->stereoWidth, 0.5f, 1.8f);
    c->limiterOn = c->limiterOn ? 1 : 0;
    c->standbyOn = c->standbyOn ? 1 : 0;
    if (c->standbyMs < 300) c->standbyMs = 300;
    if (c->standbyMs > 30000) c->standbyMs = 30000;
}

static inline int padAudioFormatConfig(const PadAudioConfig *c, char *buf, size_t cap) {
    return snprintf(buf, cap,
        "v1,%d,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.1f,%.2f,%d,%d,%d,%d",
        c->enabled, c->preampDb,
        c->bandDb[0], c->bandDb[1], c->bandDb[2], c->bandDb[3],
        c->bandDb[4], c->bandDb[5], c->bandDb[6],
        c->hpfHz, c->stereoWidth, c->limiterOn, c->standbyOn, c->standbyMs, c->presetIndex);
}

static inline int padAudioParseConfig(const char *str, PadAudioConfig *out) {
    if (!str || !out) return -1;
    PadAudioConfig tmp;
    padAudioDefaultConfig(&tmp);
    int n = sscanf(str,
        "v1,%d,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%d,%d,%d,%d",
        &tmp.enabled, &tmp.preampDb,
        &tmp.bandDb[0], &tmp.bandDb[1], &tmp.bandDb[2], &tmp.bandDb[3],
        &tmp.bandDb[4], &tmp.bandDb[5], &tmp.bandDb[6],
        &tmp.hpfHz, &tmp.stereoWidth, &tmp.limiterOn, &tmp.standbyOn, &tmp.standbyMs, &tmp.presetIndex);
    if (n < 14) return -1;
    padAudioSanitize(&tmp);
    *out = tmp;
    return 0;
}

#endif
