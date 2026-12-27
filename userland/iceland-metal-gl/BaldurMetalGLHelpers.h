// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable C++17 helpers for BaldurMetalGL (OpenGL-over-Metal AppleMetalOpenGLRenderer
// compatibility shim for NativeAdrenoMetal on Lenovo Legion Tab Y700 5th Gen / SM8850).
// Kept free of Apple-only headers so every framing, MTLB-wrapping, drawable-geometry,
// viewport-sanitization, and selector-filter rule is host-testable under ASan+UBSan.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace baldur_metal_gl {

static constexpr size_t kMaxAirBitcodeBytes = 64u << 20;
static constexpr uint32_t kMaxDrawableDim = 16384u;

// Matches Metal's MTLFunctionType enum values.
enum FunctionType : uint32_t {
    kFnVertex = 1u,
    kFnFragment = 2u,
    kFnKernel = 3u,
};

inline bool isMtlbOrFat(const uint8_t *bytes, size_t len) {
    if (!bytes || len < 4u) return false;
    if (memcmp(bytes, "MTLB", 4u) == 0) return true;
    // Universal / Mach-O fat magic (big-endian 0xCAFEBABE / 0xBEBAFECA / 0xCAFEBABF).
    uint32_t magic = 0u;
    memcpy(&magic, bytes, 4u);
    return magic == 0xBEBAFECAu || magic == 0xCAFEBABEu ||
           magic == 0xBFBAFECAu || magic == 0xCAFEBABFu;
}

inline bool validateLlvmBitcode(const uint8_t *bytes, size_t len) {
    if (!bytes || len < 4u || len > kMaxAirBitcodeBytes) return false;
    // Raw LLVM bitcode: 'B', 'C', 0xC0, 0xDE.
    if (bytes[0] == 'B' && bytes[1] == 'C' && bytes[2] == 0xC0u && bytes[3] == 0xDEu) {
        return true;
    }
    // Darwin LLVM bitcode wrapper: magic 0x0B17C0DE (little-endian: DE C0 17 0B), 20-byte header.
    uint32_t magic = 0u;
    memcpy(&magic, bytes, 4u);
    if (magic == 0x0B17C0DEu) {
        if (len < 20u) return false;
        uint32_t innerOff = 0u, innerLen = 0u;
        memcpy(&innerOff, bytes + 8u, 4u);
        memcpy(&innerLen, bytes + 12u, 4u);
        if (innerOff < 20u || innerLen < 4u) return false;
        if (innerOff > len || innerLen > len - innerOff) return false;
        const uint8_t *inner = bytes + innerOff;
        return inner[0] == 'B' && inner[1] == 'C' && inner[2] == 0xC0u && inner[3] == 0xDEu;
    }
    return false;
}

inline bool mtlbFunctionType(uint32_t fnType, uint8_t *outType) {
    if (!outType) return false;
    switch (fnType) {
        case kFnVertex:   *outType = 0u; return true;
        case kFnFragment: *outType = 1u; return true;
        case kFnKernel:   *outType = 2u; return true;
        default:          return false;
    }
}

// Minimum GLCoreIR (bitcodeType == 1) pluginData lengths matching Apple's libGLDPlugin
// GLDVertexShader / GLDFragmentShader / GLDComputeShader constructors (real sizes are
// 128B/132B VS, 116B FS, 32B Compute).
inline size_t minGlCorePluginDataSize(uint32_t fnType) {
    switch (fnType) {
        case kFnVertex:   return 0x7cu;
        case kFnFragment: return 0x6cu;
        case kFnKernel:   return 0x18u;
        default:          return 0u;
    }
}

inline bool validateGlirHeader(const uint8_t *bytes, size_t len) {
    if (!bytes || len < 4u || len > kMaxAirBitcodeBytes) return false;
    uint32_t kind = 0u;
    memcpy(&kind, bytes, 4u);
    if (kind == 0u) {
        return len >= 8u && validateLlvmBitcode(bytes + 4u, len - 4u);
    }
    if (kind == 1u || kind == 2u || kind == 4u) {
        return len >= 16u;
    }
    if (kind == 3u) {
        if (len < 28u) return false;
        int32_t numOps = 0, c1 = 0, c2 = 0, c3 = 0;
        memcpy(&numOps, bytes + 4u, 4u);
        memcpy(&c1, bytes + 8u, 4u);
        memcpy(&c2, bytes + 12u, 4u);
        memcpy(&c3, bytes + 16u, 4u);
        static constexpr int32_t kMaxGlCoreCount = 1 << 20;
        return numOps >= 0 && numOps <= kMaxGlCoreCount &&
               c1 >= 1 && c1 <= kMaxGlCoreCount &&
               c2 >= 1 && c2 <= kMaxGlCoreCount &&
               c3 >= 1 && c3 <= kMaxGlCoreCount;
    }
    if (kind == 0x0B17C0DEu) {
        return validateLlvmBitcode(bytes, len);
    }
    return false;
}

