// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurOskCore.h: Portable C99 logic for Lenovo Legion Tab Y700 5th Gen (TB-323FU / baldur)
// Liquid Glass Control Center, Touch Lock Screen, Dynamic Volume Keys, External Physical
// Keyboard Auto-Hide, and Refresh-Preserving HiDPI Mode Selection.
//
// Zero Apple framework dependencies so host unit tests run directly under ASan+UBSan.
#pragma once

#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// 1. String & Secure Memory Utilities
// -----------------------------------------------------------------------------
static inline void baldur_secure_zero(void *ptr, size_t len) {
    if (!ptr || len == 0) return;
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) *p++ = 0u;
}

static inline bool baldur_ct_equal(const uint8_t *a, const uint8_t *b, size_t len) {
    if (!a || !b) return false;
    uint8_t diff = 0u;
    for (size_t i = 0; i < len; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0u;
}

static inline bool baldur_str_eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static inline bool baldur_str_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return false;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

// -----------------------------------------------------------------------------
// 2. Physical External Keyboard Classification (USB & Bluetooth)
//    Excludes BaldurVirtualKbdHID (0x0627:0x0001), BaldurVkbdCtrlHID (0x1af4:0x4b42),
//    BaldurButtonsHID (0x1af4:0x5042), BLE styluses, and composite gaming-mouse
//    macro keyboard endpoints. Does NOT reject Built-In=Yes on USB because
//    Sm8750UsbHostStackA2 marks external USB devices Built-In=Yes.
// -----------------------------------------------------------------------------
enum {
    kBaldurHidPageGenericDesktop = 0x01u,
    kBaldurHidUsageMouse         = 0x02u,
    kBaldurHidUsageKeyboard      = 0x06u,
};

typedef struct {
    uint32_t vendorId;
    uint32_t productId;
    uint32_t primaryUsagePage;
    uint32_t primaryUsage;
    int bootProtocol;                  // -1 if unknown, 0=none, 1=Boot Keyboard, 2=Boot Mouse
    bool hasMouseSiblingOnSameLocation;
    const char *transport;             // "USB", "Bluetooth", "Bluetooth Low Energy", "SPMI", "SPI", "Virtual"
    const char *product;
    const char *serial;
} BaldurHidKeyboardInfo;

static inline bool baldur_is_physical_external_keyboard(const BaldurHidKeyboardInfo *info) {
    if (!info) return false;
    // Must be a primary Generic Desktop Keyboard (0x01 / 0x06).
    if (info->primaryUsagePage != kBaldurHidPageGenericDesktop ||
        info->primaryUsage != kBaldurHidUsageKeyboard) {
        return false;
    }
    // Exclude our own virtual keyboard, control HID, buttons, debug HID, and known BLE pens.
    if (info->vendorId == 0x0627u && info->productId == 0x0001u) return false; // BaldurVirtualKbdHID
    if (info->vendorId == 0x1af4u && info->productId == 0x4b42u) return false; // BaldurVkbdCtrlHID
    if (info->vendorId == 0x1af4u && info->productId == 0x5042u) return false; // BaldurButtonsHID
    if (info->vendorId == 0x1af4u && info->productId == 0x5055u) return false; // USB debug HID
    if (info->vendorId == 0x00d2u && info->productId == 0x0580u) return false; // BLE Pencil button

    // Exclude virtual and internal bus transports.
    if (info->transport && info->transport[0]) {
        if (baldur_str_eq_ci(info->transport, "Virtual") ||
            baldur_str_eq_ci(info->transport, "SPMI") ||
            baldur_str_eq_ci(info->transport, "SPI") ||
            baldur_str_eq_ci(info->transport, "I2C") ||
            baldur_str_eq_ci(info->transport, "Serial")) {
            return false;
        }
    }

    if (info->serial && (strcmp(info->serial, "BaldurVkbd0") == 0 ||
                         strcmp(info->serial, "BaldurVkbdCtrl0") == 0)) {
        return false;
    }

    if (info->product && info->product[0]) {
        if (baldur_str_contains_ci(info->product, "Baldur Virtual") ||
            baldur_str_contains_ci(info->product, "Baldur Keyboard Control") ||
            baldur_str_contains_ci(info->product, "Baldur Buttons") ||
            baldur_str_contains_ci(info->product, "Pencil") ||
            baldur_str_contains_ci(info->product, "Stylus")) {
            return false;
        }
    }

    // Composite gaming mice (e.g. MCHOSE A7 V2 Pro on USB) often expose a secondary
    // non-boot (BootProtocol == 0) keyboard endpoint for macro/DPI hotkeys alongside
    // a Mouse endpoint on the same LocationID. Real USB keyboards & combo receivers
    // either advertise BootProtocol == 1, have no mouse sibling, or carry a keyboard/
    // receiver/combo product name.
    if (info->transport && baldur_str_eq_ci(info->transport, "USB") &&
        info->hasMouseSiblingOnSameLocation && info->bootProtocol != 1) {
        const bool namedKbdOrCombo = info->product &&
            (baldur_str_contains_ci(info->product, "Keyboard") ||
             baldur_str_contains_ci(info->product, "Kbd") ||
             baldur_str_contains_ci(info->product, "Receiver") ||
             baldur_str_contains_ci(info->product, "Unifying") ||
             baldur_str_contains_ci(info->product, "Bolt") ||
             baldur_str_contains_ci(info->product, "Combo"));
        if (!namedKbdOrCombo) return false;
    }

    return true;
}

// -----------------------------------------------------------------------------
// 3. Rotation Normalization & Dynamic Volume Keys Mapping
//    TB-323FU (baldur) physical buttons lie on the right edge in portrait (0 deg):
//    Vol+ upper, Vol- lower. Under CGDisplayRotation (TouchRotation.h):
//      0 deg   (top edge up)    -> Vol+ up,    Vol- down  -> swap = false
//      90 deg  (left edge up)   -> Vol+ right, Vol- left  -> swap = false
//      180 deg (bottom edge up) -> Vol+ down,  Vol- up    -> swap = true
//      270 deg (right edge up)  -> Vol+ left,  Vol- right -> swap = true
// -----------------------------------------------------------------------------
static inline int baldur_normalize_rotation_deg(int deg) {
    int m = ((deg % 360) + 360) % 360;
    if (m >= 45 && m < 135) return 90;
    if (m >= 135 && m < 225) return 180;
    if (m >= 225 && m < 315) return 270;
    return 0;
}

static inline bool baldur_should_swap_volume_keys(int rotDeg, bool dynamicEnabled) {
    if (!dynamicEnabled) return false;
    int norm = baldur_normalize_rotation_deg(rotDeg);
    return (norm == 180 || norm == 270);
}

static inline int baldur_apply_volume_delta(int rawDelta, int rotDeg, bool dynamicEnabled) {
    return baldur_should_swap_volume_keys(rotDeg, dynamicEnabled) ? -rawDelta : rawDelta;
}

// -----------------------------------------------------------------------------
// 4. 9-Dot Pattern Geometry (Exact 8 Collinear Midpoint Auto-Insertions) & PIN
// -----------------------------------------------------------------------------
static inline int baldur_pattern_midpoint(int a, int b) {
    if (a == b || a < 0 || a > 8 || b < 0 || b > 8) return -1;
    int ar = a / 3, ac = a % 3;
    int br = b / 3, bc = b % 3;
    int dr = ar - br, dc = ac - bc;
    if ((dr == 0 && (dc == 2 || dc == -2)) ||
        (dc == 0 && (dr == 2 || dr == -2)) ||
        ((dr == 2 || dr == -2) && (dc == 2 || dc == -2))) {
        return ((ar + br) / 2) * 3 + ((ac + bc) / 2);
    }
    return -1;
}

static inline bool baldur_pattern_contains(const int *nodes, int count, int node) {
    for (int i = 0; i < count; ++i) {
        if (nodes[i] == node) return true;
    }
    return false;
}

static inline bool baldur_pattern_append_node(int *nodes, int *count, int maxNodes, int node) {
    if (!nodes || !count || node < 0 || node > 8 || maxNodes <= 0) return false;
    if (baldur_pattern_contains(nodes, *count, node)) return false;
    if (*count > 0) {
        int mid = baldur_pattern_midpoint(nodes[*count - 1], node);
        if (mid >= 0 && !baldur_pattern_contains(nodes, *count, mid)) {
            if (*count >= maxNodes) return false;
            nodes[(*count)++] = mid;
        }
    }
    if (*count >= maxNodes) return false;
    nodes[(*count)++] = node;
    return true;
}

static inline bool baldur_pattern_format(const int *nodes, int count, char *out, size_t cap) {
    if (!nodes || !out || count < 4 || count > 9 || cap < 18) return false;
    size_t pos = 0;
    for (int i = 0; i < count; ++i) {
        if (nodes[i] < 0 || nodes[i] > 8) return false;
        if (i > 0) out[pos++] = '-';
        out[pos++] = (char)('0' + nodes[i]);
    }
    out[pos] = '\0';
    return true;
}

static inline bool baldur_pin_valid(const char *pin) {
    if (!pin) return false;
    size_t len = strlen(pin);
    if (len < 4 || len > 8) return false;
    for (size_t i = 0; i < len; ++i) {
        if (pin[i] < '0' || pin[i] > '9') return false;
    }
    return true;
}

// -----------------------------------------------------------------------------
// 5. Cryptographic Primitives: SHA-256 + HMAC-SHA256 + PBKDF2-HMAC-SHA256
// -----------------------------------------------------------------------------
static inline uint32_t baldur_rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static inline uint32_t baldur_load_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void baldur_store_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xffu);
    p[1] = (uint8_t)((v >> 16) & 0xffu);
    p[2] = (uint8_t)((v >> 8) & 0xffu);
    p[3] = (uint8_t)(v & 0xffu);
}

