// Ours (MIT). See raw10.h: MIPI-packed BGGR RAW10 to BGRA, the arithmetic the camera's picture path is built on, with a
// self-test so a wrong table or a wrong group offset is caught without a camera. No framework, no allocation per frame.
#include "raw10.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// sqrt(v * 255) over 0...255: the sensor's response is close enough to linear in light that a square root is what makes
// the picture look like a picture; the table is built once, on the first frame.
static uint8_t iceland_raw10_tone[256];
static int iceland_raw10_tone_ready;

static void iceland_raw10_build_tone(void)
{
    if (iceland_raw10_tone_ready)
        return;
    for (int value = 0; value < 256; value++) {
        double level = sqrt((double)value * 255.0);
        if (level > 255.0)
            level = 255.0;
        iceland_raw10_tone[value] = (uint8_t)level;
    }
    iceland_raw10_tone_ready = 1;
}

// Black level, white balance, tone curve: one channel of one pixel.
static uint8_t iceland_raw10_channel(int sample, int gain)
{
    int level = sample - ICELAND_RAW10_BLACK_OFFSET;
    if (level < 0)
        level = 0;
    level = (level * gain) >> 8;
    if (level > 255)
        level = 255;
    return iceland_raw10_tone[level];
}

// kit2-cam: a sample at or above this (of 255) is taken as clipped and left out of the white balance's sums.
#define ICELAND_RAW10_WB_CLIP 250
#define ICELAND_RAW10_WB_MIN 256
#define ICELAND_RAW10_WB_MAX 1024

void iceland_raw10_wb_init(iceland_raw10_wb *wb, int enabled)
{
    memset(wb, 0, sizeof(*wb));
    wb->enabled = enabled;
    wb->gain_red = ICELAND_RAW10_GAIN_RED;
    wb->gain_blue = ICELAND_RAW10_GAIN_BLUE;
}

static int iceland_raw10_wb_step(int gain, uint64_t green, uint64_t other)
{
    int64_t target = (int64_t)(green * 256 / other);

    if (target < ICELAND_RAW10_WB_MIN)
        target = ICELAND_RAW10_WB_MIN;
    if (target > ICELAND_RAW10_WB_MAX)
        target = ICELAND_RAW10_WB_MAX;
    // a quarter of the way, at least one step while there is a difference
    int64_t step = (target - gain) / 4;
    if (step == 0 && target != gain)
        step = target > gain ? 1 : -1;
    return (int)(gain + step);
}

void iceland_raw10_wb_update(iceland_raw10_wb *wb)
{
    // A frame too dark (green mean under 2 of 255) or too small says nothing about the light's colour.
    if (wb->enabled && wb->count >= 1000 && wb->sum[1] >= 2 * wb->count && wb->sum[0] > 0 && wb->sum[2] > 0) {
        wb->gain_blue = iceland_raw10_wb_step(wb->gain_blue, wb->sum[1], wb->sum[0]);
        wb->gain_red = iceland_raw10_wb_step(wb->gain_red, wb->sum[1], wb->sum[2]);
    }
    wb->sum[0] = wb->sum[1] = wb->sum[2] = 0;
    wb->count = 0;
}

// One quad's B, G, R (the top eight bits as the kernel keeps them), and its contribution to the white balance's sums.
static inline void iceland_raw10_quad(const uint8_t *group0, const uint8_t *group1, size_t k, int *blue, int *green,
                                      int *red, iceland_raw10_wb *wb)
{
    int g0 = group0[2 * k + 1], g1 = group1[2 * k];

    *blue = group0[2 * k];
    *green = (g0 + g1) / 2;
    *red = group1[2 * k + 1];
    if (wb && *blue < ICELAND_RAW10_WB_CLIP && g0 < ICELAND_RAW10_WB_CLIP && g1 < ICELAND_RAW10_WB_CLIP &&
        *red < ICELAND_RAW10_WB_CLIP) {
        wb->sum[0] += *blue > ICELAND_RAW10_BLACK_OFFSET ? (uint64_t)(*blue - ICELAND_RAW10_BLACK_OFFSET) : 0;
        wb->sum[1] += *green > ICELAND_RAW10_BLACK_OFFSET ? (uint64_t)(*green - ICELAND_RAW10_BLACK_OFFSET) : 0;
        wb->sum[2] += *red > ICELAND_RAW10_BLACK_OFFSET ? (uint64_t)(*red - ICELAND_RAW10_BLACK_OFFSET) : 0;
        wb->count++;
    }
}