// Wrap validated AIR LLVM bitcode into a standard single-function macOS MTLB v2.7 container
// accepted by NativeAdrenoMetal's newLibraryWithData:error: (metal2vulkan MTLB parser).
inline bool wrapAirBitcodeAsMtlb(const uint8_t *bcBytes,
                                 size_t bcLen,
                                 const char *fnName,
                                 uint32_t fnType,
                                 const uint8_t bcSha256[32],
                                 std::vector<uint8_t> &out) {
    out.clear();
    if (!validateLlvmBitcode(bcBytes, bcLen) || !bcSha256) return false;
    uint8_t mtype = 0u;
    if (!mtlbFunctionType(fnType, &mtype)) return false;
    const char *name = (fnName && fnName[0] != '\0') ? fnName : "__main";
    const size_t nameLen = strnlen(name, 65535u);
    if (nameLen == 0u || nameLen >= 65535u) return false;

    auto pushLe16 = [](std::vector<uint8_t> &v, uint16_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
    };
    auto pushLe32 = [](std::vector<uint8_t> &v, uint32_t x) {
        for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>((x >> (i * 8)) & 0xFFu));
    };
    auto pushLe64 = [](std::vector<uint8_t> &v, uint64_t x) {
        for (int i = 0; i < 8; ++i) v.push_back(static_cast<uint8_t>((x >> (i * 8)) & 0xFFu));
    };
    auto pushTag = [&](std::vector<uint8_t> &v, const char tag[4], const void *payload, uint16_t plen) {
        v.insert(v.end(), reinterpret_cast<const uint8_t *>(tag), reinterpret_cast<const uint8_t *>(tag) + 4);
        pushLe16(v, plen);
        if (plen > 0u && payload) {
            const auto *p = static_cast<const uint8_t *>(payload);
            v.insert(v.end(), p, p + plen);
        }
    };

    std::vector<uint8_t> rec;
    rec.reserve(128u + nameLen);
    pushLe32(rec, 0u); // record size placeholder
    {
        std::vector<uint8_t> nameBuf(reinterpret_cast<const uint8_t *>(name),
                                     reinterpret_cast<const uint8_t *>(name) + nameLen);
        nameBuf.push_back(0u);
        pushTag(rec, "NAME", nameBuf.data(), static_cast<uint16_t>(nameBuf.size()));
    }
    pushTag(rec, "TYPE", &mtype, 1u);
    pushTag(rec, "HASH", bcSha256, 32u);
    {
        uint8_t mdsz[8];
        const uint64_t sz64 = static_cast<uint64_t>(bcLen);
        memcpy(mdsz, &sz64, 8u);
        pushTag(rec, "MDSZ", mdsz, 8u);
    }
    {
        uint8_t offt[24] = {};
        pushTag(rec, "OFFT", offt, 24u);
    }
    {
        const uint16_t vers[4] = { 2u, 6u, 3u, 1u };
        pushTag(rec, "VERS", vers, 8u);
    }
    rec.insert(rec.end(), reinterpret_cast<const uint8_t *>("ENDT"),
               reinterpret_cast<const uint8_t *>("ENDT") + 4);
    const uint32_t recSize = static_cast<uint32_t>(rec.size());
    memcpy(rec.data(), &recSize, 4u);

    const uint64_t fnSecOff = 88ULL;
    const uint64_t fnSecLen = static_cast<uint64_t>(recSize);
    // Library-level tag list immediately follows fnSecOff + 4 + fnSecLen (terminated by "ENDT").
    const uint64_t libTagsEnd = fnSecOff + 4ULL + fnSecLen + 4ULL;
    // Empty per-function public & private metadata records (\x08\x00\x00\x00ENDT), matching macOS
    // MTLB v2.7 layout and satisfying metal2vulkan's section bounds checks (all offsets >= 88).
    const uint64_t pubSecOff = libTagsEnd;
    const uint64_t pubSecLen = 8ULL;
    const uint64_t privSecOff = pubSecOff + pubSecLen;
    const uint64_t privSecLen = 8ULL;
    const uint64_t bcSecOff = privSecOff + privSecLen;
    const uint64_t bcSecLen = static_cast<uint64_t>(bcLen);
    if (bcSecOff > std::numeric_limits<uint64_t>::max() - bcSecLen) return false;
    const uint64_t totalSize = bcSecOff + bcSecLen;
    if (totalSize > kMaxAirBitcodeBytes) return false;

    out.reserve(static_cast<size_t>(totalSize));
    out.insert(out.end(), reinterpret_cast<const uint8_t *>("MTLB"),
               reinterpret_cast<const uint8_t *>("MTLB") + 4);
    pushLe16(out, 0x8001u); // macOS platform
    pushLe16(out, 2u);      // version_major
    pushLe16(out, 7u);      // version_minor
    out.push_back(0u);      // file_type
    out.push_back(0x81u);   // os_id
    pushLe16(out, 15u);     // os_major
    pushLe16(out, 0u);      // os_minor
    pushLe64(out, totalSize);
    pushLe64(out, fnSecOff);
    pushLe64(out, fnSecLen);
    pushLe64(out, pubSecOff);
    pushLe64(out, pubSecLen);
    pushLe64(out, privSecOff);
    pushLe64(out, privSecLen);
    pushLe64(out, bcSecOff);
    pushLe64(out, bcSecLen);
    pushLe32(out, 1u); // function count
    out.insert(out.end(), rec.begin(), rec.end());
    // Empty library-level tag list terminator.
    out.insert(out.end(), reinterpret_cast<const uint8_t *>("ENDT"),
               reinterpret_cast<const uint8_t *>("ENDT") + 4);
    // Empty public metadata record (\x08\x00\x00\x00ENDT).
    pushLe32(out, 8u);
    out.insert(out.end(), reinterpret_cast<const uint8_t *>("ENDT"),
               reinterpret_cast<const uint8_t *>("ENDT") + 4);
    // Empty private metadata record (\x08\x00\x00\x00ENDT).
    pushLe32(out, 8u);
    out.insert(out.end(), reinterpret_cast<const uint8_t *>("ENDT"),
               reinterpret_cast<const uint8_t *>("ENDT") + 4);
    out.insert(out.end(), bcBytes, bcBytes + bcLen);
    return true;
}

struct DrawableLayout {
    uint32_t width = 1u;
    uint32_t height = 1u;
    uint32_t pixelFormat = 0x42475241u; // 'BGRA'
    uint32_t bytesPerElement = 4u;
    size_t bytesPerRow = 256u;
    size_t allocSize = 1024u;
};

inline bool computeDrawableLayout(uint32_t reqWidth,
                                  uint32_t reqHeight,
                                  uint32_t colorDepthMode,
                                  DrawableLayout &out) {
    uint32_t w = reqWidth ? reqWidth : 1u;
    uint32_t h = reqHeight ? reqHeight : 1u;
    if (w > kMaxDrawableDim) w = kMaxDrawableDim;
    if (h > kMaxDrawableDim) h = kMaxDrawableDim;

    uint32_t fmt = 0x42475241u; // 'BGRA'
    uint32_t bpp = 4u;
    if (colorDepthMode == 0x0bu || colorDepthMode == 0x0cu) {
        fmt = 0x52476841u; // 'RGhA' (RGBA16Float)
        bpp = 8u;
    } else if (colorDepthMode == 0x0du) {
        fmt = 0x52476641u; // 'RGfA' (RGBA32Float)
        bpp = 16u;
    } else if (colorDepthMode == 0x0fu) {
        fmt = 0x5231306bu; // 'R10k' (RGB10A2)
        bpp = 4u;
    }

    const size_t rawRow = static_cast<size_t>(w) * static_cast<size_t>(bpp);
    if (rawRow == 0u || rawRow > std::numeric_limits<size_t>::max() - 255u) return false;
    const size_t bpr = (rawRow + 255u) & ~static_cast<size_t>(255u);
    const size_t alignedH = (static_cast<size_t>(h) + 3u) & ~static_cast<size_t>(3u);
    if (alignedH == 0u || bpr > std::numeric_limits<size_t>::max() / alignedH) return false;

    out.width = w;
    out.height = h;
    out.pixelFormat = fmt;
    out.bytesPerElement = bpp;
    out.bytesPerRow = bpr;
    out.allocSize = bpr * alignedH;
    return true;
}

// Sanitize a Metal viewport for NativeAdrenoMetal (metal2vulkan):
// - Preserves negative height (OpenGL Y-flip via VK_KHR_maintenance1) and 0x0 unused slots.
// - Clamps znear/zfar into [0.0, 1.0] (metal2vulkan validates 0 <= z <= 1).
// - Replaces NaN/Inf with safe finite defaults.
inline void sanitizeViewport(double vp[6]) {
    if (!vp) return;
    if (!std::isfinite(vp[0])) vp[0] = 0.0;
    if (!std::isfinite(vp[1])) vp[1] = 0.0;
    if (!std::isfinite(vp[2]) || vp[2] < 0.0) vp[2] = 0.0;
    if (!std::isfinite(vp[3])) vp[3] = 0.0;
    if (!std::isfinite(vp[4])) vp[4] = 0.0;
    if (!std::isfinite(vp[5])) vp[5] = 1.0;
    if (vp[4] < 0.0) vp[4] = 0.0;
    if (vp[4] > 1.0) vp[4] = 1.0;
    if (vp[5] < 0.0) vp[5] = 0.0;
    if (vp[5] > 1.0) vp[5] = 1.0;
}

// AppleMetalOpenGLRenderer must NOT see yInvert resolve SPIs on the render encoder so it
// keeps its shader-blit fallback instead of emitting AGX-only hardware Y-invert resolves.
inline bool isForbiddenRenderEncoderSelector(const char *selName) {
    if (!selName) return false;
    return strcmp(selName, "setColorResolveTexture:slice:depthPlane:level:yInvert:atIndex:") == 0 ||
           strcmp(selName, "setDepthResolveTexture:slice:depthPlane:level:yInvert:") == 0 ||
           strcmp(selName, "setStencilResolveTexture:slice:depthPlane:level:yInvert:") == 0;
}