static inline void baldur_store_be64(uint8_t *p, uint64_t v) {
    for (int i = 7; i >= 0; --i) {
        p[i] = (uint8_t)(v & 0xffu);
        v >>= 8;
    }
}

typedef struct {
    uint32_t h[8];
    uint8_t buf[64];
    size_t bufLen;
    uint64_t totalBits;
} BaldurSha256Ctx;

static inline void baldur_sha256_init(BaldurSha256Ctx *c) {
    c->h[0] = 0x6a09e667u; c->h[1] = 0xbb67ae85u;
    c->h[2] = 0x3c6ef372u; c->h[3] = 0xa54ff53au;
    c->h[4] = 0x510e527fu; c->h[5] = 0x9b05688cu;
    c->h[6] = 0x1f83d9abu; c->h[7] = 0x5be0cd19u;
    c->bufLen = 0;
    c->totalBits = 0;
}

static inline void baldur_sha256_compress(BaldurSha256Ctx *c, const uint8_t block[64]) {
    static const uint32_t K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) w[i] = baldur_load_be32(block + i * 4);
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = baldur_rotr32(w[i - 15], 7) ^ baldur_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = baldur_rotr32(w[i - 2], 17) ^ baldur_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], hh = c->h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = baldur_rotr32(e, 6) ^ baldur_rotr32(e, 11) ^ baldur_rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + K[i] + w[i];
        uint32_t S0 = baldur_rotr32(a, 2) ^ baldur_rotr32(a, 13) ^ baldur_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += hh;
    baldur_secure_zero(w, sizeof(w));
}

