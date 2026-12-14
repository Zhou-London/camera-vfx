#include "app.h"
#include "vfx/vfx_quality.h"
#include <cmath>
#include <format>

namespace cameravfx {

namespace {
constexpr double kDashboardReportSec = 1.0;
constexpr double kQuietReportSec = 2.0;
constexpr double kMinRateWindowSec = 0.25;
constexpr double kStaticUniqueFraction = 0.05;
constexpr double kGpuBudgetWarnFraction = 0.9;
constexpr double kGpuWarnIntervalMs = 10000;
constexpr double kGpuNoticeSec = 3;
constexpr double kSlowOutputFraction = 0.92;
constexpr int kSlowOutputReports = 3;
constexpr double kSlowOutputWarnIntervalMs = 30000;
constexpr double kAudioSyncShownMs = 0.5;
constexpr double kCaptureNoteChangeMs = 0.05;

Percentiles PercentilesOrZero(const StatBook& stats, std::string_view key) { return stats.Get(key).value_or(Percentiles{}); }

FgLimit ToFgLimit(MultiplierLimit limit) {
    switch (limit) {
    case MultiplierLimit::None: return FgLimit::None;
    case MultiplierLimit::Off: return FgLimit::Off;
    case MultiplierLimit::Threshold: return FgLimit::Threshold;
    case MultiplierLimit::Refresh: return FgLimit::Refresh;
    case MultiplierLimit::Gpu: return FgLimit::Gpu;
    }
    return FgLimit::None;
}
}

bool App::ContentStatic() const { return pipeline_.DetectRepeats() && pipeline_.Cadence().UniqueFraction() < kStaticUniqueFraction; }

void App::ShowNotice(std::string text, double seconds) {
    notice_ = std::move(text);
    noticeUntil_ = Qpc::Now() + Qpc::FromMs(seconds * 1000.0);
}

void App::Report(int64_t now, bool final) {
    if (now - lastStatusPublish_ >= Qpc::FromMs(kStatusPublishMs)) PublishStatus(now);

    const double intervalSec = tui_ ? kDashboardReportSec : options_.reportSec > 0 ? options_.reportSec : kQuietReportSec;
    if (!final && now - lastReport_ < Qpc::FromMs(intervalSec * 1000.0)) return;
    const double windowSec = Qpc::ToSec(now - lastReport_);
    const uint64_t presented = pipeline_.Presents().Presented();
    if (windowSec > kMinRateWindowSec) outFps_ = (double)(presented - lastReportPresented_) / windowSec;
    lastReport_ = now;
    lastReportPresented_ = presented;

    UpdateStageTimes();
    const std::optional<MeasuredLatency> latency = Latency();
    if (audio_.Running()) {
        if (latency && latency->content) audio_.SetVideoLatencyMs(latency->content->p50);
        audioStats_ = audio_.Stats();
    }
    WarnGpuOverBudget();
    WarnSlowOutput();
    if (final || (options_.reportDetail && !tui_)) PrintDetail();
    if (!tui_ && (final || options_.reportSec > 0)) LOGI("%s", StatusLine(latency).c_str());
    if (tui_ && !final && options_.reportSec > 0 && now - lastFileReport_ >= Qpc::FromMs(options_.reportSec * 1000.0)) {
        lastFileReport_ = now;
        if (options_.reportDetail) PrintDetail(true);
        LogToFileOnly(LogLevel::Info, "%s", StatusLine(latency).c_str());
    }

    const Pacer& pacer = pipeline_.Pace();
    std::string title = "CameraVFX | " + pipeline_.ModeLabel();
    if (pipeline_.Mode() == PaceMode::Vrr) title += std::format(" x{}", pacer.Multiplier());
    if (latency) title += std::format(" | {} p50 {:.1f} p99 {:.1f} ms", latency->metric, latency->arrival.p50, latency->arrival.p99);
    title += std::format(" | D {:.1f} ms", pacer.DelayMs());
    pipeline_.SetTitle(title.c_str());
}

void App::UpdateStageTimes() {
    auto p50 = [&](std::string_view key) {
        const std::optional<Percentiles> p = pipeline_.Stats().Get(key);
        return p ? p->p50 : kUnknownMs;
    };
    stages_ = {p50(stat::kCaptureDelivery), p50(stat::kCaptureUpload), p50(stat::kVfxFg), p50(stat::kVfxSr), p50(stat::kVfxHdr)};
    if (pipeline_.Source().Capture() && std::abs(stages_.captureMs - publishedCaptureMs_) > kCaptureNoteChangeMs) settingsDirty_ = true;
}

std::optional<App::MeasuredLatency> App::Latency() const {
    const StatBook& stats = pipeline_.Stats();
    const std::optional<Percentiles> arrival = stats.Get(stat::kArrivalToShown);
    if (!arrival) return std::nullopt;
    return MeasuredLatency{std::string("arrival->") + pipeline_.Presents().ShownAt(), *arrival, stats.Get(stat::kContentToShown)};
}

std::string App::StatusLine(const std::optional<MeasuredLatency>& latency) const {
    const PaceMode mode = pipeline_.Mode();
    const Pacer& pacer = pipeline_.Pace();
    const FrameSource& source = pipeline_.Source();
    const StatBook& stats = pipeline_.Stats();
    std::string line = std::format("in {:.2f} Hz", pipeline_.SignalHz());
    if (pipeline_.DetectRepeats())
        line += ContentStatic() ? std::string(" | content static") : std::format(" | content {:.1f} fps", pipeline_.ContentFps());
    line += std::format(" -> out {:.1f} fps ({}", outFps_, pipeline_.ModeLabel());
    if (mode == PaceMode::Vrr) line += std::format(", x{}", pacer.Multiplier());
    line += ")";
    if (latency) line += std::format(" | {} {:.1f}/{:.1f} ms", latency->metric, latency->arrival.p50, latency->arrival.p99);
    if (mode != PaceMode::Passthrough) line += std::format(" | D {:.1f} lead {:.1f}", pacer.DelayMs(), pipeline_.Lead().LeadMs());
    if (const std::optional<Percentiles> gpu = stats.Get(stat::kVfxGpuTotal)) line += std::format(" | gpu {:.2f}/{:.2f} ms", gpu->p50, gpu->p99);
    line += std::format(" | late {} hold {} drop {}", pacer.LateCount(), pacer.HoldCount(), source.Drops());
    if (source.Incomplete()) line += std::format(" incomplete {}", source.Incomplete());
    if (source.Suspects()) line += std::format(" suspect {}", source.Suspects());
    if (pipeline_.TearGuards()) line += std::format(" tear-guard {}", pipeline_.TearGuards());
    if (mode == PaceMode::Fixed) line += std::format(" miss {}", pipeline_.Presents().MissedVblanks());
    if (audio_.Running()) {
        const AudioStats& as = audioStats_;
        if (!as.streaming) line += " | audio: reopening device";
        else if (!as.playing) line += " | audio: buffering";
        else line += std::format(" | audio {:.0f} ms{} buf {:.0f} ms", as.latencyMs, audio_.Muted() ? " (muted)" : "", as.bufferMs);
        if (as.streaming && as.syncDelayMs > kAudioSyncShownMs) line += std::format(" sync +{:.0f}", as.syncDelayMs);
        if (as.underruns) line += std::format(" underrun {}", as.underruns);
    }
    if (options_.decodeTimecode) {
        const std::optional<Percentiles> loop = stats.Get(stat::kLoopLatency);
        line += loop ? std::format(" | loop {:.1f}/{:.1f} ms", loop->p50, loop->p99) : std::string(" | loop: no timecode");
    }
    return line;
}

void App::WarnGpuOverBudget() {
    const std::optional<Percentiles> gpu = pipeline_.Stats().Get(stat::kVfxGpuTotal);
    const double budgetMs = pipeline_.OutputPeriodMs();
    if (!gpu || gpu->p50 <= kGpuBudgetWarnFraction * budgetMs) return;
    LOG_EVERY_MS(LogLevel::Warn, kGpuWarnIntervalMs,
                 "GPU time %.1f ms per output frame exceeds the %.1f ms frame budget: frames are skipped; lower fg-quality / sr-quality or the multiplier (settings: s)",
                 gpu->p50, budgetMs);
    ShowNotice(std::format("GPU {:.1f} ms > 预算 {:.1f} ms：跳帧（设置 s 里降低档位）", gpu->p50, budgetMs), kGpuNoticeSec);
}

void App::WarnSlowOutput() {
    const double budgetMs = pipeline_.OutputPeriodMs();
    const double expectedFps = 1000.0 / budgetMs;
    const bool slow = pipeline_.WarmupDone() && !ContentStatic() && outFps_ < kSlowOutputFraction * expectedFps;
    if (pipeline_.StatsEpoch() != slowReportsEpoch_) slowReports_ = 0;
    slowReportsEpoch_ = pipeline_.StatsEpoch();
    slowReports_ = slow ? slowReports_ + 1 : 0;
    if (slowReports_ < kSlowOutputReports) return;
    const StatBook& stats = pipeline_.Stats();
    const std::optional<Percentiles> gpu = stats.Get(stat::kVfxGpuTotal);
    const Percentiles timerLate = PercentilesOrZero(stats, stat::kTimerLate), waitReady = PercentilesOrZero(stats, stat::kWaitReady);
    const Percentiles interval = PercentilesOrZero(stats, stat::kPresentInterval), renderCpu = PercentilesOrZero(stats, stat::kRenderCpu);
    LOG_EVERY_MS(LogLevel::Warn, kSlowOutputWarnIntervalMs,
                 "output %.1f fps, expected %.1f: GPU %s the %.1f ms budget, %llu grid points skipped, timer late %.2f/%.2f ms, "
                 "wait for display %.2f/%.2f ms, present interval %.2f/%.2f ms, render lead %.1f ms, render CPU p99 %.2f ms, presentation %s",
                 outFps_, expectedFps, gpu && gpu->p50 > kGpuBudgetWarnFraction * budgetMs ? "over" : "within", budgetMs,
                 (unsigned long long)pipeline_.Pace().SkipCount(), timerLate.p50, timerLate.p99, waitReady.p50, waitReady.p99, interval.p50, interval.p99,
                 pipeline_.Lead().LeadMs(), renderCpu.p99, pipeline_.Presents().Composed() ? "composed by DWM" : "direct");
}

void App::PrintDetail(bool fileOnly) {
    const Pacer& pacer = pipeline_.Pace();
    const FrameSource& source = pipeline_.Source();
    const VsyncClock& vsync = pipeline_.Vsync();
    const std::string report = pipeline_.Stats().Report();
    const std::string head = std::format(
        "---- {:.1f}s  mode={} fg={}{} sr={}{} hdr={} | src {:.3f} Hz (jit {:.2f} ms) content Pc={:.2f} x{} disp {:.3f} Hz (jit {:.2f} ms) | "
        "D={:.2f} ms minslack={:.2f} lead={:.2f} late={} hold={} missed={} gpubusy={} drops={} incomplete={} suspect={} repeats={} tearguard={}",
        Qpc::ToSec(Qpc::Now() - pipeline_.StartQpc()), pipeline_.ModeLabel(), options_.fg ? "on" : "off", vfx_.FgOn() ? "" : " (off)",
        options_.sr ? "on" : "off", vfx_.SrOn() ? "" : " (off)", options_.hdr ? "on" : "off", pacer.SignalHz(), pacer.SignalJitterMs(),
        pacer.ContentPeriod(), pacer.Multiplier(), vsync.MeasuredHz(), vsync.JitterMs(), pacer.DelayMs(), pacer.MinSlackMs(), pipeline_.Lead().LeadMs(),
        pacer.LateCount(), pacer.HoldCount(), pipeline_.Presents().MissedVblanks(), pipeline_.GpuBusyAtPresent(), source.Drops(), source.Incomplete(),
        source.Suspects(), source.Repeats(), pipeline_.TearGuards());
    if (fileOnly) LogToFileOnly(LogLevel::Info, "%s\n%s", head.c_str(), report.c_str());
    else LOGI("%s\n%s", head.c_str(), report.c_str());
}

void App::PublishStatus(int64_t now) {
    lastStatusPublish_ = now;
    const std::optional<Pipeline::Loading>& loading = pipeline_.LoadingState();
    if (settingsDirty_ && !loading) PublishSettings();
    const FrameSource& source = pipeline_.Source();
    const Presenter& display = pipeline_.Display();
    const PresentMonitor& presents = pipeline_.Presents();
    const Pacer& pacer = pipeline_.Pace();
    AppStatus s;
    s.statsEpoch = pipeline_.StatsEpoch();
    s.uptimeSec = Qpc::ToSec(now - pipeline_.StartQpc());
    s.warmupDone = pipeline_.WarmupDone();
    s.configPath = options_.config;
    const CaptureMode& m = source.Mode();
    if (const CaptureInfo* capture = source.Capture()) {
        const ColorSpec& color = source.Color();
        const std::string range = color.fullRange ? "全范围" : "有限范围";
        s.captureName = capture->deviceName;
        s.captureFormat = std::format("{} {}x{}@{:.2f} · {}", PixFmtName(m.format), m.width, m.height, m.rateHz,
                                      IsRgb(m.format) ? range : std::string(MatrixName(color.matrix)) + " " + range);
    } else if (options_.synthetic) {
        s.captureName = "synthetic";
        s.captureFormat = std::format("{}x{}@{:.2f}", m.width, m.height, m.rateHz);
    }
    s.sourceSize = {m.width, m.height};
    s.outputSize = pipeline_.OutputSize();
    s.displaySize = {display.Width(), display.Height()};
    s.displayHz = display.RefreshHz();
    s.vrrActive = presents.VrrActive();
    s.probing = pipeline_.Probing();
    s.mode = pipeline_.ModeLabel() + (presents.Composed() ? " · DWM 合成" : "");
    s.fg = options_.fg;
    s.fgQuality = FgQualityName(options_.fgQuality);
    s.sr = options_.sr;
    s.srQuality = SrQualityName(options_.srQuality);
    s.hdr = options_.hdr;
    s.fgOn = vfx_.FgOn();
    s.srOn = vfx_.SrOn();
    s.fgActive = pipeline_.Interpolating();
    s.timecode = options_.timecode;
    s.detectRepeats = pipeline_.DetectRepeats();
    s.fgMultiplier = pacer.Multiplier();
    s.fgMultiplierRequested = options_.fgMultiplier;
    s.fgThresholdFps = options_.fgThresholdFps;
    s.fgMultiplierLimit = ToFgLimit(pipeline_.Limit());
    s.signalHz = pipeline_.SignalHz();
    s.contentFps = pipeline_.ContentFps();
    s.outFps = outFps_;
    s.contentStatic = ContentStatic();
    s.leadMs = pipeline_.Lead().LeadMs();
    s.gpuBudgetMs = pipeline_.OutputPeriodMs();
    s.late = pacer.LateCount();
    s.drops = source.Drops();
    s.missed = presents.MissedVblanks();
    s.audioEnabled = options_.audio;
    s.audioRunning = audio_.Running() && audioStats_.streaming;
    s.audioMuted = audio_.Running() && audio_.Muted();
    s.audioVolume = (float)(options_.audioVolumePercent / 100.0);
    s.audioLatencyMs = audioStats_.latencyMs;
    s.audioSyncMs = audioStats_.syncDelayMs;
    s.audioUnderruns = audioStats_.underruns;
    s.audioIn = audioStats_.captureName;
    s.audioOut = audioStats_.renderName;
    s.stages = stages_;
#if CAMERAVFX_OVERLAY
    if (guiOn_) {
        s.screenshotDir = WideToUtf8(screenshotDir_.c_str());
        s.screenshots = shotsSaved_;
    }
#endif
#if CAMERAVFX_AGENT
    if (guiOn_ && !presets_.empty()) {
        s.assistantName = AgentBackendName(options_.agentBackend);
        s.assistant = !agent_ ? "未启动" : answering_ ? "回答中…" : "空闲";
    }
#endif
#if CAMERAVFX_OCR
    if (ocr_) s.ocr = ocr_->State() == OcrState::Ready ? "已连上" : ocr_->State() == OcrState::Unreachable ? "没有连上" : "检测中…";
#endif
    if (now < noticeUntil_) s.notice = notice_;
    if (loading) {
        s.loading = loading->label;
        s.fgLoading = fgLoading_;
        s.srLoading = srLoading_;
    }
    telemetry_.PublishStatus(std::move(s));
}

void App::StartDashboard() {
    const bool interactive = ConsoleIsInteractive();
#if CAMERAVFX_TUI
    tui_ = options_.ui != UiMode::Plain && interactive;
    if (options_.ui == UiMode::Tui && !interactive) LOGW("terminal dashboard unavailable: not an interactive console; plain output");
    if (!tui_) return;
    const bool latency = options_.dashboard == DashboardChoice::Auto ? CAMERAVFX_VFX != 0 : options_.dashboard == DashboardChoice::Latency;
    frameSamples_ = latency;
    dash_.Start(&telemetry_, latency ? DashboardLayout::Latency : DashboardLayout::Status);
#else
    if (options_.ui == UiMode::Tui) LOGW("this build has no terminal dashboard; plain output");
#endif
}

void App::StopDashboard() {
    if (!tui_) return;
#if CAMERAVFX_TUI
    dash_.Stop();
#endif
    tui_ = false;
    frameSamples_ = false;
}

}