void iceland_raw10_to_bgra_wb(const uint8_t *raw, size_t raw_stride, uint8_t *bgra, size_t bgra_stride, iceland_raw10_wb *wb)
{
    const int gain_blue = wb ? wb->gain_blue : ICELAND_RAW10_GAIN_BLUE;
    const int gain_red = wb ? wb->gain_red : ICELAND_RAW10_GAIN_RED;

    iceland_raw10_build_tone();
    for (size_t y = 0; y < ICELAND_RAW10_OUTPUT_HEIGHT; y++) {
        const uint8_t *row0 = raw + (2 * y) * raw_stride;      // the quad's B G B G line
        const uint8_t *row1 = row0 + raw_stride;               // the quad's G R G R line
        uint8_t *out = bgra + y * bgra_stride;
        for (size_t x = 0; x < ICELAND_RAW10_OUTPUT_WIDTH; x += 2) {
            const uint8_t *group0 = row0 + (x / 2) * ICELAND_RAW10_GROUP_BYTES;
            const uint8_t *group1 = row1 + (x / 2) * ICELAND_RAW10_GROUP_BYTES;
            for (size_t k = 0; k < 2; k++) {
                uint8_t *pixel = out + (x + k) * 4;
                int blue, green, red;
                iceland_raw10_quad(group0, group1, k, &blue, &green, &red, wb);
                pixel[0] = iceland_raw10_channel(blue, gain_blue);
                pixel[1] = iceland_raw10_channel(green, ICELAND_RAW10_GAIN_GREEN);
                pixel[2] = iceland_raw10_channel(red, gain_red);
                pixel[3] = 0xFF;
            }
        }
    }
}

void iceland_raw10_to_bgra(const uint8_t *raw, size_t raw_stride, uint8_t *bgra, size_t bgra_stride)
{
    iceland_raw10_to_bgra_wb(raw, raw_stride, bgra, bgra_stride, NULL);
}

// ---- kit2-cam: 420v -------------------------------------------------------------------------------------------------
// BT.709, video range, in 8.8: Y = 16 + (47 R + 157 G + 16 B) / 256 (219/255 of 0.2126 0.7152 0.0722);
// Cb = 128 + (-26 R - 86 G + 112 B) / 256, Cr = 128 + (112 R - 102 G - 10 B) / 256 (224/255 of the 709 difference rows).
static inline uint8_t iceland_raw10_luma(int r, int g, int b)
{
    return (uint8_t)(16 + ((47 * r + 157 * g + 16 * b + 128) >> 8));
}

static inline uint8_t iceland_raw10_chroma(int v)
{
    // v in -28560 .. 28560: shifted positive before the >> (no negative shift), then the video-range limits
    int c = (v + 32896) >> 8;
    return (uint8_t)(c < 16 ? 16 : c > 240 ? 240 : c);
}