static inline void baldur_sha256_update(BaldurSha256Ctx *c, const uint8_t *data, size_t len) {
    if (!data || len == 0) return;
    c->totalBits += (uint64_t)len * 8ULL;
    size_t off = 0;
    if (c->bufLen > 0) {
        size_t take = 64u - c->bufLen;
        if (take > len) take = len;
        memcpy(c->buf + c->bufLen, data, take);
        c->bufLen += take;
        off += take;
        if (c->bufLen == 64u) {
            baldur_sha256_compress(c, c->buf);
            c->bufLen = 0;
        }
    }
    while (off + 64u <= len) {
        baldur_sha256_compress(c, data + off);
        off += 64u;
    }
    if (off < len) {
        c->bufLen = len - off;
        memcpy(c->buf, data + off, c->bufLen);
    }
}

static inline void baldur_sha256_final(BaldurSha256Ctx *c, uint8_t out[32]) {
    c->buf[c->bufLen++] = 0x80u;
    if (c->bufLen > 56u) {
        memset(c->buf + c->bufLen, 0, 64u - c->bufLen);
        baldur_sha256_compress(c, c->buf);
        c->bufLen = 0;
    }
    memset(c->buf + c->bufLen, 0, 56u - c->bufLen);
    baldur_store_be64(c->buf + 56u, c->totalBits);
    baldur_sha256_compress(c, c->buf);
    for (int i = 0; i < 8; ++i) baldur_store_be32(out + i * 4, c->h[i]);
    baldur_secure_zero(c, sizeof(*c));
}