// AppleMetalOpenGLRenderer must NOT see generateMipmapLevel:slice: on textures or blit encoders.
inline bool isForbiddenMipmapSelector(const char *selName) {
    if (!selName) return false;
    return strcmp(selName, "generateMipmapLevel:slice:") == 0;
}

// Pack MTLTextureSwizzleChannels (R, G, B, A enum bytes) into Apple's MTLTextureSPI swizzleKey.
// Default identity swizzle {Red=2, Green=3, Blue=4, Alpha=5} packs to 0x05040302.
inline uint32_t packTextureSwizzleKey(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8u) |
           (static_cast<uint32_t>(b) << 16u) |
           (static_cast<uint32_t>(a) << 24u);
}

static constexpr uint32_t kDefaultIdentitySwizzleKey = 0x05040302u;

// Module-level named metadata allowlist verified against NativeAdrenoMetal (metal2vulkan AIR parser).
// Any other module-level named metadata (e.g. libGLDPlugin's `!gld.plugin_info`) triggers
// `Translation { InvalidInput(Abi(UnknownKey), Metadata { entry: Some(...) }) }` and must be stripped.
inline bool isAllowedAirNamedMetadata(const char *name, size_t len) {
    if (!name || len == 0u) return false;
    static constexpr const char *kAllowed[] = {
        "air.version",
        "air.language_version",
        "air.compile_options",
        "air.function_constants",
        "air.kernel",
        "air.vertex",
        "air.fragment",
        "air.object",
        "air.mesh",
        "air.visible",
        "air.sampler_states",
        "air.sampler_state",
        "air.global_bindings",
        "air.global_binding",
        "air.visible_function_references",
        "air.visible_function_reference",
        "air.source_file_name",
        "air.static_init",
        "air.fc_initializer",
        "air.signature",
        "air.stitching_type",
        "air.stitching_info",
        "air.stitching_argument",
        "llvm.module.flags",
        "llvm.ident",
        "llvm.dbg.cu",
        "llvm.commandline",
        "llvm_utils.workingdir",
        "llvm_utils.sources",
    };
    for (const char *ok : kAllowed) {
        if (strlen(ok) == len && memcmp(name, ok, len) == 0) {
            return true;
        }
    }
    return false;
}

// `!air.compile_options` option string allowlist verified against NativeAdrenoMetal
// (metal2vulkan AIR parser 0x815340..0x815bc0). Any other string (notably libGLDPlugin's
// `"air.compile.native_double_disable"`) triggers `Abi(UnknownKey)` and must be filtered.
inline bool isAllowedAirCompileOption(const char *opt, size_t len) {
    if (!opt || len == 0u) return false;
    static constexpr const char *kAllowed[] = {
        "air.compile.fast_math_enable",
        "air.compile.fast_math_disable",
        "air.compile.denorms_disable",
        "air.compile.framebuffer_fetch_enable",
        "air.compile.framebuffer_fetch_disable",
    };
    for (const char *ok : kAllowed) {
        if (strlen(ok) == len && memcmp(opt, ok, len) == 0) {
            return true;
        }
    }
    return false;
}

// `!llvm.module.flags` key allowlist verified against NativeAdrenoMetal
// (metal2vulkan AIR parser 0x814144..0x814dc0). Unknown keys trigger `Abi(UnknownKey)`.
inline bool isAllowedAirModuleFlag(const char *key, size_t len) {
    if (!key || len == 0u) return false;
    static constexpr const char *kAllowed[] = {
        "air.workaround.sampler_state_variable_length_encoding",
        "SDK Version",
        "wchar_size",
        "Dwarf Version",
        "frame-pointer",
        "Debug Info Version",
        "air.max_device_buffers",
        "air.max_constant_buffers",
        "air.max_threadgroup_buffers",
        "air.max_textures",
        "air.max_read_write_textures",
        "air.max_samplers",
    };
    for (const char *ok : kAllowed) {
        if (strlen(ok) == len && memcmp(key, ok, len) == 0) {
            return true;
        }
    }
    return false;
}

// The 6 `air.max_*` resource-limit flags require an integer value and cannot be duplicated.
inline bool isAirMaxLimitModuleFlag(const char *key, size_t len) {
    if (!key || len == 0u) return false;
    static constexpr const char *kLimits[] = {
        "air.max_device_buffers",
        "air.max_constant_buffers",
        "air.max_threadgroup_buffers",
        "air.max_textures",
        "air.max_read_write_textures",
        "air.max_samplers",
    };
    for (const char *lim : kLimits) {
        if (strlen(lim) == len && memcmp(key, lim, len) == 0) {
            return true;
        }
    }
    return false;
}

// Function-pointer facade over LLVM C API + NamedMDNode erasure so live-module AIR metadata
// sanitization can run identically against Apple's GPUCompiler libLLVM.dylib on macOS and
// against real libLLVM / mock harnesses in host tests.
struct LlvmMetadataOps {
    void *(*getFirstNamedMD)(void *mod) = nullptr;
    void *(*getNextNamedMD)(void *nmd) = nullptr;
    const char *(*getNamedMDName)(void *nmd, size_t *nameLen) = nullptr;
    void *(*getNamedMD)(void *mod, const char *name, size_t nameLen) = nullptr;
    unsigned (*getNamedMDNumOps)(void *mod, const char *name) = nullptr;
    void (*getNamedMDOps)(void *mod, const char *name, void **dest) = nullptr;
    void (*addNamedMDOp)(void *mod, const char *name, void *val) = nullptr;
    unsigned (*getMDNodeNumOps)(void *val) = nullptr;
    void (*getMDNodeOps)(void *val, void **dest) = nullptr;
    const char *(*getMDString)(void *val, unsigned *len) = nullptr;
    void *(*isAMDNode)(void *val) = nullptr;
    void *(*isAMDString)(void *val) = nullptr;
    void *(*isAConstantInt)(void *val) = nullptr;
    void *(*mdStringInContext)(void *ctx, const char *str, unsigned slen) = nullptr;
    void *(*mdNodeInContext)(void *ctx, void **vals, unsigned count) = nullptr;
    void *(*int32TypeInContext)(void *ctx) = nullptr;
    void *(*constInt)(void *intTy, unsigned long long n, int signExtend) = nullptr;
    void (*eraseNamedMD)(void *mod, void *nmd) = nullptr;
    void (*nmdEraseFromParent)(void *nmd) = nullptr;

    bool canEraseNamed() const {
        return getFirstNamedMD && getNextNamedMD && getNamedMDName &&
               (eraseNamedMD || nmdEraseFromParent);
    }
    bool canSanitizeContents() const {
        return canEraseNamed() && getNamedMD && getNamedMDNumOps && getNamedMDOps &&
               addNamedMDOp && getMDNodeNumOps && getMDNodeOps && getMDString &&
               isAConstantInt && mdStringInContext && mdNodeInContext &&
               int32TypeInContext && constInt;
    }
};

struct AirSanitizeStats {
    std::vector<std::string> erasedNamed;
    bool normalizedLangVer = false;
    std::string origLangVer;
    bool normalizedAirVer = false;
    std::vector<std::string> droppedCompileOpts;
    std::vector<std::string> droppedModuleFlags;

    bool anyChange() const {
        return !erasedNamed.empty() || normalizedLangVer || normalizedAirVer ||
               !droppedCompileOpts.empty() || !droppedModuleFlags.empty();
    }
};

