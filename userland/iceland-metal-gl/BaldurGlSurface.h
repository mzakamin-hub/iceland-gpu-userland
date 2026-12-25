// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable C++17 ABI definitions and geometry/color-format helpers for the SM8850 (baldur)
// kernel OpenGL window-surface presentation path (IOGPUSurfaceMTL type=0x20 + BaldurMetalGL
// surface broker type=0). Kept free of XNU headers so every wire layout, region parser,
// color-depth mapping, slot index mapping, and IOAccelSurfaceInformation pack rule is
// host-testable under ASan+UBSan.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace baldur_gl_surface {

static constexpr uint32_t kGlOpenTypeSurface1 = 0x00u; // kIOAccelSurfaceClientType (BaldurMetalGL broker)
static constexpr uint32_t kGlOpenTypeSurface2 = 0x20u; // kIOAccelSurface2ClientType (IOGPUSurfaceMTL / SkyLight / CGL)

static constexpr uint32_t kGlSurfaceMaxDim = 16384u;
static constexpr uint32_t kGlSurfaceTableSlots = 64u;
static constexpr uint32_t kGlSurfaceMaxRegionBytes = 64u * 1024u;

static constexpr uint32_t kGlSurfaceModeWindowedBit = 0x0020u;
static constexpr uint32_t kGlSurfaceModeSurface2Bit = 0x4000u;
static constexpr uint32_t kGlScaleFixedSourceBit = 0x0002u;

// Apple IOGPUSurfaceMTL::surface_lock_options magic tokens (IOGPUFamily arm64e).
static constexpr uint64_t kGlInfoMagicAddr0 = 0x013375fcULL;
static constexpr uint32_t kGlInfoMagicRowBytes = 0x00bada55u;
static constexpr uint32_t kGlValidMaskFront = 0x800u; // slot 0 (GL index 1 / 0x7fffffff)
static constexpr uint32_t kGlValidMaskBack = 0x400u;  // slot 1 (GL index 0)

static constexpr uint32_t kGlIdxBack = 0u;
static constexpr uint32_t kGlIdxFront = 1u;
static constexpr uint32_t kGlIdxFrontLegacy = 0x7fffffffu;

static constexpr uint32_t kGlSurfaceStateIdleBit = 1u;

// Standard IOAccelSurfaceConnect externalMethod selectors (0..18) matching IOGPUSurfaceMTL.
enum SurfaceSelector : uint32_t {
    kSelSurfReadLockOptions = 0u,
    kSelSurfReadUnlockOptions = 1u,
    kSelSurfGetState = 2u,
    kSelSurfWriteLockOptions = 3u,
    kSelSurfWriteUnlockOptions = 4u,
    kSelSurfRead = 5u,
    kSelSurfSetShapeBacking = 6u,
    kSelSurfSetIDMode = 7u,
    kSelSurfSetScale = 8u,
    kSelSurfSetShape = 9u,
    kSelSurfFlush = 10u,
    kSelSurfQueryLock = 11u,
    kSelSurfReadLock = 12u,
    kSelSurfReadUnlock = 13u,
    kSelSurfWriteLock = 14u,
    kSelSurfWriteUnlock = 15u,
    kSelSurfControl = 16u,
    kSelSurfSetShapeBackingLen = 17u,
    kSelSurfSignalSharedEvent = 18u,

    // BaldurMetalGL userland drawable broker selectors (20..24; disjoint from 0..18).
    kSelBrokerQuery = 20u,
    kSelBrokerRegPorts = 21u,
    kSelBrokerUnreg = 22u,
    kSelBrokerAttach = 23u,
    kSelBrokerPresent = 24u,
};

// IOGPUSurfaceMTL::surface_control commands (selector 16).
enum SurfaceControlCmd : uint32_t {
    kCtrlSetBlocking = 0x01u,
    kCtrlQueryFlag04 = 0x04u,
    kCtrlUnsupported05 = 0x05u,
    kCtrlSupportsIOSurface = 0x10u,
    kCtrlGetBufferCount = 0x11u,
    kCtrlUnsupported12 = 0x12u,
    kCtrlQueryFlag13 = 0x13u,
    kCtrlCopyBufferPort = 0x14u,
};

struct AccelBounds {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
};
static_assert(sizeof(AccelBounds) == 8u, "IOAccelBounds wire size");

struct AccelDeviceRegionHdr {
    uint32_t num_rects;
    AccelBounds bounds;
};
static_assert(sizeof(AccelDeviceRegionHdr) == 12u, "IOAccelDeviceRegion header wire size");