static inline void baldur_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    BaldurSha256Ctx c;
    baldur_sha256_init(&c);
    baldur_sha256_update(&c, data, len);
    baldur_sha256_final(&c, out);
}

static inline void baldur_pbkdf2_sha256(const uint8_t *pass, size_t passLen,
                                        const uint8_t *salt, size_t saltLen,
                                        uint32_t iterations, uint8_t outKey[32]) {
    if (!outKey || iterations == 0 || saltLen > 64) return;
    uint8_t kPad[64];
    memset(kPad, 0, sizeof(kPad));
    if (passLen > 64) {
        baldur_sha256(pass, passLen, kPad);
    } else if (passLen > 0) {
        memcpy(kPad, pass, passLen);
    }
    uint8_t iPad[64], oPad[64];
    for (size_t i = 0; i < 64; ++i) {
        iPad[i] = (uint8_t)(kPad[i] ^ 0x36u);
        oPad[i] = (uint8_t)(kPad[i] ^ 0x5cu);
    }
    BaldurSha256Ctx baseIn, baseOut;
    baldur_sha256_init(&baseIn);
    baldur_sha256_update(&baseIn, iPad, 64);
    baldur_sha256_init(&baseOut);
    baldur_sha256_update(&baseOut, oPad, 64);

    uint8_t saltBlk[68];
    if (saltLen > 0) memcpy(saltBlk, salt, saltLen);
    baldur_store_be32(saltBlk + saltLen, 1u);

    uint8_t u[32], t[32], tmp[32];
    BaldurSha256Ctx ci = baseIn, co = baseOut;
    baldur_sha256_update(&ci, saltBlk, saltLen + 4u);
    baldur_sha256_final(&ci, tmp);
    baldur_sha256_update(&co, tmp, 32);
    baldur_sha256_final(&co, u);
    memcpy(t, u, 32);

    for (uint32_t it = 1; it < iterations; ++it) {
        ci = baseIn;
        baldur_sha256_update(&ci, u, 32);
        baldur_sha256_final(&ci, tmp);
        co = baseOut;
        baldur_sha256_update(&co, tmp, 32);
        baldur_sha256_final(&co, u);
        for (size_t j = 0; j < 32; ++j) t[j] ^= u[j];
    }
    memcpy(outKey, t, 32);

    baldur_secure_zero(kPad, sizeof(kPad));
    baldur_secure_zero(iPad, sizeof(iPad));
    baldur_secure_zero(oPad, sizeof(oPad));
    baldur_secure_zero(&baseIn, sizeof(baseIn));
    baldur_secure_zero(&baseOut, sizeof(baseOut));
    baldur_secure_zero(saltBlk, sizeof(saltBlk));
    baldur_secure_zero(u, sizeof(u));
    baldur_secure_zero(t, sizeof(t));
    baldur_secure_zero(tmp, sizeof(tmp));
}