// Sanitize a live llvm::Module in-place before bitcode serialization so NativeAdrenoMetal's
// metal2vulkan AIR parser accepts GLIR-generated shaders without Abi(UnknownKey) / Abi(BadValue):
//   1. Erase any module-level NamedMDNode outside `isAllowedAirNamedMetadata()` (e.g. !gld.plugin_info).
//   2. Ensure `!air.language_version` is `!{!{!"Metal", i32 2, i32 4, i32 0}}` when missing or non-Metal.
//   3. Ensure `!air.version` is a single 3-integer MDNode (defaulting to `!{!{i32 2, i32 7, i32 0}}`).
//   4. Filter `!air.compile_options` to the 5 allowed options (dropping e.g. `native_double_disable`
//      and deduplicating/resolving mutually exclusive enable+disable pairs).
//   5. Filter `!llvm.module.flags` to the 12 allowed keys (and deduplicate `air.max_*` / workaround flags).
inline void sanitizeAirModuleMetadata(const LlvmMetadataOps &ops,
                                      void *ctx,
                                      void *mod,
                                      AirSanitizeStats *outStats = nullptr) {
    if (outStats) *outStats = AirSanitizeStats{};
    if (!mod || !ops.canEraseNamed()) return;

    auto eraseNmd = [&](void *nmd) {
        if (!nmd) return;
        if (ops.eraseNamedMD) {
            ops.eraseNamedMD(mod, nmd);
        } else if (ops.nmdEraseFromParent) {
            ops.nmdEraseFromParent(nmd);
        }
    };

    // 1. Strip unsupported module-level NamedMDNodes (e.g. !gld.plugin_info).
    {
        void *nmd = ops.getFirstNamedMD(mod);
        while (nmd != nullptr) {
            void *next = ops.getNextNamedMD(nmd);
            size_t nlen = 0u;
            const char *nstr = ops.getNamedMDName(nmd, &nlen);
            if (nstr && nlen > 0u && !isAllowedAirNamedMetadata(nstr, nlen)) {
                if (outStats) outStats->erasedNamed.emplace_back(nstr, nlen);
                eraseNmd(nmd);
            }
            nmd = next;
        }
    }

    if (!ctx || !ops.canSanitizeContents()) return;

    auto isNode = [&](void *v) -> bool {
        return v != nullptr && (!ops.isAMDNode || ops.isAMDNode(v) != nullptr);
    };
    auto getStr = [&](void *v, unsigned &lenOut) -> const char * {
        lenOut = 0u;
        if (!v) return nullptr;
        if (ops.isAMDString && !ops.isAMDString(v)) return nullptr;
        return ops.getMDString(v, &lenOut);
    };
    auto isInt = [&](void *v) -> bool {
        return v != nullptr && ops.isAConstantInt(v) != nullptr;
    };

    // 2. Normalize `!air.language_version` -> `!{!{!"Metal", i32 2, i32 4, i32 0}}`.
    {
        static constexpr const char kName[] = "air.language_version";
        void *nmd = ops.getNamedMD(mod, kName, sizeof(kName) - 1u);
        bool valid = false;
        std::string origTag = "<missing>";
        if (nmd != nullptr) {
            const unsigned nOps = ops.getNamedMDNumOps(mod, kName);
            origTag = "<arity:" + std::to_string(nOps) + ">";
            if (nOps == 1u) {
                void *op0 = nullptr;
                ops.getNamedMDOps(mod, kName, &op0);
                if (isNode(op0)) {
                    const unsigned innerN = ops.getMDNodeNumOps(op0);
                    if (innerN == 4u) {
                        void *elems[4] = {};
                        ops.getMDNodeOps(op0, elems);
                        unsigned slen = 0u;
                        const char *s = getStr(elems[0], slen);
                        if (s) origTag.assign(s, slen);
                        if (s && slen == 5u && memcmp(s, "Metal", 5u) == 0 &&
                            isInt(elems[1]) && isInt(elems[2]) && isInt(elems[3])) {
                            valid = true;
                        }
                    } else {
                        origTag = "<inner:" + std::to_string(innerN) + ">";
                        if (innerN > 0u && innerN <= 16u) {
                            std::vector<void *> tmp(innerN, nullptr);
                            ops.getMDNodeOps(op0, tmp.data());
                            unsigned slen = 0u;
                            if (const char *s = getStr(tmp[0], slen)) {
                                origTag.assign(s, slen);
                                origTag += "/n=" + std::to_string(innerN);
                            }
                        }
                    }
                }
            }
        }
        if (!valid) {
            if (nmd != nullptr) eraseNmd(nmd);
            void *i32Ty = ops.int32TypeInContext(ctx);
            void *vals[4] = {
                ops.mdStringInContext(ctx, "Metal", 5u),
                i32Ty ? ops.constInt(i32Ty, 2ULL, 0) : nullptr,
                i32Ty ? ops.constInt(i32Ty, 4ULL, 0) : nullptr,
                i32Ty ? ops.constInt(i32Ty, 0ULL, 0) : nullptr,
            };
            if (vals[0] && vals[1] && vals[2] && vals[3]) {
                if (void *node = ops.mdNodeInContext(ctx, vals, 4u)) {
                    ops.addNamedMDOp(mod, kName, node);
                }
            }
            if (outStats) {
                outStats->normalizedLangVer = true;
                outStats->origLangVer = std::move(origTag);
            }
        }
    }

    // 3. Normalize `!air.version` -> `!{!{i32 2, i32 7, i32 0}}` if missing or malformed.
    {
        static constexpr const char kName[] = "air.version";
        void *nmd = ops.getNamedMD(mod, kName, sizeof(kName) - 1u);
        bool valid = false;
        if (nmd != nullptr && ops.getNamedMDNumOps(mod, kName) == 1u) {
            void *op0 = nullptr;
            ops.getNamedMDOps(mod, kName, &op0);
            if (isNode(op0) && ops.getMDNodeNumOps(op0) == 3u) {
                void *elems[3] = {};
                ops.getMDNodeOps(op0, elems);
                if (isInt(elems[0]) && isInt(elems[1]) && isInt(elems[2])) {
                    valid = true;
                }
            }
        }
        if (!valid) {
            if (nmd != nullptr) eraseNmd(nmd);
            void *i32Ty = ops.int32TypeInContext(ctx);
            void *vals[3] = {
                i32Ty ? ops.constInt(i32Ty, 2ULL, 0) : nullptr,
                i32Ty ? ops.constInt(i32Ty, 7ULL, 0) : nullptr,
                i32Ty ? ops.constInt(i32Ty, 0ULL, 0) : nullptr,
            };
            if (vals[0] && vals[1] && vals[2]) {
                if (void *node = ops.mdNodeInContext(ctx, vals, 3u)) {
                    ops.addNamedMDOp(mod, kName, node);
                }
            }
            if (outStats) outStats->normalizedAirVer = true;
        }
    }

    // 4. Filter `!air.compile_options` to metal2vulkan's 5-option allowlist (dedup & non-conflicting).
    {
        static constexpr const char kName[] = "air.compile_options";
        if (void *nmd = ops.getNamedMD(mod, kName, sizeof(kName) - 1u)) {
            const unsigned nOps = ops.getNamedMDNumOps(mod, kName);
            std::vector<void *> rawOps(nOps, nullptr);
            if (nOps > 0u) ops.getNamedMDOps(mod, kName, rawOps.data());

            std::vector<void *> kept;
            kept.reserve(nOps);
            bool modified = false;
            bool seenFastMath = false;
            bool seenFbFetch = false;
            bool seenDenorms = false;

            for (void *op : rawOps) {
                bool ok = false;
                std::string label = "<malformed>";
                if (isNode(op) && ops.getMDNodeNumOps(op) == 1u) {
                    void *inner = nullptr;
                    ops.getMDNodeOps(op, &inner);
                    unsigned slen = 0u;
                    const char *s = getStr(inner, slen);
                    if (s && slen > 0u) {
                        label.assign(s, slen);
                        if (isAllowedAirCompileOption(s, slen)) {
                            const bool isFastMath =
                                (slen == 28u && memcmp(s, "air.compile.fast_math_enable", 28u) == 0) ||
                                (slen == 29u && memcmp(s, "air.compile.fast_math_disable", 29u) == 0);
                            const bool isFbFetch =
                                (slen == 36u && memcmp(s, "air.compile.framebuffer_fetch_enable", 36u) == 0) ||
                                (slen == 37u && memcmp(s, "air.compile.framebuffer_fetch_disable", 37u) == 0);
                            const bool isDenorms =
                                (slen == 27u && memcmp(s, "air.compile.denorms_disable", 27u) == 0);
                            if (isFastMath) {
                                if (!seenFastMath) { seenFastMath = true; ok = true; }
                            } else if (isFbFetch) {
                                if (!seenFbFetch) { seenFbFetch = true; ok = true; }
                            } else if (isDenorms) {
                                if (!seenDenorms) { seenDenorms = true; ok = true; }
                            }
                        }
                    }
                }
                if (ok) {
                    kept.push_back(op);
                } else {
                    modified = true;
                    if (outStats) outStats->droppedCompileOpts.push_back(std::move(label));
                }
            }
            if (modified) {
                eraseNmd(nmd);
                for (void *op : kept) {
                    ops.addNamedMDOp(mod, kName, op);
                }
            }
        }
    }

    // 5. Filter `!llvm.module.flags` to metal2vulkan's 12-key allowlist (dedup limits/workarounds).
    {
        static constexpr const char kName[] = "llvm.module.flags";
        if (void *nmd = ops.getNamedMD(mod, kName, sizeof(kName) - 1u)) {
            const unsigned nOps = ops.getNamedMDNumOps(mod, kName);
            std::vector<void *> rawOps(nOps, nullptr);
            if (nOps > 0u) ops.getNamedMDOps(mod, kName, rawOps.data());

            std::vector<void *> kept;
            kept.reserve(nOps);
            std::vector<std::string> seenUniqueKeys;
            bool modified = false;

            for (void *op : rawOps) {
                bool ok = false;
                std::string label = "<malformed>";
                if (isNode(op) && ops.getMDNodeNumOps(op) == 3u) {
                    void *elems[3] = {};
                    ops.getMDNodeOps(op, elems);
                    unsigned klen = 0u;
                    const char *k = getStr(elems[1], klen);
                    if (k && klen > 0u) {
                        label.assign(k, klen);
                        if (isInt(elems[0]) && isAllowedAirModuleFlag(k, klen)) {
                            const bool isLimit = isAirMaxLimitModuleFlag(k, klen);
                            const bool isWorkaround =
                                (klen == 53u &&
                                 memcmp(k, "air.workaround.sampler_state_variable_length_encoding", 53u) == 0);
                            bool dup = false;
                            if (isLimit || isWorkaround) {
                                for (const auto &prev : seenUniqueKeys) {
                                    if (prev.size() == klen && memcmp(prev.data(), k, klen) == 0) {
                                        dup = true;
                                        break;
                                    }
                                }
                            }
                            if (!dup && (!isLimit || isInt(elems[2]))) {
                                if (isLimit || isWorkaround) {
                                    seenUniqueKeys.emplace_back(k, klen);
                                }
                                ok = true;
                            }
                        }
                    }
                }
                if (ok) {
                    kept.push_back(op);
                } else {
                    modified = true;
                    if (outStats) outStats->droppedModuleFlags.push_back(std::move(label));
                }
            }
            if (modified) {
                eraseNmd(nmd);
                for (void *op : kept) {
                    ops.addNamedMDOp(mod, kName, op);
                }
            }
        }
    }
}

