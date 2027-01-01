// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "padaudio_dsp.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
static const double kBandFreqs[PADAUDIO_BANDS] = { 60, 120, 250, 1000, 3000, 6000, 12000 };
static const double kBandQs[PADAUDIO_BANDS] = { 0.7071, 0.95, 1.00, 1.00, 1.10, 1.10, 0.7071 };
typedef struct { double b0, b1, b2, a1, a2; } Biquad;
typedef struct { double z1, z2; } BqState;
#define RING_FRAMES 8192u
#define RING_MASK   (RING_FRAMES - 1u)
static double g_fs = 48000.0;
static PadAudioParams g_params;
static _Atomic uint32_t g_seq = 0;
static Biquad g_hpf_c, g_eq_c[PADAUDIO_BANDS];
static float g_preamp_lin = 1.0f, g_width = 1.0f, g_lim_env = 1.0f;
static int g_enabled = 1, g_hpf_on = 0, g_limiter_on = 1;
static BqState g_hpf_st[2], g_eq_st[PADAUDIO_BANDS][2];
static float g_ring_l[RING_FRAMES], g_ring_r[RING_FRAMES];
static _Atomic uint32_t g_wr = 0, g_rd = 0;
static _Atomic uint64_t g_frames = 0, g_tap_cb = 0, g_out_cb = 0, g_underruns = 0, g_overruns = 0;
static _Atomic float g_in_rms_db = -96.0f, g_out_rms_db = -96.0f, g_gr_db = 0.0f;
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float lin_to_db(float x) { return x < 1e-5f ? -96.0f : 20.0f * log10f(x); }
static Biquad make_id(void) { Biquad b = { 1, 0, 0, 0, 0 }; return b; }
static Biquad make_hpf(double fs, double fc) {
    if (fc < 20.0 || fc > fs * 0.4) return make_id();
    double w0 = 2.0 * M_PI * fc / fs, cw = cos(w0), al = sin(w0) / (2.0 * 0.70710678);
    double a0 = 1.0 + al;
    Biquad b = { (1+cw)*0.5/a0, -(1+cw)/a0, (1+cw)*0.5/a0, -2*cw/a0, (1-al)/a0 };
    return b;
}
static Biquad make_shelf(double fs, double fc, double g, bool hi) {
    if (fabs(g) < 0.01) return make_id();
    double A = pow(10.0, g / 40.0), w0 = 2.0 * M_PI * fc / fs, cw = cos(w0), sw = sin(w0);
    double bt = sqrt(A) * sqrt(2.0) * sw * 0.5;
    double b0, b1, b2, a0, a1, a2;
    if (hi) {
        b0 = A*((A+1)+(A-1)*cw+bt); b1 = -2*A*((A-1)+(A+1)*cw); b2 = A*((A+1)+(A-1)*cw-bt);
        a0 = (A+1)-(A-1)*cw+bt;     a1 = 2*((A-1)-(A+1)*cw);     a2 = (A+1)-(A-1)*cw-bt;
    } else {
        b0 = A*((A+1)-(A-1)*cw+bt); b1 = 2*A*((A-1)-(A+1)*cw);   b2 = A*((A+1)-(A-1)*cw-bt);
        a0 = (A+1)+(A-1)*cw+bt;     a1 = -2*((A-1)+(A+1)*cw);    a2 = (A+1)+(A-1)*cw-bt;
    }
    Biquad b = { b0/a0, b1/a0, b2/a0, a1/a0, a2/a0 }; return b;
}
static Biquad make_peak(double fs, double fc, double g, double Q) {
    if (fabs(g) < 0.01) return make_id();
    double A = pow(10.0, g / 40.0), w0 = 2.0 * M_PI * fc / fs, cw = cos(w0), al = sin(w0) / (2.0 * Q);
    double a0 = 1.0 + al / A;
    Biquad b = { (1+al*A)/a0, -2*cw/a0, (1-al*A)/a0, -2*cw/a0, (1-al/A)/a0 }; return b;
}
static inline float bq_step(const Biquad *c, BqState *s, float x) {
    double y = c->b0 * x + s->z1;
    s->z1 = c->b1 * x - c->a1 * y + s->z2;
    s->z2 = c->b2 * x - c->a2 * y;
    return (float)y;
}
static void rebuild_coeffs(const PadAudioParams *p) {
    double fs = g_fs >= 8000.0 ? g_fs : 48000.0;
    atomic_fetch_add_explicit(&g_seq, 1u, memory_order_release);
    g_enabled = p->enabled ? 1 : 0;
    g_preamp_lin = powf(10.0f, clampf(p->preamp_db, -12.0f, 9.0f) / 20.0f);
    g_width = clampf(p->stereo_width, 0.5f, 1.8f);
    g_limiter_on = p->limiter_on ? 1 : 0;
    g_hpf_on = p->hpf_hz >= 25.0f ? 1 : 0;
    g_hpf_c = g_hpf_on ? make_hpf(fs, clampf(p->hpf_hz, 25.0f, 150.0f)) : make_id();
    for (int i = 0; i < PADAUDIO_BANDS; ++i) {
        double g = clampf(p->band_db[i], -12.0f, 12.0f);
        g_eq_c[i] = (i == 0) ? make_shelf(fs, kBandFreqs[i], g, false)
                  : (i == PADAUDIO_BANDS - 1) ? make_shelf(fs, kBandFreqs[i], g, true)
                  : make_peak(fs, kBandFreqs[i], g, kBandQs[i]);
    }
    atomic_fetch_add_explicit(&g_seq, 1u, memory_order_release);
}
void padaudio_default_params(PadAudioParams *p) {
    const float b[7] = { 3.5f, 2.5f, 0.5f, 0.5f, -0.5f, 1.0f, 1.5f };
    p->enabled = 1; p->preamp_db = -0.5f; memcpy(p->band_db, b, sizeof(b));
    p->hpf_hz = 35.0f; p->stereo_width = 1.15f; p->limiter_on = 1;
    p->standby_on = 1; p->standby_ms = 1500; p->preset_index = 0;
}
int padaudio_preset_count(void) { return 6; }
const char *padaudio_preset_name(int idx) {
    static const char *names[6] = { "OnePlus Default", "Flat", "Bass Boost", "Vocal Clear", "Cinema Wide", "Studio Bright" };
    return (idx >= 0 && idx < 6) ? names[idx] : "Custom";
}
void padaudio_preset_params(int idx, PadAudioParams *p) {
    static const float tbl[6][7] = {
        {  3.5f,  2.5f,  0.5f,  0.5f, -0.5f,  1.0f,  1.5f },
        {  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f },
        {  6.0f,  4.5f,  2.0f,  0.0f, -0.5f,  0.5f,  1.0f },
        { -1.5f, -0.5f,  1.0f,  3.0f,  3.5f,  1.5f,  0.5f },
        {  4.5f,  3.0f,  0.5f, -0.5f,  1.0f,  2.0f,  2.5f },
        {  0.5f,  0.0f, -0.5f,  0.5f,  2.0f,  3.5f,  4.5f },
    };
    static const float pre[6] = { -0.5f, 0.0f, -2.0f, -1.0f, -1.5f, -1.5f };
    static const float hpf[6] = { 35.0f, 0.0f, 35.0f, 60.0f, 30.0f, 40.0f };
    static const float wid[6] = { 1.15f, 1.0f, 1.15f, 1.0f, 1.45f, 1.10f };
    padaudio_default_params(p);
    if (idx < 0 || idx >= 6) { p->preset_index = -1; return; }
    p->preset_index = idx; p->preamp_db = pre[idx]; p->hpf_hz = hpf[idx]; p->stereo_width = wid[idx];
    memcpy(p->band_db, tbl[idx], sizeof(tbl[idx]));
}
void padaudio_dsp_init(double sample_rate) {
    g_fs = sample_rate >= 8000.0 ? sample_rate : 48000.0;
    if (g_params.standby_ms <= 0) padaudio_default_params(&g_params);
    padaudio_dsp_reset(); rebuild_coeffs(&g_params);
}
void padaudio_dsp_reset(void) { memset(g_hpf_st, 0, sizeof(g_hpf_st)); memset(g_eq_st, 0, sizeof(g_eq_st)); g_lim_env = 1.0f; }
void padaudio_dsp_set_params(PadAudioParams p) {
    p.preamp_db = clampf(p.preamp_db, -12.0f, 9.0f);
    for (int i = 0; i < PADAUDIO_BANDS; ++i) p.band_db[i] = clampf(p.band_db[i], -12.0f, 12.0f);
    p.hpf_hz = p.hpf_hz < 25.0f ? 0.0f : clampf(p.hpf_hz, 25.0f, 150.0f);
    p.stereo_width = clampf(p.stereo_width, 0.5f, 1.8f);
    p.standby_ms = p.standby_ms < 500 ? 500 : (p.standby_ms > 30000 ? 30000 : p.standby_ms);
    g_params = p; rebuild_coeffs(&g_params);
}
PadAudioParams padaudio_dsp_get_params(void) { return g_params; }
void padaudio_dsp_process_interleaved(float *lr, uint32_t frames) {
    if (!lr || !frames) return;
    Biquad hpf, eq[PADAUDIO_BANDS]; float pre, wid; int en, hon, lon;
    for (;;) {
        uint32_t s1 = atomic_load_explicit(&g_seq, memory_order_acquire);
        if (s1 & 1u) continue;
        hpf = g_hpf_c; memcpy(eq, g_eq_c, sizeof(eq));
        pre = g_preamp_lin; wid = g_width; en = g_enabled; hon = g_hpf_on; lon = g_limiter_on;
        if (s1 == atomic_load_explicit(&g_seq, memory_order_acquire)) break;
    }
    double isq = 0, osq = 0; float grm = 1.0f;
    for (uint32_t i = 0; i < frames; ++i) {
        float l = lr[2*i], r = lr[2*i+1];
        isq += (double)(l*l + r*r);
        if (en) {
            l *= pre; r *= pre;
            if (hon) { l = bq_step(&hpf, &g_hpf_st[0], l); r = bq_step(&hpf, &g_hpf_st[1], r); }
            for (int b = 0; b < PADAUDIO_BANDS; ++b) {
                l = bq_step(&eq[b], &g_eq_st[b][0], l); r = bq_step(&eq[b], &g_eq_st[b][1], r);
            }
            if (fabsf(wid - 1.0f) > 0.001f) {
                float mid = 0.5f*(l+r), side = 0.5f*(l-r)*wid; l = mid+side; r = mid-side;
            }
            if (lon) {
                float pk = fmaxf(fabsf(l), fabsf(r)), tgt = pk > 0.944f ? 0.944f / pk : 1.0f;
                g_lim_env += (tgt < g_lim_env ? 0.15f : 0.002f) * (tgt - g_lim_env);
                l *= g_lim_env; r *= g_lim_env; if (g_lim_env < grm) grm = g_lim_env;
            }
            l = isfinite(l) ? clampf(l, -1.0f, 1.0f) : 0.0f;
            r = isfinite(r) ? clampf(r, -1.0f, 1.0f) : 0.0f;
        }
        osq += (double)(l*l + r*r); lr[2*i] = l; lr[2*i+1] = r;
    }
    double inv = 1.0 / (double)(frames * 2u);
    atomic_store_explicit(&g_in_rms_db, lin_to_db(sqrtf((float)(isq*inv))), memory_order_relaxed);
    atomic_store_explicit(&g_out_rms_db, lin_to_db(sqrtf((float)(osq*inv))), memory_order_relaxed);
    atomic_store_explicit(&g_gr_db, lin_to_db(grm), memory_order_relaxed);
    atomic_fetch_add_explicit(&g_frames, (uint64_t)frames, memory_order_relaxed);
}
void padaudio_dsp_get_meters(PadAudioMeters *o) {
    if (!o) return;
    o->input_rms_db = atomic_load_explicit(&g_in_rms_db, memory_order_relaxed);
    o->output_rms_db = atomic_load_explicit(&g_out_rms_db, memory_order_relaxed);
    o->gain_reduction_db = atomic_load_explicit(&g_gr_db, memory_order_relaxed);
    o->frames_processed = atomic_load_explicit(&g_frames, memory_order_relaxed);
    o->tap_callbacks = atomic_load_explicit(&g_tap_cb, memory_order_relaxed);
    o->out_callbacks = atomic_load_explicit(&g_out_cb, memory_order_relaxed);
    o->underruns = atomic_load_explicit(&g_underruns, memory_order_relaxed);
    o->overruns = atomic_load_explicit(&g_overruns, memory_order_relaxed);
}
void padaudio_ring_reset(void) { atomic_store_explicit(&g_wr, 0u, memory_order_release); atomic_store_explicit(&g_rd, 0u, memory_order_release); }
void padaudio_ring_push_interleaved(const float *in, uint32_t f) {
    atomic_fetch_add_explicit(&g_tap_cb, 1u, memory_order_relaxed);
    if (!in || !f) return;
    uint32_t wr = atomic_load_explicit(&g_wr, memory_order_relaxed), rd = atomic_load_explicit(&g_rd, memory_order_acquire);
    uint32_t used = wr - rd, avail = used < RING_FRAMES ? RING_FRAMES - 1u - used : 0u, n = f < avail ? f : avail;
    if (n < f) atomic_fetch_add_explicit(&g_overruns, 1u, memory_order_relaxed);
    for (uint32_t i = 0; i < n; ++i) { uint32_t k = (wr + i) & RING_MASK; g_ring_l[k] = in[2*i]; g_ring_r[k] = in[2*i+1]; }
    atomic_store_explicit(&g_wr, wr + n, memory_order_release);
}
void padaudio_ring_push_planar(const float *l, const float *r, uint32_t f) {
    atomic_fetch_add_explicit(&g_tap_cb, 1u, memory_order_relaxed);
    if (!l || !r || !f) return;
    uint32_t wr = atomic_load_explicit(&g_wr, memory_order_relaxed), rd = atomic_load_explicit(&g_rd, memory_order_acquire);
    uint32_t used = wr - rd, avail = used < RING_FRAMES ? RING_FRAMES - 1u - used : 0u, n = f < avail ? f : avail;
    if (n < f) atomic_fetch_add_explicit(&g_overruns, 1u, memory_order_relaxed);
    for (uint32_t i = 0; i < n; ++i) { uint32_t k = (wr + i) & RING_MASK; g_ring_l[k] = l[i]; g_ring_r[k] = r[i]; }
    atomic_store_explicit(&g_wr, wr + n, memory_order_release);
}
void padaudio_ring_pop_and_process_interleaved(float *out, uint32_t f) {
    atomic_fetch_add_explicit(&g_out_cb, 1u, memory_order_relaxed);
    if (!out || !f) return;
    uint32_t rd = atomic_load_explicit(&g_rd, memory_order_relaxed), wr = atomic_load_explicit(&g_wr, memory_order_acquire);
    uint32_t av = wr - rd, n = f < av ? f : av;
    if (n < f) atomic_fetch_add_explicit(&g_underruns, 1u, memory_order_relaxed);
    for (uint32_t i = 0; i < n; ++i) { uint32_t k = (rd + i) & RING_MASK; out[2*i] = g_ring_l[k]; out[2*i+1] = g_ring_r[k]; }
    for (uint32_t i = n; i < f; ++i) { out[2*i] = 0.0f; out[2*i+1] = 0.0f; }
    atomic_store_explicit(&g_rd, rd + n, memory_order_release);
    padaudio_dsp_process_interleaved(out, f);
}
void padaudio_ring_pop_and_process_planar(float *ol, float *or_, uint32_t f) {
    atomic_fetch_add_explicit(&g_out_cb, 1u, memory_order_relaxed);
    if (!ol || !or_ || !f) return;
    uint32_t rd = atomic_load_explicit(&g_rd, memory_order_relaxed), wr = atomic_load_explicit(&g_wr, memory_order_acquire);
    uint32_t av = wr - rd, n = f < av ? f : av, done = 0;
    if (n < f) atomic_fetch_add_explicit(&g_underruns, 1u, memory_order_relaxed);
    while (done < f) {
        float tmp[512]; uint32_t ch = (f - done) < 256u ? (f - done) : 256u;
        for (uint32_t i = 0; i < ch; ++i) {
            uint32_t p = done + i;
            if (p < n) { uint32_t k = (rd + p) & RING_MASK; tmp[2*i] = g_ring_l[k]; tmp[2*i+1] = g_ring_r[k]; }
            else { tmp[2*i] = 0.0f; tmp[2*i+1] = 0.0f; }
        }
        padaudio_dsp_process_interleaved(tmp, ch);
        for (uint32_t i = 0; i < ch; ++i) { ol[done+i] = tmp[2*i]; or_[done+i] = tmp[2*i+1]; }
        done += ch;
    }
    atomic_store_explicit(&g_rd, rd + n, memory_order_release);
}
bool padaudio_load_cfg(const char *path, PadAudioParams *out) {
    FILE *fp = (path && out) ? fopen(path, "r") : NULL; if (!fp) return false;
    PadAudioParams c; padaudio_default_params(&c); char line[128], k[48]; float v;
    while (fgets(line, sizeof(line), fp)) {
        if (sscanf(line, " %47[^=]=%f", k, &v) != 2) continue;
        if (!strcmp(k, "enabled")) c.enabled = v != 0;
        else if (!strcmp(k, "preamp_db")) c.preamp_db = clampf(v, -12, 9);
        else if (!strcmp(k, "hpf_hz")) c.hpf_hz = v < 25 ? 0 : clampf(v, 25, 150);
        else if (!strcmp(k, "stereo_width")) c.stereo_width = clampf(v, 0.5f, 1.8f);
        else if (!strcmp(k, "limiter_on")) c.limiter_on = v != 0;
        else if (!strcmp(k, "standby_on")) c.standby_on = v != 0;
        else if (!strcmp(k, "standby_ms")) c.standby_ms = (int)clampf(v, 500, 30000);
        else if (!strcmp(k, "preset")) c.preset_index = (int)v;
        else if (!strncmp(k, "band", 4) && k[4] >= '0' && k[4] < '7' && !k[5]) c.band_db[k[4]-'0'] = clampf(v, -12, 12);
    }
    fclose(fp); *out = c; return true;
}
bool padaudio_save_cfg(const char *path, const PadAudioParams *in) {
    FILE *fp = (path && in) ? fopen(path, "w") : NULL; if (!fp) return false;
    fprintf(fp, "enabled=%d\npreamp_db=%.2f\nhpf_hz=%.1f\nstereo_width=%.2f\nlimiter_on=%d\nstandby_on=%d\nstandby_ms=%d\npreset=%d\n",
            in->enabled?1:0, in->preamp_db, in->hpf_hz, in->stereo_width, in->limiter_on?1:0, in->standby_on?1:0, in->standby_ms, in->preset_index);
    for (int i = 0; i < PADAUDIO_BANDS; ++i) fprintf(fp, "band%d=%.2f\n", i, in->band_db[i]);
    fclose(fp); return true;
}