int iceland_raw10_to_420v(const uint8_t *raw, size_t raw_stride, uint8_t *y_plane, size_t y_stride, uint8_t *uv_plane,
                          size_t uv_stride, int out_w, int out_h, uint8_t *scratch, iceland_raw10_wb *wb)
{
    enum { W = ICELAND_RAW10_OUTPUT_WIDTH, H = ICELAND_RAW10_OUTPUT_HEIGHT, kMaxW = 1920, kMaxH = 1080 };
    static int col_index[kMaxW], col_frac[kMaxW], row_index[kMaxH], row_frac[kMaxH];
    static int table_w, table_h;
    const int gain_blue = wb ? wb->gain_blue : ICELAND_RAW10_GAIN_BLUE;
    const int gain_red = wb ? wb->gain_red : ICELAND_RAW10_GAIN_RED;

    if (!raw || !y_plane || !uv_plane || !scratch || out_w < 2 || out_h < 2 || (out_w & 1) || (out_h & 1) || out_w > kMaxW ||
        out_h > kMaxH || y_stride < (size_t)out_w || uv_stride < (size_t)out_w)
        return 1;
    iceland_raw10_build_tone();

    // 1. the quads' RGB, as iceland_raw10_to_bgra makes them (R G B order here)
    for (size_t y = 0; y < H; y++) {
        const uint8_t *row0 = raw + (2 * y) * raw_stride;
        const uint8_t *row1 = row0 + raw_stride;
        uint8_t *out = scratch + y * W * 3;
        for (size_t x = 0; x < W; x += 2) {
            const uint8_t *group0 = row0 + (x / 2) * ICELAND_RAW10_GROUP_BYTES;
            const uint8_t *group1 = row1 + (x / 2) * ICELAND_RAW10_GROUP_BYTES;
            for (size_t k = 0; k < 2; k++) {
                uint8_t *pixel = out + (x + k) * 3;
                int blue, green, red;
                iceland_raw10_quad(group0, group1, k, &blue, &green, &red, wb);
                pixel[0] = iceland_raw10_channel(red, gain_red);
                pixel[1] = iceland_raw10_channel(green, ICELAND_RAW10_GAIN_GREEN);
                pixel[2] = iceland_raw10_channel(blue, gain_blue);
            }
        }
    }

    // 2. the crop of the output's aspect, centred, and the sampling tables (made again only when the size changes):
    //    output pixel centres onto the quad grid, 8-bit fractions
    if (table_w != out_w || table_h != out_h) {
        int crop_w = W, crop_h = H;
        if ((long)out_w * H >= (long)out_h * W)
            crop_h = (int)((long)W * out_h / out_w);
        else
            crop_w = (int)((long)H * out_w / out_h);
        const int x0 = (W - crop_w) / 2, y0 = (H - crop_h) / 2;
        for (int i = 0; i < out_w; i++) {
            long p = ((long)x0 << 8) + (((2L * i + 1) * crop_w << 8) / (2L * out_w)) - 128;   // 24.8, the centre
            if (p < 0)
                p = 0;
            col_index[i] = (int)(p >> 8) < W - 1 ? (int)(p >> 8) : W - 2;
            col_frac[i] = (int)(p >> 8) < W - 1 ? (int)(p & 255) : 255;
        }
        for (int j = 0; j < out_h; j++) {
            long p = ((long)y0 << 8) + (((2L * j + 1) * crop_h << 8) / (2L * out_h)) - 128;
            if (p < 0)
                p = 0;
            row_index[j] = (int)(p >> 8) < H - 1 ? (int)(p >> 8) : H - 2;
            row_frac[j] = (int)(p >> 8) < H - 1 ? (int)(p & 255) : 255;
        }
        table_w = out_w;
        table_h = out_h;
    }

    // 3. bilinear samples; four Y per 2 x 2 block and one CbCr pair from their mean
    for (int j = 0; j < out_h; j += 2) {
        for (int i = 0; i < out_w; i += 2) {
            int sum[3] = {0, 0, 0};
            for (int dj = 0; dj < 2; dj++) {
                const int fy = row_frac[j + dj];
                const uint8_t *r0 = scratch + (size_t)row_index[j + dj] * W * 3;
                const uint8_t *r1 = r0 + W * 3;
                for (int di = 0; di < 2; di++) {
                    const int fx = col_frac[i + di];
                    const uint8_t *a = r0 + col_index[i + di] * 3, *c = r1 + col_index[i + di] * 3;
                    int rgb[3];
                    for (int ch = 0; ch < 3; ch++) {
                        int top = a[ch] * (256 - fx) + a[ch + 3] * fx;
                        int bottom = c[ch] * (256 - fx) + c[ch + 3] * fx;
                        rgb[ch] = (top * (256 - fy) + bottom * fy + 32768) >> 16;
                        sum[ch] += rgb[ch];
                    }
                    y_plane[(size_t)(j + dj) * y_stride + i + di] = iceland_raw10_luma(rgb[0], rgb[1], rgb[2]);
                }
            }
            const int r = (sum[0] + 2) / 4, g = (sum[1] + 2) / 4, b = (sum[2] + 2) / 4;
            uint8_t *uv = uv_plane + (size_t)(j / 2) * uv_stride + i;
            uv[0] = iceland_raw10_chroma(-26 * r - 86 * g + 112 * b);
            uv[1] = iceland_raw10_chroma(112 * r - 102 * g - 10 * b);
        }
    }
    return 0;
}