// Extract a compact, os_log-friendly summary of target/define/metadata lines from printed LLVM IR
// (capped at maxBytes) so any failing GLIR shader logs its exact AIR metadata without dumping bodies.
inline std::string extractAirIrMetadataSnippet(const char *irText, size_t maxBytes = 1536u) {
    if (!irText || maxBytes == 0u) return {};
    std::string out;
    out.reserve(maxBytes < 512u ? maxBytes : 512u);
    const char *p = irText;
    while (*p != '\0') {
        const char *eol = strchr(p, '\n');
        const size_t lineLen = eol ? static_cast<size_t>(eol - p) : strlen(p);
        const bool keep =
            (lineLen >= 7u && memcmp(p, "target ", 7u) == 0) ||
            (lineLen >= 7u && memcmp(p, "define ", 7u) == 0) ||
            (lineLen >= 1u && p[0] == '!');
        if (keep) {
            const size_t need = (out.empty() ? 0u : 1u) + lineLen;
            if (out.size() + need > maxBytes) {
                if (maxBytes >= 3u) {
                    const size_t room = (maxBytes - 3u > out.size()) ? (maxBytes - 3u - out.size()) : 0u;
                    if (room > 1u && !out.empty()) {
                        out.push_back('\n');
                        out.append(p, room - 1u);
                    } else if (room > 0u && out.empty()) {
                        out.append(p, room);
                    }
                    out.append("...");
                }
                break;
            }
            if (!out.empty()) out.push_back('\n');
            out.append(p, lineLen);
        }
        if (!eol) break;
        p = eol + 1;
    }
    return out;
}

namespace bitcode_detail {

static constexpr uint32_t kEndBlock = 0u;
static constexpr uint32_t kEnterSubblock = 1u;
static constexpr uint32_t kDefineAbbrev = 2u;
static constexpr uint32_t kUnabbrevRecord = 3u;

static constexpr uint32_t kBlockInfoId = 0u;
static constexpr uint32_t kModuleBlockId = 8u;
static constexpr uint32_t kMetadataBlockId = 15u;
static constexpr uint32_t kBlockInfoSetBid = 1u;

static constexpr uint64_t kMetadataName = 4ULL;
static constexpr uint64_t kMetadataNamedNode = 10ULL;

struct BitReader {
    const uint8_t *data = nullptr;
    size_t byteLen = 0u;
    size_t bitPos = 0u;

    bool hasBits(size_t n) const {
        return n <= byteLen * 8u && bitPos <= byteLen * 8u - n;
    }
    bool eof() const {
        return bitPos >= byteLen * 8u;
    }
    bool readFixed(unsigned width, uint64_t &out) {
        out = 0ULL;
        if (width == 0u || width > 64u || !hasBits(width)) return false;
        uint64_t val = 0ULL;
        unsigned shift = 0u;
        unsigned rem = width;
        while (rem > 0u) {
            const size_t byteIdx = bitPos >> 3u;
            const unsigned bitOff = static_cast<unsigned>(bitPos & 7u);
            const unsigned take = (rem < (8u - bitOff)) ? rem : (8u - bitOff);
            const uint64_t mask = (1ULL << take) - 1ULL;
            val |= ((static_cast<uint64_t>(data[byteIdx]) >> bitOff) & mask) << shift;
            bitPos += take;
            shift += take;
            rem -= take;
        }
        out = val;
        return true;
    }
    bool readVBR(unsigned width, uint64_t &out) {
        out = 0ULL;
        if (width < 2u || width > 32u) return false;
        const uint64_t contBit = 1ULL << (width - 1u);
        const uint64_t valMask = contBit - 1ULL;
        uint64_t acc = 0ULL;
        unsigned shift = 0u;
        for (unsigned iter = 0u; iter < 16u; ++iter) {
            uint64_t chunk = 0ULL;
            if (!readFixed(width, chunk)) return false;
            if (shift < 64u) {
                acc |= (chunk & valMask) << shift;
            }
            if ((chunk & contBit) == 0ULL) {
                out = acc;
                return true;
            }
            shift += (width - 1u);
        }
        return false;
    }
    bool align32() {
        const size_t rem = bitPos & 31u;
        if (rem != 0u) {
            const size_t pad = 32u - rem;
            if (!hasBits(pad)) return false;
            bitPos += pad;
        }
        return true;
    }
};

struct BitWriter {
    std::vector<uint8_t> bytes;
    uint8_t curByte = 0u;
    unsigned curBits = 0u;