struct AccelSurfaceScaling {
    AccelBounds buffer;
    int16_t sourceW;
    int16_t sourceH;
    uint32_t reserved[8];
};
static_assert(sizeof(AccelSurfaceScaling) == 0x2cu, "IOAccelSurfaceScaling wire size");

struct AccelSurfaceInfo {
    uint64_t address[4];
    uint32_t rowBytes;
    uint32_t width;
    uint32_t height;
    uint32_t pixelFormat;
    uint32_t flags;
    uint32_t colorTemperature[4];
    uint32_t typeDependent[4];
};
static_assert(sizeof(AccelSurfaceInfo) == 0x58u, "IOAccelSurfaceInformation wire size");
static_assert(offsetof(AccelSurfaceInfo, address) == 0x00u, "address offset");
static_assert(offsetof(AccelSurfaceInfo, rowBytes) == 0x20u, "rowBytes offset");
static_assert(offsetof(AccelSurfaceInfo, width) == 0x24u, "width offset");
static_assert(offsetof(AccelSurfaceInfo, height) == 0x28u, "height offset");
static_assert(offsetof(AccelSurfaceInfo, pixelFormat) == 0x2cu, "pixelFormat offset");

// Matches IOGPUSurfaceMTL::convertGLDrawableIndexToBufferIndex verbatim:
//   GL index 0          -> slot 1 (BACK)
//   GL index 1          -> slot 0 (FRONT)
//   GL index 0x7fffffff -> slot 0 (FRONT legacy)
//   other               -> -1
inline int convertGlIndexToSlot(uint32_t glIdx) {
    if (glIdx == kGlIdxBack) return 1;
    if (glIdx == kGlIdxFront || glIdx == kGlIdxFrontLegacy) return 0;
    return -1;
}

// Decode Apple IOAccelSurface mode / GL colorDepthMode into IOSurface bytesPerElement + FourCC.
// When strictWindowed is true (SetIDMode), requires kGlSurfaceModeWindowedBit (0x20) and a
// recognized depth code, matching IOGPUSurfaceMTL::set_id_mode.
inline bool decodeColorDepthMode(uint32_t mode,
                                 bool strictWindowed,
                                 uint32_t *outBpp,
                                 uint32_t *outFourcc) {
    if (!outBpp || !outFourcc) return false;
    const uint32_t cleanMode = mode & ~kGlSurfaceModeSurface2Bit;
    if (strictWindowed && (cleanMode & kGlSurfaceModeWindowedBit) == 0u) {
        return false;
    }
    const uint32_t depth = cleanMode & 0x0fu;
    switch (depth) {
        case 0x03u:
            *outBpp = 2u;
            *outFourcc = 0x35353531u; // '5551'
            return true;
        case 0x00u:
        case 0x04u:
        case 0x0au:
            *outBpp = 4u;
            *outFourcc = 0x42475241u; // 'BGRA'
            return true;
        case 0x0bu:
            *outBpp = 8u;
            *outFourcc = 0x6c363472u; // 'l64r' (RGBA16Unorm)
            return true;
        case 0x0cu:
            *outBpp = 8u;
            *outFourcc = 0x52476841u; // 'RGhA' (RGBA16Float)
            return true;
        case 0x0du:
            *outBpp = 16u;
            *outFourcc = 0x52476641u; // 'RGfA' (RGBA32Float)
            return true;
        case 0x0fu:
            *outBpp = 4u;
            *outFourcc = 0x6c313072u; // 'l10r' (RGB10A2)
            return true;
        default:
            if (strictWindowed) return false;
            *outBpp = 4u;
            *outFourcc = 0x42475241u; // 'BGRA' safe default for broker attach
            return true;
    }
}

struct SurfaceBufferLayout {
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t fourcc;
    uint32_t bytesPerRow;
    uint64_t allocSize;
};

