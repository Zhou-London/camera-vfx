#pragma once
#include "pipeline/frame_stage.h"
#include "vfx_chain.h"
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

}