    size_t totalBits() const {
        return bytes.size() * 8u + curBits;
    }
    void writeFixed(uint64_t val, unsigned width) {
        unsigned rem = width;
        while (rem > 0u) {
            const unsigned space = 8u - curBits;
            const unsigned take = (rem < space) ? rem : space;
            const uint8_t mask = static_cast<uint8_t>((1u << take) - 1u);
            curByte |= static_cast<uint8_t>((static_cast<uint8_t>(val) & mask) << curBits);
            val >>= take;
            curBits += take;
            rem -= take;
            if (curBits == 8u) {
                bytes.push_back(curByte);
                curByte = 0u;
                curBits = 0u;
            }
        }
    }
    void writeVBR(uint64_t val, unsigned width) {
        const uint64_t valMask = (1ULL << (width - 1u)) - 1ULL;
        const uint64_t contBit = 1ULL << (width - 1u);
        for (;;) {
            uint64_t chunk = val & valMask;
            val >>= (width - 1u);
            if (val != 0ULL) {
                writeFixed(chunk | contBit, width);
            } else {
                writeFixed(chunk, width);
                break;
            }
        }
    }
    void align32() {
        if (curBits != 0u) {
            bytes.push_back(curByte);
            curByte = 0u;
            curBits = 0u;
        }
        while ((bytes.size() & 3u) != 0u) {
            bytes.push_back(0u);
        }
    }
    void copyBitsFrom(const BitReader &src, size_t startBit, size_t endBit) {
        BitReader r = src;
        r.bitPos = startBit;
        size_t rem = endBit - startBit;
        while (rem > 0u) {
            const unsigned take = (rem >= 32u) ? 32u : static_cast<unsigned>(rem);
            uint64_t v = 0ULL;
            (void)r.readFixed(take, v);
            writeFixed(v, take);
            rem -= take;
        }
    }
};

struct AbbrevOp {
    enum Kind : uint8_t { kLiteral = 0, kFixed = 1, kVBR = 2, kArray = 3, kChar6 = 4, kBlob = 5 };
    Kind kind = kLiteral;
    uint64_t data = 0ULL; // literal value or bit width
};

struct Abbrev {
    std::vector<AbbrevOp> ops;
    bool hasBlob = false;
};

inline uint8_t decodeChar6(uint64_t v) {
    static constexpr char kTable[65] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._";
    return static_cast<uint8_t>(kTable[v & 63u]);
}

inline bool parseDefineAbbrev(BitReader &r, Abbrev &out) {
    out.ops.clear();
    out.hasBlob = false;
    uint64_t numOps = 0ULL;
    if (!r.readVBR(5u, numOps) || numOps == 0ULL || numOps > 1024ULL) return false;
    out.ops.reserve(static_cast<size_t>(numOps));
    for (uint64_t i = 0ULL; i < numOps; ++i) {
        uint64_t isLit = 0ULL;
        if (!r.readFixed(1u, isLit)) return false;
        AbbrevOp op{};
        if (isLit != 0ULL) {
            op.kind = AbbrevOp::kLiteral;
            if (!r.readVBR(8u, op.data)) return false;
        } else {
            uint64_t enc = 0ULL;
            if (!r.readFixed(3u, enc)) return false;
            switch (enc) {
                case 1ULL:
                    op.kind = AbbrevOp::kFixed;
                    if (!r.readVBR(5u, op.data) || op.data > 64ULL) return false;
                    break;
                case 2ULL:
                    op.kind = AbbrevOp::kVBR;
                    if (!r.readVBR(5u, op.data) || op.data < 2ULL || op.data > 32ULL) return false;
                    break;
                case 3ULL:
                    op.kind = AbbrevOp::kArray;
                    break;
                case 4ULL:
                    op.kind = AbbrevOp::kChar6;
                    break;
                case 5ULL:
                    op.kind = AbbrevOp::kBlob;
                    out.hasBlob = true;
                    break;
                default:
                    return false;
            }
        }
        out.ops.push_back(op);
    }
    return true;
}

inline bool readAbbrevScalar(BitReader &r, const AbbrevOp &op, uint64_t &val) {
    switch (op.kind) {
        case AbbrevOp::kLiteral:
            val = op.data;
            return true;
        case AbbrevOp::kFixed:
            if (op.data == 0ULL) {
                val = 0ULL;
                return true;
            }
            return r.readFixed(static_cast<unsigned>(op.data), val);
        case AbbrevOp::kVBR:
            return r.readVBR(static_cast<unsigned>(op.data), val);
        case AbbrevOp::kChar6: {
            uint64_t raw = 0ULL;
            if (!r.readFixed(6u, raw)) return false;
            val = decodeChar6(raw);
            return true;
        }
        default:
            return false;
    }
}

inline bool decodeAbbrevRecord(BitReader &r,
                               const Abbrev &ab,
                               std::vector<uint64_t> &vals,
                               const uint8_t **blobPtr,
                               size_t *blobLen) {
    vals.clear();
    if (blobPtr) *blobPtr = nullptr;
    if (blobLen) *blobLen = 0u;
    for (size_t i = 0u; i < ab.ops.size(); ++i) {
        const AbbrevOp &op = ab.ops[i];
        if (op.kind == AbbrevOp::kArray) {
            if (i + 1u >= ab.ops.size()) return false;
            const AbbrevOp &elemOp = ab.ops[++i];
            uint64_t count = 0ULL;
            if (!r.readVBR(6u, count) || count > (1ULL << 22)) return false;
            for (uint64_t k = 0ULL; k < count; ++k) {
                uint64_t v = 0ULL;
                if (!readAbbrevScalar(r, elemOp, v)) return false;
                vals.push_back(v);
            }
        } else if (op.kind == AbbrevOp::kBlob) {
            uint64_t count = 0ULL;
            if (!r.readVBR(6u, count) || count > r.byteLen) return false;
            if (!r.align32()) return false;
            const size_t byteOff = r.bitPos >> 3u;
            if (byteOff > r.byteLen || count > r.byteLen - byteOff) return false;
            if (blobPtr) *blobPtr = r.data + byteOff;
            if (blobLen) *blobLen = static_cast<size_t>(count);
            r.bitPos += static_cast<size_t>(count) * 8u;
            if (!r.align32()) return false;
        } else {
            uint64_t v = 0ULL;
            if (!readAbbrevScalar(r, op, v)) return false;
            vals.push_back(v);
        }
    }
    return !vals.empty();
}

inline bool writeAbbrevRecordWithBlob(BitWriter &w,
                                      uint32_t abbrevId,
                                      unsigned abbrevWidth,
                                      const Abbrev &ab,
                                      const std::vector<uint64_t> &vals,
                                      const uint8_t *blobPtr,
                                      size_t blobLen) {
    w.writeFixed(abbrevId, abbrevWidth);
    size_t vi = 0u;
    for (size_t i = 0u; i < ab.ops.size(); ++i) {
        const AbbrevOp &op = ab.ops[i];
        if (op.kind == AbbrevOp::kLiteral) {
            if (vi >= vals.size()) return false;
            ++vi;
        } else if (op.kind == AbbrevOp::kFixed) {
            if (vi >= vals.size()) return false;
            if (op.data > 0ULL) w.writeFixed(vals[vi], static_cast<unsigned>(op.data));
            ++vi;
        } else if (op.kind == AbbrevOp::kVBR) {
            if (vi >= vals.size()) return false;
            w.writeVBR(vals[vi], static_cast<unsigned>(op.data));
            ++vi;
        } else if (op.kind == AbbrevOp::kBlob) {
            w.writeVBR(static_cast<uint64_t>(blobLen), 6u);
            w.align32();
            if (blobLen > 0u && blobPtr) {
                w.bytes.insert(w.bytes.end(), blobPtr, blobPtr + blobLen);
            }
            w.align32();
        } else {
            return false;
        }
    }
    return true;
}

inline bool parseBlockInfo(BitReader &r,
                           unsigned abbrevWidth,
                           std::unordered_map<uint32_t, std::vector<Abbrev>> &blockInfo) {
    uint32_t curBid = 0xffffffffu;
    while (!r.eof()) {
        uint64_t id = 0ULL;
        if (!r.readFixed(abbrevWidth, id)) return false;
        if (id == kEndBlock) {
            return r.align32();
        } else if (id == kEnterSubblock) {
            uint64_t bid = 0ULL, subW = 0ULL, words = 0ULL;
            if (!r.readVBR(8u, bid) || !r.readVBR(4u, subW) || !r.align32() || !r.readFixed(32u, words)) return false;
            if (!r.hasBits(static_cast<size_t>(words) * 32u)) return false;
            r.bitPos += static_cast<size_t>(words) * 32u;
        } else if (id == kDefineAbbrev) {
            Abbrev ab{};
            if (!parseDefineAbbrev(r, ab)) return false;
            if (curBid != 0xffffffffu) {
                blockInfo[curBid].push_back(std::move(ab));
            }
        } else if (id == kUnabbrevRecord) {
            uint64_t code = 0ULL, numOps = 0ULL;
            if (!r.readVBR(6u, code) || !r.readVBR(6u, numOps) || numOps > (1ULL << 20)) return false;
            uint64_t firstOp = 0ULL;
            for (uint64_t i = 0ULL; i < numOps; ++i) {
                uint64_t v = 0ULL;
                if (!r.readVBR(6u, v)) return false;
                if (i == 0ULL) firstOp = v;
            }
            if (code == kBlockInfoSetBid && numOps >= 1ULL) {
                curBid = static_cast<uint32_t>(firstOp);
            }
        } else {
            return false;
        }
    }
    return false;
}

inline bool scrubMetadataBlockInPlace(uint8_t *metaBody,
                                      size_t metaBodyBytes,
                                      unsigned abbrevWidth,
                                      const std::vector<Abbrev> &globalAbbrevs,
                                      std::vector<std::string> *strippedNames,
                                      size_t &droppedOut) {
    droppedOut = 0u;
    if (abbrevWidth < 2u || abbrevWidth > 18u || (metaBodyBytes & 3u) != 0u) return false;
    BitReader mr{ metaBody, metaBodyBytes, 0u };
    BitWriter mw;
    mw.bytes.reserve(metaBodyBytes);

    std::vector<Abbrev> abbrevs = globalAbbrevs;
    bool dropPendingNamedNode = false;
    bool sawEndBlock = false;
    std::vector<uint64_t> vals;

    while (!mr.eof()) {
        const size_t recStart = mr.bitPos;
        uint64_t id = 0ULL;
        if (!mr.readFixed(abbrevWidth, id)) return false;
        if (id == kEndBlock) {
            if (!mr.align32()) return false;
            sawEndBlock = true;
            break;
        }
        if (id == kEnterSubblock) {
            return false;
        }
        if (id == kDefineAbbrev) {
            Abbrev ab{};
            if (!parseDefineAbbrev(mr, ab)) return false;
            abbrevs.push_back(std::move(ab));
            mw.copyBitsFrom(mr, recStart, mr.bitPos);
            continue;
        }
        if (id == kUnabbrevRecord) {
            uint64_t code = 0ULL, numOps = 0ULL;
            if (!mr.readVBR(6u, code) || !mr.readVBR(6u, numOps) || numOps > (1ULL << 20)) return false;
            vals.clear();
            vals.reserve(static_cast<size_t>(numOps));
            for (uint64_t i = 0ULL; i < numOps; ++i) {
                uint64_t v = 0ULL;
                if (!mr.readVBR(6u, v)) return false;
                vals.push_back(v);
            }
            if (code == kMetadataName) {
                std::string name;
                name.reserve(vals.size());
                for (uint64_t ch : vals) name.push_back(static_cast<char>(ch & 0xffu));
                if (!isAllowedAirNamedMetadata(name.data(), name.size())) {
                    dropPendingNamedNode = true;
                    ++droppedOut;
                    if (strippedNames) strippedNames->push_back(std::move(name));
                    continue;
                }
                dropPendingNamedNode = false;
            } else if (code == kMetadataNamedNode && dropPendingNamedNode) {
                dropPendingNamedNode = false;
                continue;
            } else {
                dropPendingNamedNode = false;
            }
            mw.copyBitsFrom(mr, recStart, mr.bitPos);
            continue;
        }
        const size_t abIdx = static_cast<size_t>(id - 4ULL);
        if (abIdx >= abbrevs.size()) return false;
        const Abbrev &ab = abbrevs[abIdx];
        const uint8_t *blobPtr = nullptr;
        size_t blobLen = 0u;
        if (!decodeAbbrevRecord(mr, ab, vals, &blobPtr, &blobLen)) return false;
        const uint64_t code = vals[0];
        if (code == kMetadataName) {
            std::string name;
            if (blobPtr && blobLen > 0u) {
                name.assign(reinterpret_cast<const char *>(blobPtr), blobLen);
            } else {
                name.reserve(vals.size() > 1u ? vals.size() - 1u : 0u);
                for (size_t i = 1u; i < vals.size(); ++i) {
                    name.push_back(static_cast<char>(vals[i] & 0xffu));
                }
            }
            if (!isAllowedAirNamedMetadata(name.data(), name.size())) {
                dropPendingNamedNode = true;
                ++droppedOut;
                if (strippedNames) strippedNames->push_back(std::move(name));
                continue;
            }
            dropPendingNamedNode = false;
        } else if (code == kMetadataNamedNode && dropPendingNamedNode) {
            dropPendingNamedNode = false;
            continue;
        } else {
            dropPendingNamedNode = false;
        }
        if (ab.hasBlob) {
            if (!writeAbbrevRecordWithBlob(mw, static_cast<uint32_t>(id), abbrevWidth, ab, vals, blobPtr, blobLen)) {
                return false;
            }
        } else {
            mw.copyBitsFrom(mr, recStart, mr.bitPos);
        }
    }

    if (!sawEndBlock || droppedOut == 0u) {
        return sawEndBlock;
    }

    // Pad with valid unused scalar-leading DEFINE_ABBREV records (each <= 255 ops, usually just 1)
    // so METADATA_BLOCK preserves its exact 32-bit word count (zero offset shift for VSTOFFSET/SYMTAB).
    const size_t targetBits = metaBodyBytes * 8u;
    if (mw.totalBits() + abbrevWidth > targetBits) {
        return false;
    }
    auto vbr5Bits = [](size_t v) -> size_t {
        size_t bits = 5u;
        v >>= 4u;
        while (v != 0u) {
            bits += 5u;
            v >>= 4u;
        }
        return bits;
    };
    while (targetBits - (mw.totalBits() + abbrevWidth) >= 32u) {
        const size_t deficit = targetBits - (mw.totalBits() + abbrevWidth);
        size_t bestK = 0u;
        for (size_t k = 1u; k <= 255u; ++k) {
            const size_t sz = static_cast<size_t>(abbrevWidth) + vbr5Bits(k) + 9u * k;
            if (sz <= deficit) {
                bestK = k;
            } else {
                break;
            }
        }
        if (bestK == 0u) return false;
        mw.writeFixed(kDefineAbbrev, abbrevWidth);
        mw.writeVBR(static_cast<uint64_t>(bestK), 5u);
        mw.writeFixed(1ULL, 1u);
        mw.writeVBR(kMetadataName, 8u); // valid scalar code for op 0
        for (size_t i = 1u; i < bestK; ++i) {
            mw.writeFixed(1ULL, 1u);
            mw.writeVBR(0ULL, 8u);
        }
    }
    mw.writeFixed(kEndBlock, abbrevWidth);
    mw.align32();
    if (mw.bytes.size() != metaBodyBytes) {
        return false;
    }
    memcpy(metaBody, mw.bytes.data(), metaBodyBytes);
    return true;
}

inline bool scrubRawBitcodeBuffer(uint8_t *buf,
                                  size_t len,
                                  std::vector<std::string> *strippedNames,
                                  size_t &totalDropped) {
    totalDropped = 0u;
    if (!buf || len < 8u || buf[0] != 'B' || buf[1] != 'C' || buf[2] != 0xC0u || buf[3] != 0xDEu) {
        return false;
    }
    BitReader r{ buf, len, 32u };
    std::unordered_map<uint32_t, std::vector<Abbrev>> blockInfo;

    while (!r.eof()) {
        uint64_t id = 0ULL;
        if (!r.readFixed(2u, id)) break;
        if (id != kEnterSubblock) {
            return false;
        }
        uint64_t bid = 0ULL, subW = 0ULL, words = 0ULL;
        if (!r.readVBR(8u, bid) || !r.readVBR(4u, subW) || !r.align32() || !r.readFixed(32u, words)) {
            return false;
        }
        const size_t bodyOff = r.bitPos >> 3u;
        const size_t bodyBytes = static_cast<size_t>(words) * 4u;
        if (bodyOff > len || bodyBytes > len - bodyOff) return false;

        if (bid == kBlockInfoId) {
            BitReader br{ buf + bodyOff, bodyBytes, 0u };
            if (!parseBlockInfo(br, static_cast<unsigned>(subW), blockInfo)) return false;
        } else if (bid == kModuleBlockId) {
            BitReader mr{ buf + bodyOff, bodyBytes, 0u };
            std::vector<Abbrev> modAbbrevs = blockInfo[kModuleBlockId];
            std::vector<uint64_t> tmpVals;
            while (!mr.eof()) {
                uint64_t mid = 0ULL;
                if (!mr.readFixed(static_cast<unsigned>(subW), mid)) return false;
                if (mid == kEndBlock) {
                    if (!mr.align32()) return false;
                    break;
                } else if (mid == kEnterSubblock) {
                    uint64_t sbid = 0ULL, ssubW = 0ULL, swords = 0ULL;
                    if (!mr.readVBR(8u, sbid) || !mr.readVBR(4u, ssubW) || !mr.align32() || !mr.readFixed(32u, swords)) {
                        return false;
                    }
                    const size_t sOff = mr.bitPos >> 3u;
                    const size_t sBytes = static_cast<size_t>(swords) * 4u;
                    if (sOff > bodyBytes || sBytes > bodyBytes - sOff) return false;
                    if (sbid == kBlockInfoId) {
                        const size_t prevModAbbrevs = blockInfo[kModuleBlockId].size();
                        BitReader br{ buf + bodyOff + sOff, sBytes, 0u };
                        if (!parseBlockInfo(br, static_cast<unsigned>(ssubW), blockInfo)) return false;
                        const auto &biMod = blockInfo[kModuleBlockId];
                        if (biMod.size() > prevModAbbrevs) {
                            modAbbrevs.insert(modAbbrevs.end(),
                                              biMod.begin() + static_cast<ptrdiff_t>(prevModAbbrevs),
                                              biMod.end());
                        }
                    } else if (sbid == kMetadataBlockId) {
                        size_t dropped = 0u;
                        if (!scrubMetadataBlockInPlace(buf + bodyOff + sOff, sBytes,
                                                       static_cast<unsigned>(ssubW),
                                                       blockInfo[kMetadataBlockId],
                                                       strippedNames, dropped)) {
                            return false;
                        }
                        totalDropped += dropped;
                    }
                    mr.bitPos += sBytes * 8u;
                } else if (mid == kDefineAbbrev) {
                    Abbrev ab{};
                    if (!parseDefineAbbrev(mr, ab)) return false;
                    modAbbrevs.push_back(std::move(ab));
                } else if (mid == kUnabbrevRecord) {
                    uint64_t code = 0ULL, numOps = 0ULL;
                    if (!mr.readVBR(6u, code) || !mr.readVBR(6u, numOps) || numOps > (1ULL << 20)) return false;
                    for (uint64_t i = 0ULL; i < numOps; ++i) {
                        uint64_t v = 0ULL;
                        if (!mr.readVBR(6u, v)) return false;
                    }
                } else {
                    const size_t abIdx = static_cast<size_t>(mid - 4ULL);
                    if (abIdx >= modAbbrevs.size()) return false;
                    if (!decodeAbbrevRecord(mr, modAbbrevs[abIdx], tmpVals, nullptr, nullptr)) return false;
                }
            }
        }
        r.bitPos = (bodyOff + bodyBytes) * 8u;
    }
    return true;
}

} // namespace bitcode_detail