static int iceland_raw10_check(const char *what, int got, int want)
{
    if (got == want)
        return 0;
    fprintf(stderr, "iceland_raw10_selftest: %s is %d, expected %d\n", what, got, want);
    return 1;
}

int iceland_raw10_selftest(void)
{
    enum { kStride = 2048 };
    const size_t raw_size = (size_t)kStride * ICELAND_RAW10_SENSOR_HEIGHT;
    const size_t bgra_stride = (size_t)ICELAND_RAW10_OUTPUT_WIDTH * 4;
    const size_t bgra_size = bgra_stride * ICELAND_RAW10_OUTPUT_HEIGHT;
    uint8_t *raw = calloc(1, raw_size);
    uint8_t *bgra = calloc(1, bgra_size);
    int failures = 0;

    if (!raw || !bgra) {
        free(raw);
        free(bgra);
        return 1;
    }

    // The first four pixels of the first two lines: B G B G over G R G R, five bytes per four pixels, the fifth byte the
    // four low bits the picture path ignores.
    raw[0] = 100; raw[1] = 120; raw[2] = 130; raw[3] = 140;
    raw[kStride + 0] = 110; raw[kStride + 1] = 125; raw[kStride + 2] = 150; raw[kStride + 3] = 160;

    iceland_raw10_to_bgra(raw, kStride, bgra, bgra_stride);
    // (0,0): B 100-16=84 -> *410>>8 = 134 -> sqrt(134*255) = 184; G (120+110)/2-16 = 99 -> 158; R 125-16=109 -> 196 ->
    // 223.
    failures += iceland_raw10_check("pixel (0,0) B", bgra[0], 184);
    failures += iceland_raw10_check("pixel (0,0) G", bgra[1], 158);
    failures += iceland_raw10_check("pixel (0,0) R", bgra[2], 223);
    failures += iceland_raw10_check("pixel (0,0) A", bgra[3], 255);
    // (1,0): B 130-16=114 -> 182 -> 215; G (140+150)/2-16 = 129 -> 181; R 160-16=144 -> *461>>8 = 259, clamped -> 255.
    failures += iceland_raw10_check("pixel (1,0) B", bgra[4], 215);
    failures += iceland_raw10_check("pixel (1,0) G", bgra[5], 181);
    failures += iceland_raw10_check("pixel (1,0) R", bgra[6], 255);
    failures += iceland_raw10_check("pixel (1,0) A", bgra[7], 255);

    for (size_t i = 0; i < (size_t)ICELAND_RAW10_OUTPUT_WIDTH * ICELAND_RAW10_OUTPUT_HEIGHT && failures == 0; i++) {
        if (bgra[i * 4 + 3] != 0xFF) {
            fprintf(stderr, "iceland_raw10_selftest: pixel %zu has alpha %d\n", i, bgra[i * 4 + 3]);
            failures++;
        }
    }

    // A uniform frame at the far end: the highest sample 255 minus black 16 keeps every channel bright, and the last line
    // of the picture is the last line pair of the frame only if the line pair loop and the strides are right.
    memset(raw, 0xFF, raw_size);
    iceland_raw10_to_bgra(raw, kStride, bgra, bgra_stride);
    {
        size_t last = ((size_t)ICELAND_RAW10_OUTPUT_HEIGHT - 1) * bgra_stride + ((size_t)ICELAND_RAW10_OUTPUT_WIDTH - 1) * 4;
        failures += iceland_raw10_check("uniform B", bgra[last], 255);
        failures += iceland_raw10_check("uniform G", bgra[last + 1], 246);
        failures += iceland_raw10_check("uniform R", bgra[last + 2], 255);
        failures += iceland_raw10_check("uniform A", bgra[last + 3], 255);
    }

    free(raw);
    free(bgra);
    if (failures) {
        fprintf(stderr, "iceland_raw10_selftest: %d failure(s)\n", failures);
        return 1;
    }
    return 0;
}

// ---- kit2-cam: the white balance's and the 420v path's self-test --------------------------------------------------------

