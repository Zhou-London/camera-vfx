#include "blit.h"
#include "../capture/timecode.h"
#include <cmath>

namespace cameravfx {

namespace {

const char* kBlitPS = R"(
cbuffer Constants : register(b0) {
    float4 dstRect;
    uint inPq; uint outPq; float whiteNits; uint timecode;
    uint tcValue; uint marker; uint markerOn; uint loading;
    float2 dstSize; float loadDim; float loadProgress;
    float loadTime; uint tcBlocks; float tcBandFrac; uint overlayOn;
    float4 spotRect;
    uint spotOn; float spotDim; float2 pad;
};
Texture2D<float4> Src : register(t0);
SamplerState LinearClamp : register(s0);

static const float kMarkerSizeFrac = 0.08;
static const float kSdrDisplayGamma = 2.2;

float3 Gamma22ToLinear(float3 c) { return pow(max(c, 0), kSdrDisplayGamma); }
float3 PqEncode(float3 nits) {
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    float3 y = pow(saturate(nits / 10000.0), m1);
    return pow((c1 + c2 * y) / (1 + c3 * y), m2);
}
float3 PqDecode(float3 e) {
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    float3 p = pow(saturate(e), 1.0 / m2);
    return 10000.0 * pow(max(p - c1, 0) / (c2 - c3 * p), 1.0 / m1);
}
static const float3x3 Rec709To2020 = {
    0.6274040, 0.3292820, 0.0433136,
    0.0690970, 0.9195400, 0.0113612,
    0.0163916, 0.0880132, 0.8955950 };
static const float3x3 Rec2020To709 = {
     1.6604910, -0.5876411, -0.0728499,
    -0.1245505,  1.1328999, -0.0083494,
    -0.0181508, -0.1005789,  1.1187297 };

float4 OutSdr(float3 c) {
    if (outPq) return float4(PqEncode(mul(Rec709To2020, Gamma22ToLinear(c) * whiteNits)), 1);
    return float4(c, 1);
}

float3 PqToSdr(float3 c) {
    float3 relative = mul(Rec2020To709, PqDecode(c)) / whiteNits;
    return pow(saturate(relative), 1.0 / kSdrDisplayGamma);
}

static const uint kGlyphRows = 7;
static const uint kGlyphColumns = 5;
static const uint kLoadingGlyphs = 7;
static const uint kGlyphs[kLoadingGlyphs * kGlyphRows] = {
    16, 16, 16, 16, 16, 16, 31,
    14, 17, 17, 17, 17, 17, 14,
    14, 17, 17, 31, 17, 17, 17,
    30, 17, 17, 17, 17, 17, 30,
    14, 4, 4, 4, 4, 4, 14,
    17, 25, 21, 19, 17, 17, 17,
    14, 17, 16, 23, 17, 17, 15 };

float4 Loading(float2 p) {
    float3 c = 0;
    if (loadDim > 0 && p.x >= dstRect.x && p.y >= dstRect.y && p.x < dstRect.z && p.y < dstRect.w) {
        float2 uv = (p - dstRect.xy) / (dstRect.zw - dstRect.xy);
        c = Src.SampleLevel(LinearClamp, uv, 0).rgb * loadDim;
    }
    const float fontPixel = max(2.0, floor(dstSize.y / 200.0));
    const float textColumns = kLoadingGlyphs * (kGlyphColumns + 1) - 1;
    const float2 origin = floor(dstSize * 0.5 - float2(textColumns * fontPixel * 0.5, 6.0 * fontPixel));
    float2 q = (p - origin) / fontPixel;
    if (q.x >= 0 && q.x < textColumns && q.y >= 0 && q.y < kGlyphRows) {
        int glyph = (int)q.x / (kGlyphColumns + 1), column = (int)q.x % (kGlyphColumns + 1), row = (int)q.y;
        if (column < kGlyphColumns && ((kGlyphs[glyph * kGlyphRows + row] >> (kGlyphColumns - 1 - column)) & 1)) return OutSdr(0.92.xxx);
    }
    if (q.x >= 0 && q.x < textColumns && q.y >= 10 && q.y < 11) {
        float x = q.x / textColumns, a, b;
        if (loadProgress >= 0) { a = 0; b = saturate(loadProgress); }
        else { a = frac(loadTime * 0.7) * 1.35 - 0.35; b = a + 0.35; }
        bool fill = x >= a && x < b;
        return OutSdr(fill ? float3(0.85, 0.47, 0.34) : 0.25.xxx);
    }
    return OutSdr(c);
}

float TimecodeLevel(float x) {
    int block = (int)(x / dstSize.x * tcBlocks);
    if (block <= 0) return 1;
    if (block >= (int)tcBlocks - 1) return 0;
    return (tcValue >> (tcBlocks - 2 - block)) & 1;
}

float4 Picture(float2 p) {
    if (loading != 0) return Loading(p);
    if (timecode != 0 && p.y < dstSize.y * tcBandFrac) return OutSdr(TimecodeLevel(p.x).xxx);
    if (marker != 0 && p.x < dstSize.y * kMarkerSizeFrac && p.y > dstSize.y * (1 - kMarkerSizeFrac)) return OutSdr(markerOn ? 1.0.xxx : 0.0.xxx);
    if (p.x < dstRect.x || p.y < dstRect.y || p.x >= dstRect.z || p.y >= dstRect.w) return float4(0, 0, 0, 1);
    float2 uv = (p - dstRect.xy) / (dstRect.zw - dstRect.xy);
    float3 c = Src.SampleLevel(LinearClamp, uv, 0).rgb;
    if (inPq == outPq) return float4(c, 1);
    if (outPq) return OutSdr(c);
    return float4(PqToSdr(c), 1);
}

#if OVERLAY
Texture2D<float4> Overlay : register(t1);
static const float kSpotBorderPixels = 1.5;

float3 ToBlendSpace(float3 encoded) { return outPq ? PqDecode(encoded) : encoded; }
float3 FromBlendSpace(float3 c) { return outPq ? PqEncode(c) : c; }
float3 SdrToBlendSpace(float3 c) { return outPq ? mul(Rec709To2020, Gamma22ToLinear(c) * whiteNits) : c; }

float4 main(float4 pos : SV_Position) : SV_Target {
    float2 p = pos.xy;
    float4 picture = Picture(p);
    if (spotOn == 0 && overlayOn == 0) return picture;
    float3 c = ToBlendSpace(picture.rgb);
    if (spotOn != 0) {
        float2 outside = max(spotRect.xy - p, p - spotRect.zw);
        float distance = max(outside.x, outside.y);
        if (distance > kSpotBorderPixels) c *= outPq ? pow(spotDim, kSdrDisplayGamma) : spotDim;
        else if (distance > 0) c = SdrToBlendSpace(1.0.xxx);
    }
    if (overlayOn != 0) {
        float4 o = Overlay.Load(int3(p, 0));
        if (o.a > 0) c = c * (1 - o.a) + SdrToBlendSpace(o.rgb / o.a) * o.a;
    }
    return float4(FromBlendSpace(c), 1);
}
#else
float4 main(float4 pos : SV_Position) : SV_Target { return Picture(pos.xy); }
#endif
)";

constexpr float kIndeterminateProgress = -1.f;
constexpr float kSpotlightDim = 0.45f;

struct BlitConstants {
    float dstRect[4];
    UINT inPq, outPq;
    float whiteNits;
    UINT timecode;
    UINT timecodeValue, marker, markerOn, loading;
    float dstSize[2], loadingDim, loadingProgress;
    float loadingTime;
    UINT timecodeBlocks;
    float timecodeBandFrac;
    UINT overlayOn;
    float spotRect[4];
    UINT spotOn;
    float spotDim, pad[2];
};

}

