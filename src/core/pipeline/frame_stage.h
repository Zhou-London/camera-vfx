#pragma once
#include "../gfx/device.h"
#include "../gfx/encoding.h"
#include "../gfx/source_frame.h"
#include "../util/stats.h"
#include <functional>
#include <optional>
#include <span>

namespace cameravfx {

struct StageContext {
    Device& dev;
    FrameSize source;
    FrameSize display;
    std::span<SourceFrame> frames;
    std::function<void(float loadedFraction)> onLoadProgress;
};

struct StageOutput {
    const Device::Tex* tex = nullptr;
    Encoding encoding = Encoding::SdrGamma;
    bool generated = false;
};

// The one slot of the capture pipeline where frames can be processed between pacing and the final blit.
// The pipeline runs without a stage (plain capture -> display); everything the stage does is optional.
class FrameStage {
public:
    virtual ~FrameStage() = default;

    // (Re)build for a source format; the frames in the context stay valid until Teardown.
    virtual bool Setup(const StageContext& context) = 0;
    virtual void Teardown() = 0;
    virtual void WarmUp() = 0;
    virtual FrameSize OutputSize() const = 0;

    // CanInterpolate: the stage is able to generate frames between two content frames.
    // Interpolating: it does so right now; the pacer then schedules positions between content frames.
    virtual bool CanInterpolate() const = 0;
    virtual bool Interpolating() const = 0;

    // Ingest: every new content frame, in order. Process: the picture at a + t * (b - a); b is null when
    // only a is wanted. A null output texture means "show a as it is".
    virtual void Ingest(const SourceFrame& frame) = 0;
    virtual StageOutput Process(const SourceFrame& a, const SourceFrame* b, float t) = 0;

    // Records the GPU timings of the frames finished since the last call; returns the newest frame's total.
    virtual std::optional<double> CollectGpuMs(StatBook& stats) = 0;
};

}
