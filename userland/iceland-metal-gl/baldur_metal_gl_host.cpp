// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for BaldurMetalGLHelpers.h (ASan+UBSan, C++20).
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

#include "BaldurMetalGLHelpers.h"

using namespace baldur_metal_gl;

static void testBitcodeAndGlirValidation() {
    // Raw LLVM bitcode
    const uint8_t rawBc[16] = { 'B', 'C', 0xC0, 0xDE, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    assert(validateLlvmBitcode(rawBc, sizeof(rawBc)));
    assert(!validateLlvmBitcode(rawBc, 3u));

    // Valid Darwin LLVM wrapper (magic 0x0B17C0DE, offset=20, size=8)
    uint8_t wrapped[28] = { 0xDE, 0xC0, 0x17, 0x0B, 0, 0, 0, 0, 20, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0,
                            'B', 'C', 0xC0, 0xDE, 0xAA, 0xBB, 0xCC, 0xDD };
    assert(validateLlvmBitcode(wrapped, sizeof(wrapped)));

    // Truncated wrapper rejected
    uint8_t badWrap[20] = { 0xDE, 0xC0, 0x17, 0x0B, 0, 0, 0, 0, 20, 0, 0, 0, 16, 0, 0, 0, 0, 0, 0, 0 };
    assert(!validateLlvmBitcode(badWrap, sizeof(badWrap)));

    // GLIR kind=3 header validation
    const uint32_t validKind3[7] = { 3u, 1u, 1u, 1u, 1u, 0u, 0u };
    assert(validateGlirHeader(reinterpret_cast<const uint8_t *>(validKind3), sizeof(validKind3)));

    const uint32_t badKind[7] = { 99u, 1u, 1u, 1u, 1u, 0u, 0u };
    assert(!validateGlirHeader(reinterpret_cast<const uint8_t *>(badKind), sizeof(badKind)));

    const uint32_t zeroCounts[7] = { 3u, 0u, 0u, 1u, 1u, 0u, 0u };
    assert(!validateGlirHeader(reinterpret_cast<const uint8_t *>(zeroCounts), sizeof(zeroCounts)));

    // Per-stage pluginData size thresholds
    assert(minGlCorePluginDataSize(kFnVertex) == 0x7cu);
    assert(minGlCorePluginDataSize(kFnFragment) == 0x6cu);
    assert(minGlCorePluginDataSize(kFnKernel) == 0x18u);
    assert(minGlCorePluginDataSize(99u) == 0u);
}

static void testMtlbWrapperLayout() {
    const uint8_t fakeBc[16] = { 'B', 'C', 0xC0, 0xDE, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    uint8_t fakeSha[32];
    for (uint8_t i = 0; i < 32; ++i) fakeSha[i] = static_cast<uint8_t>(0xA0u + i);

    std::vector<uint8_t> mtlb;
    assert(wrapAirBitcodeAsMtlb(fakeBc, sizeof(fakeBc), "__main", kFnFragment, fakeSha, mtlb));
    assert(mtlb.size() >= 88u + 4u + sizeof(fakeBc));
    assert(memcmp(mtlb.data(), "MTLB", 4u) == 0);
    assert(isMtlbOrFat(mtlb.data(), mtlb.size()));

    uint64_t declaredSz = 0, fnOff = 0, fnLen = 0, pubOff = 0, pubLen = 0, privOff = 0, privLen = 0, bcOff = 0, bcLen = 0;
    memcpy(&declaredSz, mtlb.data() + 16u, 8u);
    memcpy(&fnOff, mtlb.data() + 24u, 8u);
    memcpy(&fnLen, mtlb.data() + 32u, 8u);
    memcpy(&pubOff, mtlb.data() + 40u, 8u);
    memcpy(&pubLen, mtlb.data() + 48u, 8u);
    memcpy(&privOff, mtlb.data() + 56u, 8u);
    memcpy(&privLen, mtlb.data() + 64u, 8u);
    memcpy(&bcOff, mtlb.data() + 72u, 8u);
    memcpy(&bcLen, mtlb.data() + 80u, 8u);
    assert(declaredSz == mtlb.size());
    // metal2vulkan MTLB bounds: all four section offsets >= 88 and in-range.
    assert(fnOff == 88ULL);
    assert(pubOff == fnOff + 4ULL + fnLen + 4ULL && pubOff >= 88ULL && pubLen == 8ULL);
    assert(privOff == pubOff + pubLen && privOff >= 88ULL && privLen == 8ULL);
    assert(bcOff == privOff + privLen && bcOff >= 88ULL && bcLen == sizeof(fakeBc));
    assert(bcOff + bcLen == declaredSz);

    // Library-level tag list terminator right after fnOff + 4 + fnLen.
    assert(memcmp(mtlb.data() + fnOff + 4u + fnLen, "ENDT", 4u) == 0);
    // Empty public & private metadata records (\x08\x00\x00\x00ENDT), matching macOS MTLB v2.7.
    const uint8_t emptyMeta[8] = { 8u, 0u, 0u, 0u, 'E', 'N', 'D', 'T' };
    assert(memcmp(mtlb.data() + pubOff, emptyMeta, 8u) == 0);
    assert(memcmp(mtlb.data() + privOff, emptyMeta, 8u) == 0);

    uint32_t fnCount = 0;
    memcpy(&fnCount, mtlb.data() + fnOff, 4u);
    assert(fnCount == 1u);
    assert(memcmp(mtlb.data() + bcOff, fakeBc, sizeof(fakeBc)) == 0);

    // Locate HASH tag inside function record and verify exact 32-byte digest.
    bool foundHash = false;
    for (size_t i = static_cast<size_t>(fnOff + 4u); i + 38u <= static_cast<size_t>(fnOff + 4u + fnLen); ++i) {
        if (memcmp(mtlb.data() + i, "HASH", 4u) == 0) {
            uint16_t hlen = 0;
            memcpy(&hlen, mtlb.data() + i + 4u, 2u);
            assert(hlen == 32u);
            assert(memcmp(mtlb.data() + i + 6u, fakeSha, 32u) == 0);
            foundHash = true;
            break;
        }
    }
    assert(foundHash);

    // Reject bogus bitcode & unknown function type
    const uint8_t bogus[8] = { 3, 0, 0, 0, 0x58, 0, 0, 0 };
    assert(!wrapAirBitcodeAsMtlb(bogus, sizeof(bogus), "__main", kFnVertex, fakeSha, mtlb));
    assert(!wrapAirBitcodeAsMtlb(fakeBc, sizeof(fakeBc), "__main", 99u, fakeSha, mtlb));
}

static void testDrawableLayout() {
    DrawableLayout d{};
    assert(computeDrawableLayout(300u, 200u, 0x0au, d));
    assert(d.width == 300u && d.height == 200u);
    assert(d.pixelFormat == 0x42475241u && d.bytesPerElement == 4u);
    assert((d.bytesPerRow % 256u) == 0u && d.bytesPerRow == 1280u);
    assert(d.allocSize == 1280u * 200u);

    // 16-bit float 'RGhA' + 4-row padding
    assert(computeDrawableLayout(513u, 257u, 0x0bu, d));
    assert(d.pixelFormat == 0x52476841u && d.bytesPerElement == 8u);
    assert((d.bytesPerRow % 256u) == 0u && d.bytesPerRow == 4352u);
    assert(d.allocSize == 4352u * 260u);

    // Clamp > 16384 and 0 -> 1
    assert(computeDrawableLayout(16385u, 0u, 0x0au, d));
    assert(d.width == 16384u && d.height == 1u);
    assert(d.allocSize == (16384u * 4u) * 4u);
}

static void testViewportAndSelectors() {
    // OpenGL Y-flip viewport preserved, out-of-range znear/zfar clamped to [0, 1]
    double vp[6] = { 0.0, 64.0, 64.0, -64.0, -0.5, 1.5 };
    sanitizeViewport(vp);
    assert(vp[0] == 0.0 && vp[1] == 64.0 && vp[2] == 64.0 && vp[3] == -64.0);
    assert(vp[4] == 0.0 && vp[5] == 1.0);

    // NaN/Inf sanitized
    double bad[6] = { std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                      -10.0, std::numeric_limits<double>::quiet_NaN(),
                      std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity() };
    sanitizeViewport(bad);
    assert(bad[0] == 0.0 && bad[1] == 0.0 && bad[2] == 0.0 && bad[3] == 0.0 && bad[4] == 0.0 && bad[5] == 1.0);

    // Forbidden yInvert & mipmap selectors
    assert(isForbiddenRenderEncoderSelector("setColorResolveTexture:slice:depthPlane:level:yInvert:atIndex:"));
    assert(isForbiddenRenderEncoderSelector("setDepthResolveTexture:slice:depthPlane:level:yInvert:"));
    assert(isForbiddenRenderEncoderSelector("setStencilResolveTexture:slice:depthPlane:level:yInvert:"));
    assert(!isForbiddenRenderEncoderSelector("setColorResolveTexture:slice:depthPlane:level:atIndex:"));
    assert(isForbiddenMipmapSelector("generateMipmapLevel:slice:"));
    assert(!isForbiddenMipmapSelector("generateMipmapsForTexture:"));

    // MTLTextureSPI swizzleKey packing (Red=2, Green=3, Blue=4, Alpha=5 -> 0x05040302)
    assert(packTextureSwizzleKey(2u, 3u, 4u, 5u) == kDefaultIdentitySwizzleKey);
    assert(packTextureSwizzleKey(2u, 3u, 4u, 1u) == 0x01040302u);
}

static std::vector<uint8_t> buildSyntheticAirBitcodeWithMetadata(bool includeGld, bool darwinWrap) {
    using namespace baldur_metal_gl::bitcode_detail;

    // Build METADATA_BLOCK body:
    //  - DEFINE_ABBREV id=4: Literal(kMetadataName), Array(Fixed(8))
    //  - DEFINE_ABBREV id=5: Literal(kMetadataNamedNode), Array(VBR(6))
    //  - UNABBREV METADATA_NODE (code=3) x 2 (ids 0, 1)
    //  - !air.version = !{!0} (abbreviated)
    //  - optional !gld.plugin_info = !{!0, !1} (abbreviated)
    //  - optional !gld.unabbrev_extra = !{!1} (unabbreviated)
    //  - !llvm.module.flags = !{!1} (abbreviated)
    //  - END_BLOCK
    BitWriter meta;
    // Abbrev 4: Literal(4), Array, Fixed(8)
    meta.writeFixed(kDefineAbbrev, 4u);
    meta.writeVBR(3u, 5u);
    meta.writeFixed(1u, 1u); meta.writeVBR(kMetadataName, 8u);
    meta.writeFixed(0u, 1u); meta.writeFixed(3u, 3u); // Array
    meta.writeFixed(0u, 1u); meta.writeFixed(1u, 3u); meta.writeVBR(8u, 5u); // Fixed(8)

    // Abbrev 5: Literal(10), Array, VBR(6)
    meta.writeFixed(kDefineAbbrev, 4u);
    meta.writeVBR(3u, 5u);
    meta.writeFixed(1u, 1u); meta.writeVBR(kMetadataNamedNode, 8u);
    meta.writeFixed(0u, 1u); meta.writeFixed(3u, 3u); // Array
    meta.writeFixed(0u, 1u); meta.writeFixed(2u, 3u); meta.writeVBR(6u, 5u); // VBR(6)

    // Two dummy empty METADATA_NODE records (code=3, 0 ops)
    for (int i = 0; i < 2; ++i) {
        meta.writeFixed(kUnabbrevRecord, 4u);
        meta.writeVBR(3u, 6u);
        meta.writeVBR(0u, 6u);
    }

    auto emitNamedAbbrev = [&](const char *name, std::initializer_list<uint64_t> ops) {
        const size_t n = strlen(name);
        meta.writeFixed(4u, 4u);
        meta.writeVBR(n, 6u);
        for (size_t i = 0; i < n; ++i) meta.writeFixed(static_cast<uint8_t>(name[i]), 8u);
        meta.writeFixed(5u, 4u);
        meta.writeVBR(ops.size(), 6u);
        for (uint64_t op : ops) meta.writeVBR(op, 6u);
    };
    auto emitNamedUnabbrev = [&](const char *name, std::initializer_list<uint64_t> ops) {
        const size_t n = strlen(name);
        meta.writeFixed(kUnabbrevRecord, 4u);
        meta.writeVBR(kMetadataName, 6u);
        meta.writeVBR(n, 6u);
        for (size_t i = 0; i < n; ++i) meta.writeVBR(static_cast<uint8_t>(name[i]), 6u);
        meta.writeFixed(kUnabbrevRecord, 4u);
        meta.writeVBR(kMetadataNamedNode, 6u);
        meta.writeVBR(ops.size(), 6u);
        for (uint64_t op : ops) meta.writeVBR(op, 6u);
    };

    emitNamedAbbrev("air.version", { 0ULL });
    if (includeGld) {
        emitNamedAbbrev("gld.plugin_info", { 0ULL, 1ULL });
        emitNamedUnabbrev("gld.unabbrev_extra", { 1ULL });
    }
    emitNamedAbbrev("llvm.module.flags", { 1ULL });
    meta.writeFixed(kEndBlock, 4u);
    meta.align32();

    // Build MODULE_BLOCK containing METADATA_BLOCK
    BitWriter mod;
    mod.writeFixed(kEnterSubblock, 3u);
    mod.writeVBR(kMetadataBlockId, 8u);
    mod.writeVBR(4u, 4u);
    mod.align32();
    mod.writeFixed(meta.bytes.size() / 4u, 32u);
    mod.bytes.insert(mod.bytes.end(), meta.bytes.begin(), meta.bytes.end());
    mod.writeFixed(kEndBlock, 3u);
    mod.align32();

    // Top-level stream: BC\xC0\xDE + MODULE_BLOCK
    BitWriter raw;
    raw.bytes = { 'B', 'C', 0xC0u, 0xDEu };
    raw.writeFixed(kEnterSubblock, 2u);
    raw.writeVBR(kModuleBlockId, 8u);
    raw.writeVBR(3u, 4u);
    raw.align32();
    raw.writeFixed(mod.bytes.size() / 4u, 32u);
    raw.bytes.insert(raw.bytes.end(), mod.bytes.begin(), mod.bytes.end());

    if (!darwinWrap) return raw.bytes;

    std::vector<uint8_t> wrapped(20u + raw.bytes.size(), 0u);
    const uint32_t hdr[5] = { 0x0B17C0DEu, 0u, 20u, static_cast<uint32_t>(raw.bytes.size()), 0u };
    memcpy(wrapped.data(), hdr, 20u);
    memcpy(wrapped.data() + 20u, raw.bytes.data(), raw.bytes.size());
    return wrapped;
}

static void testAirMetadataAllowlistAndScrubber() {
    // Allowlist checks (verified against NativeAdrenoMetal metal2vulkan)
    assert(isAllowedAirNamedMetadata("air.version", strlen("air.version")));
    assert(isAllowedAirNamedMetadata("air.fragment", strlen("air.fragment")));
    assert(isAllowedAirNamedMetadata("air.vertex", strlen("air.vertex")));
    assert(isAllowedAirNamedMetadata("air.kernel", strlen("air.kernel")));
    assert(isAllowedAirNamedMetadata("llvm.module.flags", strlen("llvm.module.flags")));
    assert(isAllowedAirNamedMetadata("llvm.ident", strlen("llvm.ident")));
    assert(isAllowedAirNamedMetadata("llvm.dbg.cu", strlen("llvm.dbg.cu")));
    assert(!isAllowedAirNamedMetadata("gld.plugin_info", strlen("gld.plugin_info")));
    assert(!isAllowedAirNamedMetadata("gld.extra", strlen("gld.extra")));
    assert(!isAllowedAirNamedMetadata("opencl.ocl.version", strlen("opencl.ocl.version")));
    assert(!isAllowedAirNamedMetadata("", 0u));
    assert(!isAllowedAirNamedMetadata(nullptr, 5u));

    // Clean bitcode (no gld.*): 0 stripped, byte-for-byte identical
    const auto cleanRaw = buildSyntheticAirBitcodeWithMetadata(false, false);
    std::vector<uint8_t> out;
    std::vector<std::string> stripped;
    assert(scrubDisallowedAirNamedMetadata(cleanRaw.data(), cleanRaw.size(), out, &stripped) == 0u);
    assert(out == cleanRaw && stripped.empty());

    // Raw bitcode with both abbreviated & unabbreviated gld.* entries: both stripped, exact size preserved!
    const auto dirtyRaw = buildSyntheticAirBitcodeWithMetadata(true, false);
    assert(scrubDisallowedAirNamedMetadata(dirtyRaw.data(), dirtyRaw.size(), out, &stripped) == 2u);
    assert(out.size() == dirtyRaw.size());
    assert(stripped.size() == 2u && stripped[0] == "gld.plugin_info" && stripped[1] == "gld.unabbrev_extra");
    // Re-running on scrubbed output is idempotent (0 stripped, air.version & llvm.module.flags preserved)
    std::vector<uint8_t> out2;
    assert(scrubDisallowedAirNamedMetadata(out.data(), out.size(), out2, &stripped) == 0u);
    assert(out2 == out && stripped.empty());

    // Darwin 0x0B17C0DE-wrapped bitcode: scrubbed in-place with wrapper preserved
    const auto dirtyDarwin = buildSyntheticAirBitcodeWithMetadata(true, true);
    std::vector<uint8_t> wout;
    assert(scrubDisallowedAirNamedMetadata(dirtyDarwin.data(), dirtyDarwin.size(), wout, &stripped) == 2u);
    assert(wout.size() == dirtyDarwin.size());
    assert(memcmp(wout.data(), dirtyDarwin.data(), 20u) == 0);
    assert(memcmp(wout.data() + 20u, out.data(), out.size()) == 0);

    // Truncated / corrupt bitcode fails safely without crash or UB
    const uint8_t trunc[6] = { 'B', 'C', 0xC0u, 0xDEu, 0xFFu, 0xFFu };
    assert(scrubDisallowedAirNamedMetadata(trunc, sizeof(trunc), out, &stripped) == 0u);
    assert(out.size() == sizeof(trunc));
}

namespace mock_llvm {

struct Val {
    enum Kind { kInt, kStr, kNode } kind = kInt;
    uint64_t intVal = 0ULL;
    std::string strVal;
    std::vector<Val *> ops;
};

struct Named {
    std::string name;
    std::vector<Val *> ops;
};

struct Ctx {
    std::vector<Val *> owned;
    int i32TypeSentinel = 32;
    Val *makeInt(uint64_t v) {
        auto *p = new Val{ Val::kInt, v, {}, {} };
        owned.push_back(p);
        return p;
    }
    Val *makeStr(const std::string &s) {
        auto *p = new Val{ Val::kStr, 0ULL, s, {} };
        owned.push_back(p);
        return p;
    }
    Val *makeNode(std::initializer_list<Val *> list) {
        auto *p = new Val{ Val::kNode, 0ULL, {}, std::vector<Val *>(list) };
        owned.push_back(p);
        return p;
    }
    ~Ctx() {
        for (Val *p : owned) delete p;
    }
};

struct Mod {
    std::vector<Named *> named;
    ~Mod() {
        for (Named *n : named) delete n;
    }
    Named *getOrInsert(const std::string &name) {
        for (Named *n : named) {
            if (n->name == name) return n;
        }
        auto *n = new Named{ name, {} };
        named.push_back(n);
        return n;
    }
    Named *find(const char *name, size_t len) const {
        for (Named *n : named) {
            if (n->name.size() == len && memcmp(n->name.data(), name, len) == 0) return n;
        }
        return nullptr;
    }
    Named *findCStr(const char *name) const {
        return name ? find(name, strlen(name)) : nullptr;
    }
};

// Track current module for getNextNamedMD (mock single-module test harness).
static Mod *gCurMod = nullptr;

static void *getFirst(void *m) {
    gCurMod = static_cast<Mod *>(m);
    return gCurMod->named.empty() ? nullptr : gCurMod->named.front();
}
static void *getNext(void *nmd) {
    if (!gCurMod || !nmd) return nullptr;
    for (size_t i = 0u; i + 1u < gCurMod->named.size(); ++i) {
        if (gCurMod->named[i] == nmd) return gCurMod->named[i + 1u];
    }
    return nullptr;
}
static const char *getName(void *nmd, size_t *len) {
    auto *n = static_cast<Named *>(nmd);
    if (len) *len = n->name.size();
    return n->name.data();
}
static void *getNamed(void *m, const char *name, size_t len) {
    return static_cast<Mod *>(m)->find(name, len);
}
static unsigned getNamedNumOps(void *m, const char *name) {
    auto *n = static_cast<Mod *>(m)->findCStr(name);
    return n ? static_cast<unsigned>(n->ops.size()) : 0u;
}
static void getNamedOps(void *m, const char *name, void **dest) {
    auto *n = static_cast<Mod *>(m)->findCStr(name);
    if (!n || !dest) return;
    for (size_t i = 0u; i < n->ops.size(); ++i) dest[i] = n->ops[i];
}
static void addNamedOp(void *m, const char *name, void *val) {
    auto *n = static_cast<Mod *>(m)->getOrInsert(name);
    n->ops.push_back(static_cast<Val *>(val));
}
static unsigned getNodeNumOps(void *v) {
    auto *val = static_cast<Val *>(v);
    assert(val && val->kind == Val::kNode);
    return static_cast<unsigned>(val->ops.size());
}
static void getNodeOps(void *v, void **dest) {
    auto *val = static_cast<Val *>(v);
    assert(val && val->kind == Val::kNode);
    for (size_t i = 0u; i < val->ops.size(); ++i) dest[i] = val->ops[i];
}
static const char *getMDStr(void *v, unsigned *len) {
    auto *val = static_cast<Val *>(v);
    if (!val || val->kind != Val::kStr) {
        if (len) *len = 0u;
        return nullptr;
    }
    if (len) *len = static_cast<unsigned>(val->strVal.size());
    return val->strVal.data();
}
static void *isNode(void *v) {
    auto *val = static_cast<Val *>(v);
    return (val && val->kind == Val::kNode) ? v : nullptr;
}
static void *isStr(void *v) {
    auto *val = static_cast<Val *>(v);
    return (val && val->kind == Val::kStr) ? v : nullptr;
}
static void *isInt(void *v) {
    auto *val = static_cast<Val *>(v);
    return (val && val->kind == Val::kInt) ? v : nullptr;
}
static void *mkStr(void *c, const char *s, unsigned len) {
    return static_cast<Ctx *>(c)->makeStr(std::string(s, len));
}
static void *mkNode(void *c, void **vals, unsigned count) {
    auto *ctx = static_cast<Ctx *>(c);
    auto *p = new Val{ Val::kNode, 0ULL, {}, {} };
    for (unsigned i = 0u; i < count; ++i) p->ops.push_back(static_cast<Val *>(vals[i]));
    ctx->owned.push_back(p);
    return p;
}
static void *i32Ty(void *c) { return &static_cast<Ctx *>(c)->i32TypeSentinel; }
static void *mkInt(void *ty, unsigned long long n, int) {
    // Recover Ctx from sentinel pointer (only used in this mock).
    auto *ctx = reinterpret_cast<Ctx *>(
        reinterpret_cast<char *>(ty) - offsetof(Ctx, i32TypeSentinel));
    return ctx->makeInt(static_cast<uint64_t>(n));
}
static void eraseNamed(void *m, void *nmd) {
    auto *mod = static_cast<Mod *>(m);
    for (auto it = mod->named.begin(); it != mod->named.end(); ++it) {
        if (*it == nmd) {
            delete *it;
            mod->named.erase(it);
            return;
        }
    }
}

static LlvmMetadataOps makeOps() {
    LlvmMetadataOps ops{};
    ops.getFirstNamedMD = getFirst;
    ops.getNextNamedMD = getNext;
    ops.getNamedMDName = getName;
    ops.getNamedMD = getNamed;
    ops.getNamedMDNumOps = getNamedNumOps;
    ops.getNamedMDOps = getNamedOps;
    ops.addNamedMDOp = addNamedOp;
    ops.getMDNodeNumOps = getNodeNumOps;
    ops.getMDNodeOps = getNodeOps;
    ops.getMDString = getMDStr;
    ops.isAMDNode = isNode;
    ops.isAMDString = isStr;
    ops.isAConstantInt = isInt;
    ops.mdStringInContext = mkStr;
    ops.mdNodeInContext = mkNode;
    ops.int32TypeInContext = i32Ty;
    ops.constInt = mkInt;
    ops.eraseNamedMD = eraseNamed;
    return ops;
}

} // namespace mock_llvm

static void testCompileOptionsAndModuleFlagAllowlists() {
    // Exact 5-option !air.compile_options allowlist
    assert(isAllowedAirCompileOption("air.compile.fast_math_enable", 28u));
    assert(isAllowedAirCompileOption("air.compile.fast_math_disable", 29u));
    assert(isAllowedAirCompileOption("air.compile.denorms_disable", 27u));
    assert(isAllowedAirCompileOption("air.compile.framebuffer_fetch_enable", 36u));
    assert(isAllowedAirCompileOption("air.compile.framebuffer_fetch_disable", 37u));
    assert(!isAllowedAirCompileOption("air.compile.native_double_disable", 33u));
    assert(!isAllowedAirCompileOption("air.compile.denorms_enable", 26u));
    assert(!isAllowedAirCompileOption("", 0u));

    // Exact 12-key !llvm.module.flags allowlist
    assert(isAllowedAirModuleFlag("air.workaround.sampler_state_variable_length_encoding", 53u));
    assert(isAllowedAirModuleFlag("SDK Version", 11u));
    assert(isAllowedAirModuleFlag("wchar_size", 10u));
    assert(isAllowedAirModuleFlag("Dwarf Version", 13u));
    assert(isAllowedAirModuleFlag("frame-pointer", 13u));
    assert(isAllowedAirModuleFlag("Debug Info Version", 18u));
    assert(isAllowedAirModuleFlag("air.max_device_buffers", 22u));
    assert(isAllowedAirModuleFlag("air.max_constant_buffers", 24u));
    assert(isAllowedAirModuleFlag("air.max_threadgroup_buffers", 27u));
    assert(isAllowedAirModuleFlag("air.max_textures", 16u));
    assert(isAllowedAirModuleFlag("air.max_read_write_textures", 27u));
    assert(isAllowedAirModuleFlag("air.max_samplers", 16u));
    assert(!isAllowedAirModuleFlag("air.gl_mode", 11u));
    assert(!isAllowedAirModuleFlag("PIC Level", 9u));
    assert(isAirMaxLimitModuleFlag("air.max_textures", 16u));
    assert(!isAirMaxLimitModuleFlag("SDK Version", 11u));
}

static void testLiveAirModuleMetadataSanitizer() {
    mock_llvm::Ctx ctx;
    mock_llvm::Mod mod;
    const LlvmMetadataOps ops = mock_llvm::makeOps();

    // Populate a GLIR-style module reproducing BOTH Boot #9 CorelDRW failures + extra hazards:
    //  - !gld.plugin_info (disallowed module-level named metadata)
    //  - !air.language_version = !{!{!"GLSL", i32 4, i32 1, i32 0}} (BadValue -> Metal 2.4.0)
    //  - !air.version = !{!{i32 2, i32 7, i32 0}} (already valid -> preserved)
    //  - !air.compile_options with native_double_disable + conflicting fast_math_disable
    //  - !llvm.module.flags with unknown key + duplicate air.max_textures
    mod.getOrInsert("gld.plugin_info")->ops.push_back(ctx.makeNode({ ctx.makeInt(1) }));
    mod.getOrInsert("air.language_version")->ops.push_back(
        ctx.makeNode({ ctx.makeStr("GLSL"), ctx.makeInt(4), ctx.makeInt(1), ctx.makeInt(0) }));
    mod.getOrInsert("air.version")->ops.push_back(
        ctx.makeNode({ ctx.makeInt(2), ctx.makeInt(7), ctx.makeInt(0) }));
    {
        auto *co = mod.getOrInsert("air.compile_options");
        co->ops.push_back(ctx.makeNode({ ctx.makeStr("air.compile.fast_math_enable") }));
        co->ops.push_back(ctx.makeNode({ ctx.makeStr("air.compile.native_double_disable") }));
        co->ops.push_back(ctx.makeNode({ ctx.makeStr("air.compile.fast_math_disable") }));
        co->ops.push_back(ctx.makeNode({ ctx.makeStr("air.compile.denorms_disable") }));
    }
    {
        auto *mf = mod.getOrInsert("llvm.module.flags");
        mf->ops.push_back(ctx.makeNode({ ctx.makeInt(1), ctx.makeStr("air.max_textures"), ctx.makeInt(128) }));
        mf->ops.push_back(ctx.makeNode({ ctx.makeInt(1), ctx.makeStr("PIC Level"), ctx.makeInt(2) }));
        mf->ops.push_back(ctx.makeNode({ ctx.makeInt(1), ctx.makeStr("air.max_textures"), ctx.makeInt(64) }));
        mf->ops.push_back(ctx.makeNode({ ctx.makeInt(1), ctx.makeStr("wchar_size"), ctx.makeInt(4) }));
    }

    AirSanitizeStats stats{};
    sanitizeAirModuleMetadata(ops, &ctx, &mod, &stats);
    assert(stats.anyChange());
    assert(stats.erasedNamed.size() == 1u && stats.erasedNamed[0] == "gld.plugin_info");
    assert(stats.normalizedLangVer && stats.origLangVer == "GLSL");
    assert(!stats.normalizedAirVer);
    assert(stats.droppedCompileOpts.size() == 2u);
    assert(stats.droppedCompileOpts[0] == "air.compile.native_double_disable");
    assert(stats.droppedCompileOpts[1] == "air.compile.fast_math_disable");
    assert(stats.droppedModuleFlags.size() == 2u);
    assert(stats.droppedModuleFlags[0] == "PIC Level");
    assert(stats.droppedModuleFlags[1] == "air.max_textures");

    // Verify resulting module structure:
    assert(mod.findCStr("gld.plugin_info") == nullptr);
    auto *lv = mod.findCStr("air.language_version");
    assert(lv && lv->ops.size() == 1u && lv->ops[0]->ops.size() == 4u);
    assert(lv->ops[0]->ops[0]->strVal == "Metal");
    assert(lv->ops[0]->ops[1]->intVal == 2u && lv->ops[0]->ops[2]->intVal == 4u && lv->ops[0]->ops[3]->intVal == 0u);
    auto *co = mod.findCStr("air.compile_options");
    assert(co && co->ops.size() == 2u);
    assert(co->ops[0]->ops[0]->strVal == "air.compile.fast_math_enable");
    assert(co->ops[1]->ops[0]->strVal == "air.compile.denorms_disable");
    auto *mf = mod.findCStr("llvm.module.flags");
    assert(mf && mf->ops.size() == 2u);
    assert(mf->ops[0]->ops[1]->strVal == "air.max_textures");
    assert(mf->ops[1]->ops[1]->strVal == "wchar_size");

    // Running a second time is strictly idempotent (zero changes).
    AirSanitizeStats stats2{};
    sanitizeAirModuleMetadata(ops, &ctx, &mod, &stats2);
    assert(!stats2.anyChange());

    // Dropping ALL compile options cleanly removes !air.compile_options completely.
    {
        mock_llvm::Mod mod2;
        mod2.getOrInsert("air.compile_options")->ops.push_back(
            ctx.makeNode({ ctx.makeStr("air.compile.native_double_disable") }));
        AirSanitizeStats s{};
        sanitizeAirModuleMetadata(ops, &ctx, &mod2, &s);
        assert(mod2.findCStr("air.compile_options") == nullptr);
        assert(s.normalizedLangVer && s.origLangVer == "<missing>");
        assert(s.normalizedAirVer);
    }
}

static void testExtractIrMetadataSnippet() {
    const char *ir =
        "; ModuleID = 'glir'\n"
        "target datalayout = \"e-p:64:64:64\"\n"
        "target triple = \"air64-apple-macosx15.0.0\"\n"
        "\n"
        "define void @__main() {\n"
        "entry:\n"
        "  ret void\n"
        "}\n"
        "!air.version = !{!0}\n"
        "!air.language_version = !{!1}\n"
        "!0 = !{i32 2, i32 7, i32 0}\n"
        "!1 = !{!\"Metal\", i32 2, i32 4, i32 0}\n";
    const std::string snip = extractAirIrMetadataSnippet(ir, 1024u);
    assert(snip.find("target triple") != std::string::npos);
    assert(snip.find("define void @__main()") != std::string::npos);
    assert(snip.find("!air.language_version") != std::string::npos);
    assert(snip.find("ret void") == std::string::npos);
    assert(snip.find("ModuleID") == std::string::npos);

    const std::string trunc = extractAirIrMetadataSnippet(ir, 40u);
    assert(trunc.size() <= 40u);
    assert(trunc.size() >= 3u && trunc.substr(trunc.size() - 3u) == "...");
}

int main() {
    testBitcodeAndGlirValidation();
    testMtlbWrapperLayout();
    testDrawableLayout();
    testViewportAndSelectors();
    testAirMetadataAllowlistAndScrubber();
    testCompileOptionsAndModuleFlagAllowlists();
    testLiveAirModuleMetadataSanitizer();
    testExtractIrMetadataSnippet();
    std::printf("PASS: baldur_metal_gl_host (MTLB v2.7, GLIR framing, AIR metadata sanitizer/scrubber, drawable 256B/4row, Y-flip viewport, yInvert gate)\n");
    return 0;
}
