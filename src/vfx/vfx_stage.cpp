#include "vfx_stage.h"
#include "vfx_quality.h"
#include <algorithm>

namespace cameravfx {

namespace {
constexpr int kWarmUpRuns = 4;
constexpr float kWarmUpTimestep = 0.5f;
}

bool VfxStage::Setup(const StageContext& context) {
    Teardown();
    dev_ = &context.dev;
    frames_ = context.frames;
    const FrameSize src = context.source;
    outputSize_ = src;
    if (opt_.sr) {
        const FrameSize fit = FitAspect(outputSize_, opt_.out.value_or(context.display));
        outputSize_ = {fit.width & ~1u, fit.height & ~1u};
    }
    if (!Enabled()) return true;
    if (context.dev.GpuVendorId() != kNvidiaVendorId) {
        LOGE("fg, sr and hdr run only on an NVIDIA RTX GPU, but the picture is rendered on %s; select the NVIDIA GPU with --gpu (see --list) or turn them off",
             context.dev.GpuName().c_str());
        return false;
    }
    if (opt_.sr && SrQualityNeedsSameSize(opt_.srQuality) && (outputSize_.width != src.width || outputSize_.height != src.height)) {
        LOGE("sr-quality %s works only without upscaling (output %ux%u != source %ux%u); use low..ultra, hb-*, streaming-* or --out %ux%u",
             SrQualityName(opt_.srQuality), outputSize_.width, outputSize_.height, src.width, src.height, src.width, src.height);
        return false;
    }
    VfxChain::Config c;
    c.fg = opt_.fg;
    c.fgQuality = opt_.fgQuality;
    c.fgCutDetect = opt_.fgCutDetect;
    c.sr = opt_.sr;
    c.srQuality = opt_.srQuality;
    c.hdr = opt_.hdr;
    c.hdrAfterSr = opt_.hdrAfterSr;
    c.srcW = src.width;
    c.srcH = src.height;
    c.outW = outputSize_.width;
    c.outH = outputSize_.height;
    c.onLoadProgress = context.onLoadProgress;
    chain_ = VfxChain::Create(context.dev, c, context.frames);
    if (!chain_) LOGE("VFX chain init failed");
    return chain_ != nullptr;
}

void VfxStage::WarmUp() {
    if (!chain_) return;
    const int64_t t0 = Qpc::Now();
    const bool empty = std::none_of(frames_.begin(), frames_.end(), [](const SourceFrame& f) { return f.n >= 0; });
    if (empty) {
        frames_[0].n = 0;
        frames_[1].n = 1;
    }
    SourceFrame* newest = nullptr;
    SourceFrame* previous = nullptr;
    for (SourceFrame& f : frames_) {
        if (f.n < 0) continue;
        chain_->Ingest(f);
        if (!newest || f.n > newest->n) {
            previous = newest;
            newest = &f;
        } else if (!previous || f.n > previous->n) {
            previous = &f;
        }
    }
    for (int i = 0; i < kWarmUpRuns; i++) {
        chain_->Process(previous ? *previous : *newest, previous ? newest : nullptr, kWarmUpTimestep, true);
        dev_->Context()->Flush();
    }
    dev_->WaitIdle();
    if (empty) frames_[0].n = frames_[1].n = -1;
    chain_->PopTimings();
    LOGI("warm-up of processing stages: %.0f ms", Qpc::ToMs(Qpc::Now() - t0));
}

void VfxStage::Ingest(const SourceFrame& frame) {
    if (chain_) chain_->Ingest(frame);
}

StageOutput VfxStage::Process(const SourceFrame& a, const SourceFrame* b, float t) {
    if (!chain_) return {};
    const VfxOutput out = chain_->Process(a, b, t, srOn_);
    return {out.tex, out.encoding, out.generated};
}

std::optional<double> VfxStage::CollectGpuMs(StatBook& stats) {
    std::optional<double> newestTotalMs;
    if (!chain_) return newestTotalMs;
    for (const VfxTimings& timings : chain_->PopTimings()) {
        RecordVfxTimings(stats, timings);
        newestTotalMs = timings.totalMs;
    }
    return newestTotalMs;
}

bool VfxStage::Reload(int fgQuality, int srQuality) {
    if (!chain_) return false;
    const bool ok = chain_->Reload(fgQuality, srQuality);
    opt_.fgQuality = chain_->FgQuality();
    opt_.srQuality = chain_->SrQuality();
    return ok;
}

}