static inline void baldur_hex_encode(const uint8_t *in, size_t len, char *out) {
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[i * 2]     = kHex[(in[i] >> 4) & 0xfu];
        out[i * 2 + 1] = kHex[in[i] & 0xfu];
    }
    out[len * 2] = '\0';
}

static inline bool baldur_hex_decode(const char *hex, uint8_t *out, size_t outLen) {
    if (!hex || !out || strlen(hex) != outLen * 2) return false;
    for (size_t i = 0; i < outLen; ++i) {
        int hi = -1, lo = -1;
        char c0 = hex[i * 2], c1 = hex[i * 2 + 1];
        if (c0 >= '0' && c0 <= '9') hi = c0 - '0';
        else if (c0 >= 'a' && c0 <= 'f') hi = 10 + (c0 - 'a');
        else if (c0 >= 'A' && c0 <= 'F') hi = 10 + (c0 - 'A');
        if (c1 >= '0' && c1 <= '9') lo = c1 - '0';
        else if (c1 >= 'a' && c1 <= 'f') lo = 10 + (c1 - 'a');
        else if (c1 >= 'A' && c1 <= 'F') lo = 10 + (c1 - 'A');
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

// -----------------------------------------------------------------------------
// 6. Anti-Bruteforce Lockout Policy (matches OPDUnlockCore.h tiers)
// -----------------------------------------------------------------------------
enum {
    kBaldurLockoutTier1Fails  = 5u,
    kBaldurLockoutTier1Sec    = 30u,
    kBaldurLockoutTier2Fails  = 8u,
    kBaldurLockoutTier2Sec    = 300u,
    kBaldurLockoutForceNative = 10u,
};

typedef struct {
    uint32_t failCount;
    int64_t cooldownUntil;
    bool forceNativePassword;
} BaldurLockoutState;

typedef struct {
    bool allowed;
    uint32_t failCount;
    uint32_t cooldownRemaining;
    uint32_t triesUntilNextLock;
    bool forceNativePassword;
} BaldurLockoutDecision;

static inline BaldurLockoutDecision baldur_lockout_evaluate(const BaldurLockoutState *st, int64_t nowSec) {
    BaldurLockoutDecision d;
    memset(&d, 0, sizeof(d));
    if (!st) { d.allowed = true; d.triesUntilNextLock = kBaldurLockoutTier1Fails; return d; }
    d.failCount = st->failCount;
    d.forceNativePassword = st->forceNativePassword || (st->failCount >= kBaldurLockoutForceNative);
    if (d.forceNativePassword) {
        d.allowed = false;
        return d;
    }
    if (st->cooldownUntil > nowSec) {
        d.allowed = false;
        d.cooldownRemaining = (uint32_t)(st->cooldownUntil - nowSec);
        return d;
    }
    d.allowed = true;
    if (st->failCount < kBaldurLockoutTier1Fails) {
        d.triesUntilNextLock = kBaldurLockoutTier1Fails - st->failCount;
    } else if (st->failCount < kBaldurLockoutTier2Fails) {
        d.triesUntilNextLock = kBaldurLockoutTier2Fails - st->failCount;
    } else if (st->failCount < kBaldurLockoutForceNative) {
        d.triesUntilNextLock = kBaldurLockoutForceNative - st->failCount;
    }
    return d;
}

static inline BaldurLockoutDecision baldur_lockout_record_fail(BaldurLockoutState *st, int64_t nowSec) {
    if (!st) return baldur_lockout_evaluate(NULL, nowSec);
    st->failCount++;
    if (st->failCount >= kBaldurLockoutForceNative) {
        st->forceNativePassword = true;
        st->cooldownUntil = 0;
    } else if (st->failCount == kBaldurLockoutTier2Fails) {
        st->cooldownUntil = nowSec + kBaldurLockoutTier2Sec;
    } else if (st->failCount == kBaldurLockoutTier1Fails) {
        st->cooldownUntil = nowSec + kBaldurLockoutTier1Sec;
    }
    return baldur_lockout_evaluate(st, nowSec);
}

static inline void baldur_lockout_record_success(BaldurLockoutState *st) {
    if (!st) return;
    st->failCount = 0;
    st->cooldownUntil = 0;
    st->forceNativePassword = false;
}

// -----------------------------------------------------------------------------
// 7. Refresh-Rate-Preserving HiDPI Display Mode Selector
// -----------------------------------------------------------------------------
typedef struct {
    size_t width;
    size_t height;
    size_t pixelWidth;
    double refreshHz;
} BaldurDisplayModeDesc;

static inline int baldur_select_display_mode(const BaldurDisplayModeDesc *modes, int count,
                                             bool landscape, int scalePct, double preferredHz) {
    if (!modes || count <= 0 || scalePct < 100 || scalePct > 250) return -1;
    double nativeLong = 0.0;
    double nativeShort = 0.0;
    double hidpiLong = 0.0;
    double hidpiShort = 0.0;
    for (int i = 0; i < count; ++i) {
        const BaldurDisplayModeDesc *m = &modes[i];
        if (m->width == 0 || m->height == 0) continue;
        if (m->pixelWidth == m->width) {
            double hi = (double)(m->width >= m->height ? m->width : m->height);
            double lo = (double)(m->width >= m->height ? m->height : m->width);
            if (hi * lo > nativeLong * nativeShort) {
                nativeLong = hi;
                nativeShort = lo;
            }
        } else if (m->pixelWidth > m->width) {
            double pw = (double)m->pixelWidth;
            double ph = floor(((double)m->pixelWidth * (double)m->height) / (double)m->width + 0.5);
            double hi = (pw >= ph) ? pw : ph;
            double lo = (pw >= ph) ? ph : pw;
            if (hi * lo > hidpiLong * hidpiShort) {
                hidpiLong = hi;
                hidpiShort = lo;
            }
        }
    }
    if (nativeLong <= 0.0 || nativeShort <= 0.0) {
        nativeLong = (hidpiLong > 0.0) ? hidpiLong : 3040.0;
        nativeShort = (hidpiShort > 0.0) ? hidpiShort : 1904.0;
    }
    const double shortTarget = nativeShort * 100.0 / (double)scalePct;
    const double longTarget  = nativeLong * 100.0 / (double)scalePct;
    const double tw = landscape ? longTarget : shortTarget;
    const double th = landscape ? shortTarget : longTarget;
    const bool wantNative1x = (scalePct <= 105);

    int bestIdx = -1;
    double bestDimDiff = 1e9;
    double bestRateDiff = 1e9;
    double bestHz = -1.0;

    for (int i = 0; i < count; ++i) {
        const BaldurDisplayModeDesc *m = &modes[i];
        if (wantNative1x) {
            if (m->pixelWidth != m->width) continue;
        } else {
            if (m->pixelWidth < m->width * 2) continue;
        }
        if ((landscape && m->width <= m->height) || (!landscape && m->height <= m->width)) continue;
        const double dimDiff = fabs((double)m->width - tw) + fabs((double)m->height - th);
        if (dimDiff >= 40.0) continue;

        const double rateDiff = (preferredHz > 1.0) ? fabs(m->refreshHz - preferredHz) : 0.0;
        bool better = false;
        if (bestIdx < 0) {
            better = true;
        } else if (dimDiff + 0.5 < bestDimDiff) {
            better = true;
        } else if (fabs(dimDiff - bestDimDiff) <= 0.5) {
            if (preferredHz > 1.0) {
                if (rateDiff + 0.5 < bestRateDiff) better = true;
                else if (fabs(rateDiff - bestRateDiff) <= 0.5 && m->refreshHz > bestHz) better = true;
            } else if (m->refreshHz > bestHz) {
                better = true;
            }
        }
        if (better) {
            bestIdx = i;
            bestDimDiff = dimDiff;
            bestRateDiff = rateDiff;
            bestHz = m->refreshHz;
        }
    }
    return bestIdx;
}

// -----------------------------------------------------------------------------
// 8. Control Center Scroll & Touch-Pan Helpers
// -----------------------------------------------------------------------------
typedef enum {
    kBaldurPanUndecided = 0,
    kBaldurPanScroll    = 1,
    kBaldurPanSlider    = 2,
} BaldurPanMode;

static inline double baldur_cc_clamp_scroll(double scrollY, double contentH, double viewportH) {
    double maxY = contentH - viewportH;
    if (maxY <= 0.0) return 0.0;
    if (scrollY < 0.0) return 0.0;
    if (scrollY > maxY) return maxY;
    return scrollY;
}

// Apply AppKit scrollWheel deltas in flipped content coordinates (0 = top, maxY = bottom).
// On macOS, negative scrollingDeltaY scrolls viewport downward (increases scrollY).
static inline double baldur_cc_apply_scroll_wheel(double currentScrollY, double contentH, double viewportH,
                                                  double scrollingDeltaY, double legacyDeltaY,
                                                  bool hasPrecise) {
    double deltaPx = 0.0;
    if (hasPrecise) {
        deltaPx = scrollingDeltaY;
    } else {
        double lines = (fabs(scrollingDeltaY) > 1e-6) ? scrollingDeltaY : legacyDeltaY;
        deltaPx = lines * 20.0;
    }
    return baldur_cc_clamp_scroll(currentScrollY - deltaPx, contentH, viewportH);
}

// Direct 1:1 touch/mouse drag scroll in flipped container coordinates (+Y downward):
// dragging finger UP (curContainerY < startContainerY) reveals lower content (scrollY increases).
static inline double baldur_cc_apply_touch_pan(double startScrollY, double startContainerY,
                                               double curContainerY, double contentH, double viewportH) {
    double dy = curContainerY - startContainerY;
    return baldur_cc_clamp_scroll(startScrollY - dy, contentH, viewportH);
}

// Disambiguate tap vs vertical scroll vs horizontal slider drag.
static inline BaldurPanMode baldur_cc_classify_pan(double dx, double dy, bool onSlider, bool scrollable) {
    double adx = fabs(dx);
    double ady = fabs(dy);
    if (!scrollable) {
        return onSlider ? kBaldurPanSlider : kBaldurPanUndecided;
    }
    if (onSlider) {
        if (adx >= 6.0 && adx >= ady) return kBaldurPanSlider;
        if (ady >= 9.0 && ady > adx * 1.35) return kBaldurPanScroll;
        return kBaldurPanUndecided;
    }
    if (ady >= 8.0 && ady >= adx * 0.85) return kBaldurPanScroll;
    return kBaldurPanUndecided;
}

// Compute vertical overlay scrollbar thumb geometry inside a track of height trackH.
// Returns false if content fits inside the viewport (no scrollbar needed).
static inline bool baldur_cc_scrollbar_thumb(double scrollY, double contentH, double viewportH,
                                             double trackH, double minThumbH,
                                             double *outY, double *outH) {
    if (!outY || !outH || contentH <= viewportH + 0.5 || viewportH <= 0.0 || trackH <= 0.0) {
        return false;
    }
    double maxY = contentH - viewportH;
    double clamped = baldur_cc_clamp_scroll(scrollY, contentH, viewportH);
    double thumbH = trackH * (viewportH / contentH);
    if (thumbH < minThumbH) thumbH = minThumbH;
    if (thumbH > trackH) thumbH = trackH;
    double travel = trackH - thumbH;
    double ratio = (maxY > 0.0) ? (clamped / maxY) : 0.0;
    *outY = ratio * travel;
    *outH = thumbH;
    return true;
}

#ifdef __cplusplus
}
#endif