// Compute 256B-row-aligned, 4-row-height-aligned IOSurface geometry for Adreno 840v2 / Turnip.
inline bool computeBufferLayout(uint32_t reqW,
                                uint32_t reqH,
                                uint32_t bpp,
                                uint32_t fourcc,
                                SurfaceBufferLayout *out) {
    if (!out || bpp == 0u || bpp > 16u || fourcc == 0u) return false;
    if (reqW > kGlSurfaceMaxDim || reqH > kGlSurfaceMaxDim) return false;
    const uint32_t w = reqW ? reqW : 1u;
    const uint32_t h = reqH ? reqH : 1u;
    const uint64_t rawRow = static_cast<uint64_t>(w) * static_cast<uint64_t>(bpp);
    if (rawRow == 0u || rawRow > 0xffffffffULL - 255ULL) return false;
    const uint32_t bpr = static_cast<uint32_t>((rawRow + 255ULL) & ~255ULL);
    const uint64_t alignedH = (static_cast<uint64_t>(h) + 3ULL) & ~3ULL;
    const uint64_t allocSz = static_cast<uint64_t>(bpr) * alignedH;
    if (allocSz == 0u || allocSz > (1ULL << 31)) return false;

    out->width = w;
    out->height = h;
    out->bpp = bpp;
    out->fourcc = fourcc;
    out->bytesPerRow = bpr;
    out->allocSize = allocSz;
    return true;
}

struct ParsedRegion {
    bool empty;
    uint32_t boundsW;
    uint32_t boundsH;
    uint32_t clipW;
    uint32_t clipH;
};

// Parse and bounds-check an IOAccelDeviceRegion payload (inline or IOMemoryDescriptor).
inline bool parseDeviceRegion(const void *bytes,
                              size_t len,
                              uint64_t backingAddr,
                              ParsedRegion *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (len == 0u) {
        out->empty = true;
        return true;
    }
    if (!bytes || len < sizeof(AccelDeviceRegionHdr) || len > kGlSurfaceMaxRegionBytes) {
        return false;
    }
    AccelDeviceRegionHdr hdr{};
    memcpy(&hdr, bytes, sizeof(hdr));
    const size_t tailBytes = len - sizeof(AccelDeviceRegionHdr);
    if ((tailBytes % sizeof(AccelBounds)) != 0u) return false;
    if (hdr.num_rects != static_cast<uint32_t>(tailBytes / sizeof(AccelBounds))) return false;
    if (hdr.bounds.w < 0 || hdr.bounds.h < 0) return false;
    if (static_cast<uint32_t>(hdr.bounds.w) > kGlSurfaceMaxDim ||
        static_cast<uint32_t>(hdr.bounds.h) > kGlSurfaceMaxDim) {
        return false;
    }

    const uint32_t bw = hdr.bounds.w > 0 ? static_cast<uint32_t>(hdr.bounds.w) : 1u;
    const uint32_t bh = hdr.bounds.h > 0 ? static_cast<uint32_t>(hdr.bounds.h) : 1u;
    uint32_t cw = bw;
    uint32_t ch = bh;
    if (backingAddr != 0ULL && hdr.num_rects == 1u) {
        AccelBounds r0{};
        memcpy(&r0, static_cast<const uint8_t *>(bytes) + sizeof(AccelDeviceRegionHdr), sizeof(r0));
        if (r0.w < 0 || r0.h < 0) return false;
        if (static_cast<uint32_t>(r0.w) > kGlSurfaceMaxDim ||
            static_cast<uint32_t>(r0.h) > kGlSurfaceMaxDim) {
            return false;
        }
        cw = r0.w > 0 ? static_cast<uint32_t>(r0.w) : 1u;
        ch = r0.h > 0 ? static_cast<uint32_t>(r0.h) : 1u;
    }
    out->empty = false;
    out->boundsW = bw;
    out->boundsH = bh;
    out->clipW = cw;
    out->clipH = ch;
    return true;
}

// Populate 88-byte IOAccelSurfaceInformation matching IOGPUSurfaceMTL::surface_lock_options.
inline void fillAccelSurfaceInfo(AccelSurfaceInfo *info,
                                 bool slot0Valid,
                                 bool slot1Valid,
                                 uint32_t width,
                                 uint32_t height,
                                 uint32_t mode) {
    if (!info) return;
    memset(info, 0, sizeof(*info));
    uint32_t frontIdx = kGlIdxFrontLegacy;
    uint32_t validMask = 0u;
    if (slot0Valid) {
        validMask = kGlValidMaskFront;
        frontIdx = kGlIdxFront;
    }
    if (slot1Valid) {
        validMask |= kGlValidMaskBack;
        frontIdx = kGlIdxBack;
    }
    if (frontIdx != kGlIdxFrontLegacy) {
        info->address[0] = kGlInfoMagicAddr0;
        info->address[2] = static_cast<uint64_t>(frontIdx);
        info->address[3] = static_cast<uint64_t>(validMask);
        info->rowBytes = kGlInfoMagicRowBytes;
    }
    info->width = width;
    info->height = height;
    info->pixelFormat = mode & 0x0fu;
}

} // namespace baldur_gl_surface
