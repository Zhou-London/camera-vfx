#pragma once
#include "pipeline/frame_stage.h"
#if CAMERAVFX_VFX
#include "vfx_chain.h"
#endif
#include <memory>
#include <optional>

namespace cameravfx {

struct VfxOptions {
    bool fg = false;
    int fgQuality = 0;
    bool fgCutDetect = false;
    bool sr = false;
    int srQuality = 0;
    bool hdr = false;
    bool hdrAfterSr = false;
    std::optional<FrameSize> out;
};

#if CAMERAVFX_VFX
class VfxStage final : public FrameStage {
public:
    explicit VfxStage(const VfxOptions& options) : opt_(options) {}

    bool Enabled() const { return opt_.fg || opt_.sr || opt_.hdr; }

    bool Setup(const StageContext& context) override;
    void Teardown() override { chain_.reset(); }
    void WarmUp() override;
    FrameSize OutputSize() const override { return outputSize_; }
    bool CanInterpolate() const override { return opt_.fg; }
    bool Interpolating() const override { return opt_.fg && fgOn_; }
    void Ingest(const SourceFrame& frame) override;
    StageOutput Process(const SourceFrame& a, const SourceFrame* b, float t) override;
    std::optional<double> CollectGpuMs(StatBook& stats) override;

    bool FgOn() const { return fgOn_; }
    bool SrOn() const { return srOn_; }
    void SetFgOn(bool on) { fgOn_ = on; }
    void SetSrOn(bool on) { srOn_ = on; }

    bool Reload(int fgQuality, int srQuality);
    bool Loaded() const { return chain_ && chain_->Loaded(); }
    int FgQuality() const { return opt_.fgQuality; }
    int SrQuality() const { return opt_.srQuality; }
    double FgLoadMs() const { return chain_ ? chain_->FgLoadMs() : 0; }
    double SrLoadMs() const { return chain_ ? chain_->SrLoadMs() : 0; }

private:
    VfxOptions opt_;
    bool fgOn_ = true;
    bool srOn_ = true;
    Device* dev_ = nullptr;
    std::span<SourceFrame> frames_;
    FrameSize outputSize_;
    std::unique_ptr<VfxChain> chain_;
};
#else
// Built without VFX: nothing to load and nothing to process, so the pipeline runs without a stage.
class VfxStage final : public FrameStage {
public:
    explicit VfxStage(const VfxOptions&) {}

    bool Enabled() const { return false; }

    bool Setup(const StageContext&) override { return true; }
    void Teardown() override {}
    void WarmUp() override {}
    FrameSize OutputSize() const override { return {}; }
    bool CanInterpolate() const override { return false; }
    bool Interpolating() const override { return false; }
    void Ingest(const SourceFrame&) override {}
    StageOutput Process(const SourceFrame&, const SourceFrame*, float) override { return {}; }
    std::optional<double> CollectGpuMs(StatBook&) override { return std::nullopt; }

    bool FgOn() const { return false; }
    bool SrOn() const { return false; }
    void SetFgOn(bool) {}
    void SetSrOn(bool) {}

    bool Reload(int, int) { return false; }
    bool Loaded() const { return false; }
    int FgQuality() const { return 0; }
    int SrQuality() const { return 0; }
    double FgLoadMs() const { return 0; }
    double SrLoadMs() const { return 0; }
};
#endif

}
