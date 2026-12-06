#include "pipeline.h"
#include "../capture/timecode.h"
#include "../gfx/png_dump.h"
#include <cmath>
#include <format>
#include <thread>

namespace cameravfx {

std::atomic<bool> g_quitRequested{false};

namespace {
constexpr double kProbeSec = 2.5;
constexpr float kStageSetupShareOfProgress = 0.9f;
constexpr float kPauseDim = 0.3f;
constexpr double kLoadingFrameMs = 33;
constexpr DWORD kIdleWaitMs = 5;
constexpr DWORD kPassthroughWaitMs = 50;
constexpr double kPassthroughPresentAheadMs = 1.0;
constexpr double kVrrPresentBeforeVblankMs = 0.3;
constexpr double kPresentHoldSpinMs = 0.25;
constexpr double kFullLeadToleranceMs = 0.5;
constexpr double kGpuToPresentMarginMs = 0.3;
constexpr int kReopenAttempts = 10;
constexpr DWORD kReopenRetryMs = 300;
constexpr double kSettleAfterCaptureSwitchSec = 3.0;
constexpr double kMultiplierCheckMs = 2000;
constexpr int kYuvRepeatThreshold = 6;
constexpr int kRgbRepeatThreshold = 8;
constexpr int64_t kMarkerToggleFrames = 30;
#if CAMERAVFX_OVERLAY
constexpr LONG kMinSavedPixels = 2;
#endif

PipelineListener g_noListener;
}

Pipeline::Pipeline(const PipelineOptions& options, FrameStage* stage, PipelineListener* listener)
    : opt_(options), stage_(stage), listener_(listener ? listener : &g_noListener), lead_(options.leadMs) {
    monitor_.SetFrameSink([this](const ShownFrame& frame) { listener_->OnFrameShown(frame); });
}

Pipeline::~Pipeline() {
    vsync_.Stop();
    source_.CloseCapture();
    if (dev_.Context()) {
        dev_.Context()->ClearState();
        dev_.Context()->Flush();
        dev_.WaitIdle();
    }
    if (stage_) stage_->Teardown();
    presenter_.Shutdown();
}

bool Pipeline::Init(HINSTANCE inst) {
    if (!dev_.Create(opt_.d3dDebug, opt_.gpu)) return false;
    const D3D11_QUERY_DESC frameDoneQuery{D3D11_QUERY_EVENT, 0};
    HR_CHECK(dev_.D3dDevice()->CreateQuery(&frameDoneQuery, &frameDone_));
    profiler_.Init(dev_.D3dDevice());

    if (opt_.synthetic) {
        source_.UseSynthetic(opt_.capture, opt_.syntheticContentFps);
        LOGI("source: synthetic %ux%u @ %.2f Hz", opt_.capture.width, opt_.capture.height, opt_.capture.rateHz);
    } else {
        std::unique_ptr<MfCapture> capture = OpenCapture(dev_, CaptureRequest{opt_.device, opt_.capture});
        if (!capture) return false;
        source_.UseCapture(std::move(capture), opt_.color);
    }

    PresenterOptions po;
    po.windowed = opt_.windowed;
    po.monitorIndex = opt_.monitor;
    po.hdr = opt_.hdrOutput;
    if (!presenter_.Init(dev_, po, inst)) return false;
    blit_.Init(dev_);
    loading_ = Loading{{}, Qpc::Now()};
    if (!SetupProcessing()) return false;
    if (stage_) stage_->WarmUp();
    ShowLoading(1.f);
    loading_.reset();

    probing_ = !opt_.mode;
    mode_ = opt_.mode.value_or(PaceMode::Passthrough);
    ResetPacing(1.0);
    vsync_.Start(presenter_.Output(), presenter_.RefreshHz());
    if (detectRepeats_) LOGI("repeat detection on: output = x%d of the content rate", pacer_.Multiplier());
    return true;
}

bool Pipeline::SetupProcessing() {
    const CaptureMode& src = source_.Mode();
    pauseTex_ = dev_.CreateTex(src.width, src.height, DXGI_FORMAT_R8G8B8A8_UNORM, false, false);
    pauseValid_ = false;
    ShowLoading(0.f);
    if (!stage_) return true;
    StageContext context{dev_, {src.width, src.height}, {presenter_.Width(), presenter_.Height()}, source_.Store(),
                         [this](float loaded) { ShowLoading(kStageSetupShareOfProgress * loaded); }};
    return stage_->Setup(context);
}

FrameSize Pipeline::OutputSize() const {
    if (stage_) return stage_->OutputSize();
    return {source_.Mode().width, source_.Mode().height};
}

void Pipeline::ResetPacing(double contentPeriod) {
    const double signalHz = source_.Mode().rateHz;
    const std::vector<double> fitting = ContentPeriods(opt_.contentRates, signalHz);
    if (!opt_.contentRates.empty() && fitting.empty())
        LOGW("content rates: none of them fits the %.4g Hz signal; every common rate is detected", signalHz);
    if (!fitting.empty()) {
        std::string list;
        for (double period : fitting) list += std::format("{}{:.4g}", list.empty() ? "" : ", ", signalHz / period);
        LOGI("content rates: only %s fps are detected", list.c_str());
    }
    const std::vector<double>& periods = fitting.empty() ? kDefaultContentPeriods : fitting;
    detectRepeats_ = opt_.detectRepeats && CanInterpolate() && opt_.mode != PaceMode::Passthrough;
    const bool keepPeriod = detectRepeats_ && std::find(periods.begin(), periods.end(), contentPeriod) != periods.end();
    PacerConfig config;
    config.mode = mode_;
    config.multiplier = 1;
    config.fg = Interpolating();
    config.contentPeriod = keepPeriod ? contentPeriod : 1.0;
    config.snapEps = opt_.snap;
    config.marginMs = opt_.marginMs;
    config.baseDelayMs = opt_.baseDelayMs;
    cadence_ = CadenceDetector(periods, config.contentPeriod);
    pacer_.Configure(config, signalHz);
    UpdateMultiplier();
    listener_->OnPipelineChanged();
}

CaptureAnalysis Pipeline::Analysis() const {
    CaptureAnalysis analysis;
    analysis.decodeTimecode = opt_.decodeTimecode;
    if (detectRepeats_) {
        RepeatConfig repeat;
        repeat.levelThreshold = opt_.repeatThreshold.value_or(IsRgb(source_.Mode().format) ? kRgbRepeatThreshold : kYuvRepeatThreshold);
        repeat.maxChangedFrac = opt_.repeatMaxChanged;
        repeat.maxTileChanged = opt_.repeatMaxTile;
        analysis.repeat = repeat;
    }
    return analysis;
}

double Pipeline::SignalHz() const { return pacer_.SignalHz() > 0 ? pacer_.SignalHz() : source_.Mode().rateHz; }

double Pipeline::ContentFps() const { return SignalHz() / pacer_.ContentPeriod(); }

double Pipeline::OutputPeriodMs() const {
    if (mode_ == PaceMode::Vrr) return 1000.0 / (ContentFps() * pacer_.Multiplier());
    if (mode_ == PaceMode::Fixed) return 1000.0 / presenter_.RefreshHz();
    return 1000.0 / SignalHz();
}

std::string Pipeline::ModeLabel() const { return probing_ ? "auto (probing)" : PaceModeName(mode_); }

MultiplierChoice Pipeline::MultiplierFor(int requested, double thresholdFps) const {
    MultiplierInputs in;
    in.fgActive = Interpolating();
    in.vrr = mode_ == PaceMode::Vrr;
    in.contentFps = ContentFps();
    in.requested = requested;
    in.thresholdFps = thresholdFps;
    in.maxRefreshHz = presenter_.RefreshHz();
    in.generatedFrameMs = lead_.GeneratedFrameMs();
    in.leadMs = lead_.LeadMs();
    in.current = pacer_.Multiplier();
    return ChooseMultiplier(in);
}

bool Pipeline::UpdateMultiplier() {
    const MultiplierChoice choice = MultiplierFor(opt_.multiplier, opt_.multiplierThresholdFps);
    const bool changed = choice.multiplier != pacer_.Multiplier();
    const bool visible = changed || choice.limit != multiplierLimit_;
    multiplierLimit_ = choice.limit;
    if (changed) {
        pacer_.SetMultiplier(choice.multiplier);
        statsEpoch_++;
    }
    if (visible) listener_->OnPipelineChanged();
    return changed;
}

void Pipeline::SetMultiplier(int requested, double thresholdFps) {
    opt_.multiplier = requested;
    opt_.multiplierThresholdFps = thresholdFps;
    UpdateMultiplier();
}

void Pipeline::OnStageInterpolationChanged() {
    pacer_.SetFg(Interpolating());
    UpdateMultiplier();
    statsEpoch_++;
}

void Pipeline::SetColor(const ColorOptions& color) {
    opt_.color = color;
    source_.SetColor(color);
}

void Pipeline::ResetStats() {
    stats_.Clear();
    statsEpoch_++;
}

void Pipeline::OnContentRateChanged() {
    pacer_.SetContentPeriod(cadence_.ContentPeriod());
    UpdateMultiplier();
    statsEpoch_++;
    listener_->OnPipelineChanged();
    const double content = ContentFps(), period = pacer_.ContentPeriod();
    const int multiplier = pacer_.Multiplier();
    if (mode_ == PaceMode::Fixed) {
        LOGI("content rate %.2f fps (1 new frame per %.2f source frames) -> %s the %.0f Hz refresh", content, period,
             Interpolating() ? "frame generation to" : "repeated at", presenter_.RefreshHz());
        return;
    }
    const char* limit = multiplierLimit_ == MultiplierLimit::Threshold ? ": at the frame generation threshold"
                      : multiplierLimit_ == MultiplierLimit::Refresh   ? ": display refresh limit"
                      : multiplierLimit_ == MultiplierLimit::Gpu       ? ": GPU time limit"
                                                                       : "";
    LOGI("content rate %.2f fps (1 new frame per %.2f source frames) -> output %.1f fps (x%d%s)", content, period, content * multiplier, multiplier,
         limit);
}

void Pipeline::RecheckMultiplier(int64_t now) {
    if (mode_ != PaceMode::Vrr || !warmupDone_ || now - lastMultiplierCheck_ <= Qpc::FromMs(kMultiplierCheckMs)) return;
    lastMultiplierCheck_ = now;
    const int previous = pacer_.Multiplier();
    if (!UpdateMultiplier()) return;
    const int multiplier = pacer_.Multiplier();
    const double content = ContentFps();
    const double generatedMs = lead_.GeneratedFrameMs().value_or(0);
    LOGI("frame generation x%d -> x%d: output %.1f fps, a generated frame needs %.1f ms (render lead %.1f ms)", previous, multiplier,
         content * multiplier, generatedMs, lead_.LeadMs());
    if (multiplier < previous) listener_->OnMultiplierLowered(previous, generatedMs);
}

void Pipeline::Start() {
    startQpc_ = Qpc::Now();
    if (!opt_.csv.empty()) monitor_.OpenCsv(opt_.csv, startQpc_);
    source_.Start(Analysis());
    if (probing_) LOGI("auto mode: probing the display for VRR...");
}

void Pipeline::EndProbe() {
    probing_ = false;
    mode_ = monitor_.VrrActive() && presenter_.TearingEnabled() ? PaceMode::Vrr : PaceMode::Fixed;
    pacer_.SetMode(mode_);
    UpdateMultiplier();
    listener_->OnPipelineChanged();
    LOGI("auto mode: refreshes/present %.2f -> %s pacing", monitor_.RefreshesPerPresent(), PaceModeName(mode_));
    ResetStats();
    monitor_.Discard();
}

bool Pipeline::Pump() {
    if (!presenter_.PumpMessages()) return false;
    const double elapsed = Qpc::ToSec(Qpc::Now() - startQpc_);
    if (probing_ && elapsed > kProbeSec && !g_quitRequested) EndProbe();
    return !g_quitRequested && (opt_.durationSec <= 0 || elapsed <= opt_.durationSec);
}

void Pipeline::Step() {
    if (!haveSlot_) {
        const int64_t waitStart = Qpc::Now();
        haveSlot_ = presenter_.WaitReady();
        stats_.Add(stat::kWaitReady, Qpc::ToMs(Qpc::Now() - waitStart));
    }
    if (const std::optional<OutputSlot> slot = NextSlot()) Render(*slot);
    AfterPresents(Qpc::Now());
}

std::optional<Pipeline::OutputSlot> Pipeline::NextSlot() {
    switch (mode_) {
    case PaceMode::Fixed: return NextFixedSlot();
    case PaceMode::Vrr: return NextVrrSlot();
    case PaceMode::Passthrough: return NextPassthroughSlot();
    }
    return std::nullopt;
}

PaceDecision Pipeline::ShowNewest() const {
    PaceDecision d;
    d.frameA = d.frameB = pacer_.NewestUniqueIndex();
    d.valid = d.frameA >= 0;
    return d;
}

std::optional<Pipeline::OutputSlot> Pipeline::NextFixedSlot() {
    const int64_t lead = Qpc::FromMs(lead_.LeadMs());
    const int64_t vblank = vsync_.NextVblankAfter(Qpc::Now() + lead);
    if (opt_.fixedLateLatch) {
        sleeper_.SleepUntil(vblank - lead);
        stats_.Add(stat::kTimerLate, sleeper_.LastWakeLateMs());
    }
    const int64_t start = Qpc::Now();
    Ingest(start);
    PaceDecision d = pacer_.Decide(start, vblank);
    if (!d.valid) d = ShowNewest();
    if (!d.valid) {
        source_.WaitFrame(kIdleWaitMs);
        return std::nullopt;
    }
    return OutputSlot{d, start, vblank, 1, 0};
}

std::optional<Pipeline::OutputSlot> Pipeline::NextVrrSlot() {
    Ingest(Qpc::Now());
    const int64_t vblank = pacer_.NextVrrDisplayTime(Qpc::Now(), lead_.LeadMs());
    if (!vblank) {
        source_.WaitFrame(kIdleWaitMs);
        return std::nullopt;
    }
    sleeper_.SleepUntil(vblank - Qpc::FromMs(lead_.LeadMs()));
    stats_.Add(stat::kTimerLate, sleeper_.LastWakeLateMs());
    const int64_t start = Qpc::Now();
    Ingest(start);
    const PaceDecision d = pacer_.Decide(start, vblank);
    if (!d.valid) return std::nullopt;
    return OutputSlot{d, start, vblank, 0, vblank - Qpc::FromMs(kVrrPresentBeforeVblankMs)};
}

std::optional<Pipeline::OutputSlot> Pipeline::NextPassthroughSlot() {
    source_.WaitFrame(kPassthroughWaitMs);
    const int64_t start = Qpc::Now();
    Ingest(start);
    const int64_t signal = pacer_.NewestSignalIndex();
    const PaceDecision d = ShowNewest();
    if (!d.valid || signal == shownSignal_) return std::nullopt;
    shownSignal_ = signal;
    const UINT sync = probing_ ? 1 : (UINT)opt_.passthroughSync;
    const int64_t presentTime = start + Qpc::FromMs(kPassthroughPresentAheadMs);
    return OutputSlot{d, start, sync ? vsync_.NextVblankAfter(presentTime) : presentTime, sync, 0};
}

void Pipeline::Ingest(int64_t now, bool feedStage) {
    for (const SourceEvent& e : source_.Ingest(now)) {
        const bool unique = e.stored != nullptr;
        pacer_.OnSourceFrame(e.n, e.readyQpc, unique);
        if (detectRepeats_ && cadence_.OnFrame(e.n, unique)) OnContentRateChanged();
        if (unique && stage_ && feedStage) stage_->Ingest(*e.stored);
    }
}

void Pipeline::Render(const OutputSlot& slot) {
    const PaceDecision& d = slot.decision;
    const SourceFrame* a = source_.Frame(d.frameA);
    const SourceFrame* b = d.frameB != d.frameA ? source_.Frame(d.frameB) : nullptr;
    if (!a) return;
    ID3D11DeviceContext4* ctx = dev_.Context();
    profiler_.Begin(ctx);
    const Device::Tex* image = &a->rgb;
    Encoding encoding = Encoding::SdrGamma;
    bool generated = false;
    if (stage_) {
        const int64_t t0 = Qpc::Now();
        const StageOutput out = stage_->Process(*a, b, d.t);
        stats_.Add("vfx.cpu_ms", Qpc::ToMs(Qpc::Now() - t0));
        if (const std::optional<double> gpuMs = stage_->CollectGpuMs(stats_)) lastStageGpuMs_ = *gpuMs;
        if (out.tex) {
            image = out.tex;
            encoding = out.encoding;
            generated = out.generated;
        }
        profiler_.Mark(ctx, "gpu.vfx");
    }
#if CAMERAVFX_OVERLAY
    if (frozen_) {
        image = &frozenTex_;
        encoding = Encoding::SdrGamma;
        generated = false;
    }
#endif
    BlitParams bp;
    bp.inEnc = encoding;
    bp.outEnc = presenter_.OutputEncoding();
    bp.sdrWhiteNits = (float)opt_.sdrWhiteNits;
#if CAMERAVFX_OVERLAY
    AddOverlay(bp);
#endif
    bp.timecode = opt_.timecode;
    bp.timecodeValue = TimecodeAt(slot.vblank);
    bp.marker = opt_.marker;
    bp.markerOn = (d.frameA / kMarkerToggleFrames) % 2 != 0;
    blit_.Draw(image->srv.Get(), image->w, image->h, presenter_.BackbufferRtv(), presenter_.Width(), presenter_.Height(), bp);
    profiler_.Mark(ctx, "gpu.blit");
    profiler_.End(ctx);
    ctx->End(frameDone_.Get());

    const int64_t submitted = Qpc::Now();
    if (slot.presentAt) HoldPresent(slot);
    const int64_t presentCall = Qpc::Now();
    const HRESULT hr = presenter_.Present(slot.syncInterval);
    haveSlot_ = false;
    if (FAILED(hr)) return;
    if (slot.presentAt) lastTearingPresent_ = slot.syncInterval == 0 ? presentCall : 0;
    stats_.Add("present.call_ms", Qpc::ToMs(Qpc::Now() - presentCall));
    const PresentedFrame f = DescribePresented(slot, *a, b, generated, submitted, presentCall);
    monitor_.OnPresented(f);
    lead_.OnFrameCost(std::max(f.renderCpuMs, lastStageGpuMs_ + kGpuToPresentMarginMs), generated);
    profiler_.Collect(ctx, [&](const char* key, double ms) { stats_.Add(key, ms); });
}

PresentedFrame Pipeline::DescribePresented(const OutputSlot& slot, const SourceFrame& a, const SourceFrame* b, bool generated, int64_t submitted,
                                           int64_t presentCall) const {
    const PaceDecision& d = slot.decision;
    const SourceFrame& newest = generated ? *b : a;
    PresentedFrame f;
    f.presentId = presenter_.LastPresentCount();
    f.syncInterval = slot.syncInterval;
    f.renderStart = slot.renderStart;
    f.presentCall = presentCall;
    f.predictedVblank = slot.vblank;
    f.frameA = d.frameA;
    f.frameB = generated ? d.frameB : d.frameA;
    f.t = generated ? d.t : 0.f;
    f.delayMs = d.delayMs;
    f.minSlackMs = pacer_.MinSlackMs();
    f.late = d.late;
    f.hold = d.hold;
    f.newestSample = newest.sampleQpc;
    f.newestArrival = newest.arrivalQpc;
    f.newestUploaded = newest.uploadedQpc;
    f.contentSample = generated ? (int64_t)((double)a.sampleQpc + (double)(b->sampleQpc - a.sampleQpc) * d.t) : a.sampleQpc;
    f.renderCpuMs = Qpc::ToMs(submitted - slot.renderStart);
    f.gpuMs = (float)lastStageGpuMs_;
    return f;
}

void Pipeline::HoldPresent(const OutputSlot& slot) {
    ID3D11DeviceContext4* ctx = dev_.Context();
    ctx->Flush();
    if (Qpc::Now() > slot.presentAt) stats_.Add("present.late_ms", Qpc::ToMs(Qpc::Now() - slot.presentAt));
    int64_t presentAt = slot.presentAt;
    if (slot.syncInterval == 0 && lastTearingPresent_) {
        const int64_t tearFree = lastTearingPresent_ + Qpc::FromMs(1000.0 / presenter_.RefreshHz());
        if (tearFree > std::max(presentAt, Qpc::Now())) {
            stats_.Add("present.tear_guard_ms", Qpc::ToMs(tearFree - std::max(presentAt, Qpc::Now())));
            tearGuards_++;
            presentAt = tearFree;
        }
    }
    sleeper_.SleepUntil(presentAt, kPresentHoldSpinMs);
    BOOL done = FALSE;
    const bool gpuBusy = ctx->GetData(frameDone_.Get(), &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || !done;
    if (!gpuBusy) return;
    gpuBusyAtPresent_++;
    stats_.Add("present.gpu_busy", 1.0);
    const bool hadFullLead = slot.renderStart <= slot.vblank - Qpc::FromMs(lead_.LeadMs()) + Qpc::FromMs(kFullLeadToleranceMs);
    if (hadFullLead) lead_.OnGpuBusyAtPresent(Qpc::Now(), OutputPeriodMs());
}

void Pipeline::AfterPresents(int64_t now) {
    const PresentEvents events = monitor_.Poll(now, mode_ == PaceMode::Vrr);
    if (events.missedVblank && mode_ == PaceMode::Fixed) lead_.OnMissedVblank(now, OutputPeriodMs());
    if (events.becameComposed) listener_->OnPresentationComposed();
    lead_.Relax(now, OutputPeriodMs());

    if (!warmupDone_ && Qpc::ToSec(now - startQpc_) > opt_.warmupSec) {
        warmupDone_ = true;
        ResetStats();
        LOGI("warm-up (%.0f s) done: statistics reset", opt_.warmupSec);
    }
    if (statsResetAt_ && now >= statsResetAt_) {
        ResetStats();
        statsResetAt_ = 0;
    }
    RecheckMultiplier(now);
}

void Pipeline::ShowLoading(std::optional<float> progress) {
    if (!presenter_.PumpMessages()) g_quitRequested = true;
    if (!haveSlot_) presenter_.WaitReady();
    BlitParams bp;
    bp.outEnc = presenter_.OutputEncoding();
    bp.sdrWhiteNits = (float)opt_.sdrWhiteNits;
    bp.loading = true;
    bp.loadingDim = pauseValid_ ? kPauseDim : 0.f;
    bp.loadingProgress = progress;
    bp.loadingTime = loading_ ? (float)Qpc::ToSec(Qpc::Now() - loading_->since) : 0.f;
#if CAMERAVFX_OVERLAY
    AddOverlay(bp);
#endif
    blit_.Draw(pauseTex_.srv.Get(), pauseTex_.w, pauseTex_.h, presenter_.BackbufferRtv(), presenter_.Width(), presenter_.Height(), bp);
    presenter_.Present(1);
    haveSlot_ = false;
}

#if CAMERAVFX_OVERLAY
void Pipeline::AddOverlay(BlitParams& bp) const {
    const bool fits = overlayTex_.w == presenter_.Width() && overlayTex_.h == presenter_.Height();
    if (overlayVisible_ && fits) bp.overlay = overlayTex_.srv.Get();
    bp.spotlight = spotlight_;
}

void Pipeline::SetOverlay(FrameSize size, const RECT& dirty, const uint8_t* premultipliedBgra) {
    if (overlayTex_.w != size.width || overlayTex_.h != size.height) {
        const bool whole = dirty.left == 0 && dirty.top == 0 && dirty.right == (LONG)size.width && dirty.bottom == (LONG)size.height;
        if (!whole) return;
        overlayTex_ = dev_.CreateTex(size.width, size.height, DXGI_FORMAT_B8G8R8A8_UNORM, false, false);
    }
    const D3D11_BOX box{(UINT)dirty.left, (UINT)dirty.top, 0, (UINT)dirty.right, (UINT)dirty.bottom, 1};
    dev_.Context()->UpdateSubresource(overlayTex_.tex.Get(), 0, &box, premultipliedBgra, (UINT)(dirty.right - dirty.left) * 4, 0);
    overlayVisible_ = true;
}

bool Pipeline::Freeze() {
    const SourceFrame* f = source_.Frame(pacer_.NewestUniqueIndex());
    if (!f) return false;
    if (frozenTex_.w != f->rgb.w || frozenTex_.h != f->rgb.h) frozenTex_ = dev_.CreateTex(f->rgb.w, f->rgb.h, DXGI_FORMAT_R8G8B8A8_UNORM, false, false);
    dev_.Context()->CopyResource(frozenTex_.tex.Get(), f->rgb.tex.Get());
    frozen_ = true;
    return true;
}

bool Pipeline::SaveFrozen(const RECT& windowRect, const std::filesystem::path& path, std::function<void(bool saved)> done) {
    if (!frozen_) return false;
    const FitRect fit = FitInto({frozenTex_.w, frozenTex_.h}, {presenter_.Width(), presenter_.Height()});
    const double scaleX = frozenTex_.w / (double)(fit.x1 - fit.x0), scaleY = frozenTex_.h / (double)(fit.y1 - fit.y0);
    auto toImage = [](LONG window, float origin, double scale, UINT size) {
        return (LONG)std::clamp(std::lround((window - origin) * scale), 0L, (long)size);
    };
    const RECT r{toImage(windowRect.left, fit.x0, scaleX, frozenTex_.w), toImage(windowRect.top, fit.y0, scaleY, frozenTex_.h),
                 toImage(windowRect.right, fit.x0, scaleX, frozenTex_.w), toImage(windowRect.bottom, fit.y0, scaleY, frozenTex_.h)};
    if (r.right - r.left < kMinSavedPixels || r.bottom - r.top < kMinSavedPixels) return false;
    const Device::Tex crop = dev_.CreateTex((UINT)(r.right - r.left), (UINT)(r.bottom - r.top), DXGI_FORMAT_R8G8B8A8_UNORM, false, false);
    const D3D11_BOX box{(UINT)r.left, (UINT)r.top, 0, (UINT)r.right, (UINT)r.bottom, 1};
    dev_.Context()->CopySubresourceRegion(crop.tex.Get(), 0, 0, 0, 0, frozenTex_.tex.Get(), 0, &box);
    SavePngAsync(dev_, crop, path, std::move(done));
    return true;
}
#endif

void Pipeline::BeginPause(std::string label) {
    pauseValid_ = false;
    if (const SourceFrame* f = source_.Frame(pacer_.NewestUniqueIndex())) {
        dev_.Context()->CopyResource(pauseTex_.tex.Get(), f->rgb.tex.Get());
        pauseValid_ = true;
    }
    loading_ = Loading{std::move(label), Qpc::Now()};
    listener_->OnPause(true);
    dev_.Context()->Flush();
    dev_.WaitIdle();
}

void Pipeline::EndPause(int64_t t0, double settleSec) {
    loading_.reset();
    pauseValid_ = false;
    ResetStats();
    statsResetAt_ = Qpc::Now() + Qpc::FromMs(settleSec * 1000.0);
    listener_->OnPause(false);
    LOGI("ready in %.0f ms: playback resumed", Qpc::ToMs(Qpc::Now() - t0));
}

bool Pipeline::WhileLoading(const std::function<bool()>& work, LoadingIngest ingest) {
    std::atomic<bool> done{false};
    bool ok = false;
    std::thread worker([&] {
        SetThreadDescription(GetCurrentThread(), L"CameraVFX loading");
        ok = work();
        done.store(true);
    });
    while (!done.load()) {
        const int64_t now = Qpc::Now();
        if (ingest == LoadingIngest::KeepSourceClock) Ingest(now, false);
        if (presenter_.PopKey() == VK_ESCAPE) g_quitRequested = true;
        ShowLoading(std::nullopt);
        listener_->OnLoadingTick(now);
        sleeper_.SleepUntil(now + Qpc::FromMs(kLoadingFrameMs));
    }
    worker.join();
    return ok;
}

std::unique_ptr<MfCapture> Pipeline::ReopenCapture(const CaptureMode& mode) {
    const CaptureRequest request{opt_.device, mode};
    std::unique_ptr<MfCapture> opened;
    WhileLoading(
        [&] {
            for (int attempt = 0; attempt < kReopenAttempts && !opened; attempt++) {
                if (attempt) Sleep(kReopenRetryMs);
                opened = OpenCapture(dev_, request);
            }
            return opened != nullptr;
        },
        LoadingIngest::None);
    return opened;
}

bool Pipeline::RestartCapture(const CaptureMode& mode, std::string loadingLabel) {
    const int64_t t0 = Qpc::Now();
    LOGI("capture: switching to %s %ux%u @ %.2f Hz: playback paused", PixFmtName(mode.format), mode.width, mode.height, mode.rateHz);
    BeginPause(std::move(loadingLabel));
    const CaptureMode previous = source_.Mode();
    source_.CloseCapture();
    std::unique_ptr<MfCapture> opened = ReopenCapture(mode);
    const bool switched = opened != nullptr;
    if (switched) {
        opt_.capture = mode;
    } else {
        LOGE("capture: %s %ux%u @ %.2f Hz failed; back to the previous mode", PixFmtName(mode.format), mode.width, mode.height, mode.rateHz);
        opened = ReopenCapture(previous);
    }
    if (!opened) {
        LOGE("capture: the device cannot be reopened; quitting");
        g_quitRequested = true;
        return false;
    }
    const bool resized = !SameSize(opened->Info().mode, previous);
    if (resized) {
        LOGI("capture: frame size %ux%u -> %ux%u: rebuilding the processing chain", previous.width, previous.height, opened->Info().mode.width,
             opened->Info().mode.height);
        dev_.WaitIdle();
        if (stage_) stage_->Teardown();
    }
    source_.UseCapture(std::move(opened), opt_.color);
    if (resized && !SetupProcessing()) {
        LOGE("capture: processing chain rebuild failed; quitting");
        g_quitRequested = true;
        return switched;
    }
    ResetPacing(SameRate(previous, source_.Mode()) ? cadence_.ContentPeriod() : 1.0);
    source_.Start(Analysis());
    if (resized && stage_) stage_->WarmUp();
    EndPause(t0, kSettleAfterCaptureSwitchSec);
    return switched;
}

}
