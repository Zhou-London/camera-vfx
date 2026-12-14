#pragma once
#include "frame_stage.h"
#include "../capture/frame_source.h"
#include "../gfx/blit.h"
#include "../gfx/device.h"
#include "../gfx/gpu_profiler.h"
#include "../pacing/cadence.h"
#include "../pacing/clocks.h"
#include "../pacing/lead.h"
#include "../pacing/multiplier.h"
#include "../pacing/pace_mode.h"
#include "../pacing/pacer.h"
#include "../present/present_monitor.h"
#include "../present/presenter.h"
#include "../util/stats.h"
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cameravfx {

extern std::atomic<bool> g_quitRequested;

struct PipelineOptions {
    DeviceSelector device;
    CaptureMode capture{PixFmt::YUY2, 1920, 1080, 60.0};
    ColorOptions color;
    bool synthetic = false;
    std::optional<double> syntheticContentFps;

    std::optional<PaceMode> mode;
    bool fixedLateLatch = true;
    double leadMs = 3;
    double baseDelayMs = 7;
    double marginMs = 1;
    double snap = 0.06;
    int passthroughSync = 1;
    int multiplier = 2;
    double multiplierThresholdFps = 60;

    bool detectRepeats = true;
    std::vector<double> contentRates;
    std::optional<int> repeatThreshold;
    double repeatMaxChanged = 2e-5;
    std::optional<uint32_t> repeatMaxTile = 16;

    bool windowed = false;
    GpuSelector gpu;
    int monitor = 0;
    bool hdrOutput = false;
    double sdrWhiteNits = 203;

    double warmupSec = 6;
    double durationSec = 0;
    std::string csv;
    bool timecode = false;
    bool decodeTimecode = false;
    bool marker = false;
    bool d3dDebug = false;
};

class PipelineListener {
public:
    virtual ~PipelineListener() = default;
    virtual void OnPipelineChanged() {}
    virtual void OnPause(bool paused) {}
    virtual void OnLoadingTick(int64_t now) {}
    virtual void OnFrameShown(const ShownFrame& frame) {}
    virtual void OnMultiplierLowered(int from, double generatedFrameMs) {}
    virtual void OnPresentationComposed() {}
};

class Pipeline {
public:
    struct Loading {
        std::string label;
        int64_t since = 0;
    };
    enum class LoadingIngest { None, KeepSourceClock };

    Pipeline(const PipelineOptions& options, FrameStage* stage, PipelineListener* listener);
    ~Pipeline();
    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    bool Init(HINSTANCE inst);
    void Start();
    bool Pump();
    void Step();
    void Finish() { monitor_.FinalizeAll(); }

    int PopKey() { return presenter_.PopKey(); }
    void SetTitle(const char* title) { presenter_.SetTitle(title); }
    bool RestartCapture(const CaptureMode& mode, std::string loadingLabel);
    void SetColor(const ColorOptions& color);
    void SetTimecode(bool on) { opt_.timecode = on; }
    void SetMultiplier(int requested, double thresholdFps);
    void OnStageInterpolationChanged();
    void ResetStats();
    void InvalidateStats() { statsEpoch_++; }

#if CAMERAVFX_OVERLAY
    bool PopMouse(MouseEvent& e) { return presenter_.PopMouse(e); }
    void SetCursorVisible(bool visible) { presenter_.SetCursorVisible(visible); }
    void SetCursorShape(CursorShape shape) { presenter_.SetCursorShape(shape); }
    void SetOverlay(FrameSize size, const RECT& dirty, const uint8_t* premultipliedBgra);
    void HideOverlay() { overlayVisible_ = false; }
    void SetSpotlight(const std::optional<RECT>& windowRect) { spotlight_ = windowRect; }
    bool Freeze();
    void Unfreeze() { frozen_ = false; }
    bool Frozen() const { return frozen_; }
    bool SaveFrozen(const RECT& windowRect, const std::filesystem::path& path, std::function<void(bool saved)> done);
#endif

    void BeginPause(std::string label);
    bool WhileLoading(const std::function<bool()>& work, LoadingIngest ingest);
    void ShowLoading(std::optional<float> progress);
    void EndPause(int64_t t0, double settleSec);

    const FrameSource& Source() const { return source_; }
    const Presenter& Display() const { return presenter_; }
    const PresentMonitor& Presents() const { return monitor_; }
    const Pacer& Pace() const { return pacer_; }
    const CadenceDetector& Cadence() const { return cadence_; }
    const LeadController& Lead() const { return lead_; }
    const VsyncClock& Vsync() const { return vsync_; }
    const StatBook& Stats() const { return stats_; }
    const std::optional<Loading>& LoadingState() const { return loading_; }

    PaceMode Mode() const { return mode_; }
    bool Probing() const { return probing_; }
    std::string ModeLabel() const;
    bool DetectRepeats() const { return detectRepeats_; }
    bool Interpolating() const { return stage_ && stage_->Interpolating(); }
    MultiplierLimit Limit() const { return multiplierLimit_; }
    MultiplierChoice MultiplierFor(int requested, double thresholdFps) const;
    double SignalHz() const;
    double ContentFps() const;
    double OutputPeriodMs() const;
    FrameSize OutputSize() const;
    uint64_t StatsEpoch() const { return statsEpoch_; }
    bool WarmupDone() const { return warmupDone_; }
    int64_t StartQpc() const { return startQpc_; }
    uint64_t TearGuards() const { return tearGuards_; }
    uint64_t GpuBusyAtPresent() const { return gpuBusyAtPresent_; }

private:
    struct OutputSlot {
        PaceDecision decision;
        int64_t renderStart = 0;
        int64_t vblank = 0;
        UINT syncInterval = 1;
        int64_t presentAt = 0;
    };

    bool SetupProcessing();
    bool CanInterpolate() const { return stage_ && stage_->CanInterpolate(); }

    void ResetPacing(double contentPeriod);
    CaptureAnalysis Analysis() const;
    void OnContentRateChanged();
    bool UpdateMultiplier();
    void RecheckMultiplier(int64_t now);
    void EndProbe();

    std::optional<OutputSlot> NextSlot();
    std::optional<OutputSlot> NextFixedSlot();
    std::optional<OutputSlot> NextVrrSlot();
    std::optional<OutputSlot> NextPassthroughSlot();
    PaceDecision ShowNewest() const;
    void Ingest(int64_t now, bool feedStage = true);
    void Render(const OutputSlot& slot);
    PresentedFrame DescribePresented(const OutputSlot& slot, const SourceFrame& a, const SourceFrame* b, bool generated, int64_t submitted,
                                     int64_t presentCall) const;
    void HoldPresent(const OutputSlot& slot);
    void AfterPresents(int64_t now);
    std::unique_ptr<MfCapture> ReopenCapture(const CaptureMode& mode);
#if CAMERAVFX_OVERLAY
    void AddOverlay(BlitParams& bp) const;
#endif

    PipelineOptions opt_;
    FrameStage* stage_;
    PipelineListener* listener_;

    Device dev_;
    StatBook stats_;
    FrameSource source_{dev_, stats_};
    Presenter presenter_;
    VsyncClock vsync_;
    Pacer pacer_;
    CadenceDetector cadence_;
    LeadController lead_;
    Blitter blit_;
    GpuProfiler profiler_;
    PresentMonitor monitor_{presenter_, stats_};
    PreciseSleeper sleeper_;
    ComPtr<ID3D11Query> frameDone_;

    PaceMode mode_ = PaceMode::Fixed;
    bool probing_ = false;
    bool detectRepeats_ = false;
    MultiplierLimit multiplierLimit_ = MultiplierLimit::None;
    bool haveSlot_ = false;
    int64_t shownSignal_ = -1;
    double lastStageGpuMs_ = 0;
    uint64_t gpuBusyAtPresent_ = 0;
    int64_t lastTearingPresent_ = 0;
    uint64_t tearGuards_ = 0;

    Device::Tex pauseTex_;
    bool pauseValid_ = false;
    std::optional<Loading> loading_;

#if CAMERAVFX_OVERLAY
    Device::Tex overlayTex_;
    bool overlayVisible_ = false;
    std::optional<RECT> spotlight_;
    Device::Tex frozenTex_;
    bool frozen_ = false;
#endif

    uint64_t statsEpoch_ = 0;
    int64_t startQpc_ = 0;
    int64_t lastMultiplierCheck_ = 0;
    int64_t statsResetAt_ = 0;
    bool warmupDone_ = false;
};

}