FitRect FitInto(FrameSize src, FrameSize dst) {
    const FrameSize fit = FitAspect(src, dst);
    const float w = (float)fit.width, h = (float)fit.height;
    const float x0 = std::floor(((float)dst.width - w) * 0.5f), y0 = std::floor(((float)dst.height - h) * 0.5f);
    return {x0, y0, x0 + w, y0 + h};
}

void Blitter::Init(Device& dev) {
    dev_ = &dev;
    const D3D_SHADER_MACRO defines[] = {{"OVERLAY", CAMERAVFX_OVERLAY ? "1" : "0"}, {nullptr, nullptr}};
    ps_ = dev.CompilePS(kBlitPS, "main", "blit_ps", defines);
    constants_ = dev.CreateConstantBuffer(sizeof(BlitConstants));
}

void Blitter::Draw(ID3D11ShaderResourceView* src, UINT srcW, UINT srcH, ID3D11RenderTargetView* dst, UINT dstW, UINT dstH,
                   const BlitParams& p) {
    const FitRect fit = FitInto({srcW, srcH}, {dstW, dstH});
#if CAMERAVFX_OVERLAY
    ID3D11ShaderResourceView* const overlay = p.overlay;
    const bool spotOn = p.spotlight.has_value();
    const RECT spot = p.spotlight.value_or(RECT{});
#else
    ID3D11ShaderResourceView* const overlay = nullptr;
    const bool spotOn = false;
    const RECT spot{};
#endif
    const BlitConstants c{{fit.x0, fit.y0, fit.x1, fit.y1}, p.inEnc == Encoding::Pq, p.outEnc == Encoding::Pq, p.sdrWhiteNits, p.timecode,
                          p.timecodeValue, p.marker, p.markerOn, p.loading, {(float)dstW, (float)dstH}, p.loadingDim, p.loadingProgress.value_or(kIndeterminateProgress),
                          p.loadingTime, (UINT)kTimecodeBlocks, kTimecodeBandFrac, overlay != nullptr,
                          {(float)spot.left, (float)spot.top, (float)spot.right, (float)spot.bottom}, spotOn, kSpotlightDim, {0, 0}};
    dev_->UpdateCB(constants_.Get(), &c, sizeof(c));
    ID3D11ShaderResourceView* const inputs[] = {src, overlay};
    dev_->DrawFullscreen(ps_.Get(), constants_.Get(), inputs, dst, dstW, dstH);
}

}
