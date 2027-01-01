#include "../padaudio_dsp.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
int main(void) {
    padaudio_dsp_init(48000.0);
    PadAudioParams p;
    padaudio_preset_params(1, &p);
    p.limiter_on = 0;
    padaudio_dsp_set_params(p);
    float buf[512 * 2], out[512 * 2];
    for (int i = 0; i < 512; ++i) {
        float s = 0.25f * sinf(2.0f * 3.14159265f * 1000.0f * (float)i / 48000.0f);
        buf[2 * i] = s; buf[2 * i + 1] = -s;
    }
    padaudio_ring_reset();
    padaudio_ring_push_interleaved(buf, 512);
    padaudio_ring_pop_and_process_interleaved(out, 512);
    for (int i = 0; i < 512; ++i) {
        assert(fabsf(out[2 * i] - buf[2 * i]) < 1e-4f);
        assert(fabsf(out[2 * i + 1] - buf[2 * i + 1]) < 1e-4f);
    }
    padaudio_preset_params(2, &p);
    padaudio_dsp_set_params(p);
    for (int i = 0; i < 512; ++i) {
        float s = 0.95f * sinf(2.0f * 3.14159265f * 60.0f * (float)i / 48000.0f);
        buf[2 * i] = s; buf[2 * i + 1] = s;
    }
    padaudio_dsp_process_interleaved(buf, 512);
    for (int i = 0; i < 1024; ++i) assert(isfinite(buf[i]) && fabsf(buf[i]) <= 1.0f);
    PadAudioMeters m; padaudio_dsp_get_meters(&m); assert(m.frames_processed >= 1024);
    const char *tmp = "/tmp/padaudio_test.cfg";
    p.band_db[0] = 5.5f; p.stereo_width = 1.35f;
    assert(padaudio_save_cfg(tmp, &p));
    PadAudioParams q; assert(padaudio_load_cfg(tmp, &q));
    assert(fabsf(q.band_db[0] - 5.5f) < 0.02f && fabsf(q.stereo_width - 1.35f) < 0.02f);
    remove(tmp);
    printf("padaudio_dsp_test: PASS\n");
    return 0;
}