// a frame whose quads are all (b, g, r) in the top eight bits, plus `bright_rows` quad rows of 240 grey at the top
static void iceland_raw10_fill(uint8_t *raw, size_t stride, int b, int g, int r, int bright_rows)
{
    for (size_t y = 0; y < ICELAND_RAW10_SENSOR_HEIGHT; y++) {
        uint8_t *row = raw + y * stride;
        const int lit = (int)(y / 2) < bright_rows;
        for (size_t x = 0; x < ICELAND_RAW10_SENSOR_WIDTH / 4; x++) {
            uint8_t *group = row + x * ICELAND_RAW10_GROUP_BYTES;
            if (y % 2 == 0) {
                group[0] = group[2] = (uint8_t)(lit ? 240 : b);
                group[1] = group[3] = (uint8_t)(lit ? 240 : g);
            } else {
                group[0] = group[2] = (uint8_t)(lit ? 240 : g);
                group[1] = group[3] = (uint8_t)(lit ? 240 : r);
            }
            group[4] = 0;
        }
    }
}

int iceland_raw10_selftest_v2(void)
{
    enum { kStride = 2048, kW = 1280, kH = 720 };
    const size_t raw_size = (size_t)kStride * ICELAND_RAW10_SENSOR_HEIGHT;
    uint8_t *raw = calloc(1, raw_size), *scratch = calloc(1, ICELAND_RAW10_SCRATCH_BYTES);
    uint8_t *y_plane = calloc(1, (size_t)kW * kH), *uv_plane = calloc(1, (size_t)kW * kH / 2);
    uint8_t *bgra = calloc(1, (size_t)ICELAND_RAW10_OUTPUT_WIDTH * 4 * ICELAND_RAW10_OUTPUT_HEIGHT);
    iceland_raw10_wb wb;
    int failures = 0;

    if (!raw || !scratch || !y_plane || !uv_plane || !bgra) {
        free(raw); free(scratch); free(y_plane); free(uv_plane); free(bgra);
        return 1;
    }
    // 1. a grey card under a light whose raw response is the fixed gains' inverse: the fixed gains make it grey already
    //    and the balance stays where it is (within its quarter steps)
    iceland_raw10_fill(raw, kStride, 16 + 64 * 256 / ICELAND_RAW10_GAIN_BLUE, 16 + 64, 16 + 64 * 256 / ICELAND_RAW10_GAIN_RED, 0);
    iceland_raw10_wb_init(&wb, 1);
    for (int k = 0; k < 30; k++) {
        iceland_raw10_to_bgra_wb(raw, kStride, bgra, (size_t)ICELAND_RAW10_OUTPUT_WIDTH * 4, &wb);
        iceland_raw10_wb_update(&wb);
    }
    failures += iceland_raw10_check("grey card: red gain within 3% of the fixed", abs(wb.gain_red - ICELAND_RAW10_GAIN_RED) * 33 <= ICELAND_RAW10_GAIN_RED, 1);
    failures += iceland_raw10_check("grey card: blue gain within 3% of the fixed", abs(wb.gain_blue - ICELAND_RAW10_GAIN_BLUE) * 33 <= ICELAND_RAW10_GAIN_BLUE, 1);
    // 2. a neutral raw frame (B = G = R): the gains go to 1x and the 420v picture has no colour
    iceland_raw10_fill(raw, kStride, 96, 96, 96, 0);
    iceland_raw10_wb_init(&wb, 1);
    for (int k = 0; k < 40; k++) {
        if (iceland_raw10_to_420v(raw, kStride, y_plane, kW, uv_plane, kW, kW, kH, scratch, &wb) != 0)
            failures++;
        iceland_raw10_wb_update(&wb);
    }
    failures += iceland_raw10_check("neutral: red gain at 1x", wb.gain_red, 256);
    failures += iceland_raw10_check("neutral: blue gain at 1x", wb.gain_blue, 256);
    iceland_raw10_to_420v(raw, kStride, y_plane, kW, uv_plane, kW, kW, kH, scratch, &wb);
    failures += iceland_raw10_check("neutral: Cb", uv_plane[(kH / 4) * kW + kW / 2], 128);
    failures += iceland_raw10_check("neutral: Cr", uv_plane[(kH / 4) * kW + kW / 2 + 1], 128);
    // 80 of 255 after black, tone sqrt(80 * 255) = 142 -> Y 16 + (220 * 142 + 128) >> 8 = 138
    failures += iceland_raw10_check("neutral: Y", y_plane[(kH / 2) * kW + kW / 2], 138);
    failures += iceland_raw10_check("neutral: Y at the corner", y_plane[(kH - 1) * kW + kW - 1], 138);
    // 3. the 16:9 crop: the top 70 quad rows (above the crop's first row 76) do not reach the picture
    iceland_raw10_fill(raw, kStride, 96, 96, 96, 70);
    iceland_raw10_to_420v(raw, kStride, y_plane, kW, uv_plane, kW, kW, kH, scratch, NULL);
    failures += iceland_raw10_check("crop: first row", y_plane[0], y_plane[(kH / 2) * kW]);
    // ... but they do reach an 816 x 612 (4:3) picture, whose crop is the whole frame
    iceland_raw10_to_420v(raw, kStride, y_plane, ICELAND_RAW10_OUTPUT_WIDTH, uv_plane, ICELAND_RAW10_OUTPUT_WIDTH,
                          ICELAND_RAW10_OUTPUT_WIDTH, ICELAND_RAW10_OUTPUT_HEIGHT, scratch, NULL);
    failures += iceland_raw10_check("4:3: first row is the bright band", y_plane[0] > 200, 1);
    // 4. a red frame: the gains stay inside 1x..4x; a black frame leaves the gains alone
    iceland_raw10_fill(raw, kStride, 17, 17, 200, 0);
    iceland_raw10_wb_init(&wb, 1);
    for (int k = 0; k < 40; k++) {
        iceland_raw10_to_bgra_wb(raw, kStride, bgra, (size_t)ICELAND_RAW10_OUTPUT_WIDTH * 4, &wb);
        iceland_raw10_wb_update(&wb);
    }
    failures += iceland_raw10_check("red frame: gains inside 1x..4x",
                                    wb.gain_red >= 256 && wb.gain_red <= 1024 && wb.gain_blue >= 256 && wb.gain_blue <= 1024, 1);
    iceland_raw10_fill(raw, kStride, 16, 16, 16, 0);
    iceland_raw10_wb_init(&wb, 1);
    iceland_raw10_to_bgra_wb(raw, kStride, bgra, (size_t)ICELAND_RAW10_OUTPUT_WIDTH * 4, &wb);
    iceland_raw10_wb_update(&wb);
    failures += iceland_raw10_check("black frame: red gain kept", wb.gain_red, ICELAND_RAW10_GAIN_RED);
    // 5. off: the fixed gains, whatever the frame
    iceland_raw10_fill(raw, kStride, 96, 96, 96, 0);
    iceland_raw10_wb_init(&wb, 0);
    iceland_raw10_to_bgra_wb(raw, kStride, bgra, (size_t)ICELAND_RAW10_OUTPUT_WIDTH * 4, &wb);
    iceland_raw10_wb_update(&wb);
    failures += iceland_raw10_check("off: red gain kept", wb.gain_red, ICELAND_RAW10_GAIN_RED);
    // 6. the primaries' BT.709 levels through the luma / chroma rows
    failures += iceland_raw10_check("709 white Y", iceland_raw10_luma(255, 255, 255), 235);
    failures += iceland_raw10_check("709 black Y", iceland_raw10_luma(0, 0, 0), 16);
    failures += iceland_raw10_check("709 red Y", iceland_raw10_luma(255, 0, 0), 63);
    failures += iceland_raw10_check("709 green Y", iceland_raw10_luma(0, 255, 0), 172);
    failures += iceland_raw10_check("709 blue Y", iceland_raw10_luma(0, 0, 255), 32);
    failures += iceland_raw10_check("709 blue Cb", iceland_raw10_chroma(112 * 255), 240);
    failures += iceland_raw10_check("709 yellow Cb", iceland_raw10_chroma(-26 * 255 - 86 * 255), 16);
    // 7. sizes it refuses
    failures += iceland_raw10_check("odd width refused",
                                    iceland_raw10_to_420v(raw, kStride, y_plane, kW, uv_plane, kW, 1279, 720, scratch, NULL), 1);
    failures += iceland_raw10_check("too big refused",
                                    iceland_raw10_to_420v(raw, kStride, y_plane, 4096, uv_plane, 4096, 4096, 720, scratch, NULL), 1);

    free(raw); free(scratch); free(y_plane); free(uv_plane); free(bgra);
    if (failures) {
        fprintf(stderr, "iceland_raw10_selftest_v2: %d failure(s)\n", failures);
        return 1;
    }
    return 0;
}
