#include "app.h"
#include "vfx/vfx_quality.h"
#include <format>

namespace cameravfx {

namespace {
constexpr double kSettleAfterModelSwitchSec = 2.0;
constexpr double kComposedNoticeSec = 10;
constexpr double kMultiplierNoticeSec = 15;

PipelineOptions PipelineOptionsFrom(const Options& o) {
    PipelineOptions p;
    p.device = o.device;
    p.capture = o.capture;
    p.color = o.color;
    p.synthetic = o.synthetic;
    p.syntheticContentFps = o.syntheticContentFps;
    p.mode = o.mode;
    p.fixedLateLatch = o.fixedLateLatch;
    p.leadMs = o.leadMs;
    p.baseDelayMs = o.baseDelayMs;
    p.marginMs = o.marginMs;
    p.snap = o.snap;
    p.passthroughSync = o.passthroughSync;
    p.multiplier = o.fgMultiplier;
    p.multiplierThresholdFps = o.fgThresholdFps;
    p.detectRepeats = o.detectRepeats;
    p.contentRates = o.contentRates;
    p.repeatThreshold = o.repeatThreshold;
    p.repeatMaxChanged = o.repeatMaxChanged;
    p.repeatMaxTile = o.repeatMaxTile;
    p.windowed = o.windowed;
    p.gpu = o.gpu;
    p.monitor = o.monitor;
    p.hdrOutput = o.hdr;
    p.sdrWhiteNits = o.sdrWhiteNits;
    p.warmupSec = o.warmupSec;
    p.durationSec = o.durationSec;
    p.csv = o.csv;
    p.timecode = o.timecode;
    p.decodeTimecode = o.decodeTimecode;
    p.marker = o.marker;
    p.d3dDebug = o.d3dDebug;
    return p;
}

Options Supported(Options o) {
#if !CAMERAVFX_VFX
    if (o.fg || o.sr || o.hdr) LOGI("this build has no VFX: fg, sr and hdr are off");
    o.fg = o.sr = o.hdr = false;
#endif
#if !CAMERAVFX_OCR
    o.ocr = false;
#endif
    return o;
}

VfxOptions VfxOptionsFrom(const Options& o) {
    VfxOptions v;
    v.fg = o.fg;
    v.fgQuality = o.fgQuality;
    v.fgCutDetect = o.fgCutDetect;
    v.sr = o.sr;
    v.srQuality = o.srQuality;
    v.hdr = o.hdr;
    v.hdrAfterSr = o.hdrAfterSr;
    v.out = o.out;
    return v;
}
}

App::App(const Options& options)
    : options_(Supported(options)), vfx_(VfxOptionsFrom(options_)), pipeline_(PipelineOptionsFrom(options_), vfx_.Enabled() ? &vfx_ : nullptr, this) {}

App::~App() {
    StopDashboard();
    audio_.Stop();
#if CAMERAVFX_OVERLAY
    gui_.Stop();
#endif
#if CAMERAVFX_AGENT
    agent_.reset();
#endif
}

bool App::Init(HINSTANCE inst) {
    if (!pipeline_.Init(inst)) return false;
    const CaptureMode& src = pipeline_.Source().Mode();
    const FrameSize out = pipeline_.OutputSize();
    const Presenter& display = pipeline_.Display();
    LOGI("pipeline: mode=%s fg=%s sr=%s hdr=%s src=%ux%u out=%ux%u display=%ux%u@%.0fHz", pipeline_.ModeLabel().c_str(),
         options_.fg ? FgQualityName(options_.fgQuality) : "off", options_.sr ? SrQualityName(options_.srQuality) : "off", options_.hdr ? "on" : "off",
         src.width, src.height, out.width, out.height, display.Width(), display.Height(), display.RefreshHz());
    return true;
}

int App::Run() {
    StartDashboard();
#if CAMERAVFX_OVERLAY
    StartGui();
#endif
    pipeline_.Start();
    lastReport_ = pipeline_.StartQpc();
    bool audioStarted = false;
    while (pipeline_.Pump()) {
        if (!audioStarted && !pipeline_.Probing()) {
            StartAudio();
            audioStarted = true;
        }
        HandleKeys();
        if (g_quitRequested) break;
#if CAMERAVFX_OVERLAY
        UpdateGui(Qpc::Now());
#endif
        pipeline_.Step();
        Report(Qpc::Now(), false);
    }
    pipeline_.Finish();
    PublishStatus(Qpc::Now());
    StopDashboard();
    Report(Qpc::Now(), true);
    return 0;
}

void App::OnPause(bool paused) {
    if (paused) {
        PublishStatus(pipeline_.LoadingState()->since);
    } else {
        fgLoading_ = srLoading_ = false;
        settingsDirty_ = true;
    }
    audio_.SetPaused(paused);
}

void App::OnLoadingTick(int64_t now) {
    if (telemetry_.PopKey() == VK_ESCAPE) g_quitRequested = true;
    if (now - lastStatusPublish_ >= Qpc::FromMs(kStatusPublishMs)) PublishStatus(now);
}

void App::OnFrameShown(const ShownFrame& frame) {
    if (!frameSamples_) return;
    FrameSample sample;
    sample.qpc = frame.presentCall;
    if (frame.arrivalToShownMs) sample.latencyMs = (float)*frame.arrivalToShownMs;
    if (frame.contentToShownMs) sample.contentMs = (float)*frame.contentToShownMs;
    sample.delayMs = (float)frame.delayMs;
    sample.gpuMs = frame.gpuMs;
    sample.flags = (uint8_t)((frame.late ? FrameSample::kLate : 0) | (frame.hold ? FrameSample::kHold : 0));
    telemetry_.PushFrame(sample);
}

void App::OnMultiplierLowered(int from, double generatedFrameMs) {
    const double fps = pipeline_.ContentFps() * from;
    ShowNotice(std::format("补帧 ×{} 放不下（生成一帧约 {:.1f} ms，{:.0f} fps 时每帧只有 {:.1f} ms）：降低补帧或超分档位", from, generatedFrameMs, fps,
                           1000.0 / fps),
               kMultiplierNoticeSec);
}

void App::OnPresentationComposed() { ShowNotice("画面被 Windows 合成（VRR 失效）：有窗口、通知或叠加层盖在全屏画面上", kComposedNoticeSec); }

void App::SwitchModels(int fgQuality, int srQuality) {
    const bool fgChange = fgQuality != options_.fgQuality, srChange = srQuality != options_.srQuality;
    if (!fgChange && !srChange) return;
    const int64_t t0 = Qpc::Now();
    std::string label, models;
    if (fgChange) {
        label = std::string("补帧 ") + FgQualityName(fgQuality);
        models = std::string("frame generation ") + FgQualityName(fgQuality);
    }
    if (srChange) {
        label += std::string(label.empty() ? "" : " · ") + "超分 " + SrQualityName(srQuality);
        models += std::string(models.empty() ? "" : ", ") + "super resolution " + SrQualityName(srQuality);
    }
    LOGI("loading Maxine models (%s): playback paused", models.c_str());
    fgLoading_ = fgChange;
    srLoading_ = srChange;
    pipeline_.BeginPause(std::move(label));
    const bool ok = pipeline_.WhileLoading([&] { return vfx_.Reload(fgQuality, srQuality); }, Pipeline::LoadingIngest::KeepSourceClock);
    options_.fgQuality = vfx_.FgQuality();
    options_.srQuality = vfx_.SrQuality();
    if (!ok) LOGE("Maxine model load failed; keeping the previous quality");
    if (!vfx_.Loaded()) {
        LOGE("Maxine models cannot be loaded again; quitting");
        g_quitRequested = true;
        return;
    }
    pipeline_.ShowLoading(std::nullopt);
    vfx_.WarmUp();
    pipeline_.EndPause(t0, kSettleAfterModelSwitchSec);
}

void App::RestartCapture(const CaptureMode& mode) {
    std::string label = std::format("采集 {} {}x{}@{:.0f}", PixFmtName(mode.format), mode.width, mode.height, mode.rateHz);
    if (pipeline_.RestartCapture(mode, std::move(label))) options_.capture = mode;
}

void App::StartAudio() {
    if (!options_.audio) {
        LOGI("audio: disabled");
        return;
    }
    const CaptureInfo* capture = pipeline_.Source().Capture();
    if (!capture && options_.audioIn.empty()) {
        LOGI("audio: no capture device to follow (--audio-in selects an endpoint)");
        return;
    }
    AudioOptions ao;
    ao.captureDevice = options_.audioIn;
    ao.renderDevice = options_.audioOut;
    if (capture) {
        ao.videoDeviceName = Utf8ToWide(capture->deviceName.c_str());
        ao.videoSymbolicLink = capture->symbolicLink;
    }
    ao.volume = (float)(options_.audioVolumePercent / 100.0);
    ao.bufferMs = options_.audioBufferMs;
    ao.offsetMs = options_.audioOffsetMs;
    ao.autoSync = options_.audioSync;
    ao.testTone = options_.audioTone;
    if (!audio_.Start(ao)) LOGW("audio: not started (see the warning above; --list shows the endpoints, --audio-in / --audio-out select them)");
}

}