// Scrub any module-level named metadata entries outside NativeAdrenoMetal's AIR allowlist
// (notably libGLDPlugin's `!gld.plugin_info`) in-place without shifting block lengths or offsets.
// Supports both raw `BC\xC0\xDE` bitcode and Darwin `0x0B17C0DE`-wrapped bitcode.
// Returns the number of disallowed named metadata entries stripped (0 if none or on fallback).
inline size_t scrubDisallowedAirNamedMetadata(const uint8_t *bcBytes,
                                              size_t bcLen,
                                              std::vector<uint8_t> &out,
                                              std::vector<std::string> *strippedNames = nullptr) {
    out.clear();
    if (strippedNames) strippedNames->clear();
    if (!validateLlvmBitcode(bcBytes, bcLen)) return 0u;
    out.assign(bcBytes, bcBytes + bcLen);

    size_t innerOff = 0u;
    size_t innerLen = bcLen;
    uint32_t magic = 0u;
    memcpy(&magic, bcBytes, 4u);
    if (magic == 0x0B17C0DEu) {
        uint32_t off32 = 0u, len32 = 0u;
        memcpy(&off32, bcBytes + 8u, 4u);
        memcpy(&len32, bcBytes + 12u, 4u);
        innerOff = off32;
        innerLen = len32;
    }

    size_t dropped = 0u;
    std::vector<std::string> localNames;
    if (!bitcode_detail::scrubRawBitcodeBuffer(out.data() + innerOff, innerLen, &localNames, dropped)) {
        // On any unexpected bitstream layout, keep original bitcode untouched.
        out.assign(bcBytes, bcBytes + bcLen);
        return 0u;
    }
    if (strippedNames) *strippedNames = std::move(localNames);
    return dropped;
}

} // namespace baldur_metal_gl
