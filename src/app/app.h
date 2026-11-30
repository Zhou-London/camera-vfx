#pragma once
#include "config.h"
#include "audio/audio_monitor.h"
#include "pipeline/pipeline.h"
#include "model/telemetry.h"
#include "vfx/vfx_stage.h"
#if CAMERAVFX_TUI
#include "ui/dashboard.h"
#endif
#if CAMERAVFX_OVERLAY
#include "gui/overlay_ui.h"
#endif
#if CAMERAVFX_AGENT
#include "agent/claude_session.h"
#include "agent/presets.h"
#endif
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace cameravfx {

class App : private PipelineListener {
public:
    explicit App(const Options& options);
    ~App();
    App(const App&) = delete;
    App& operator=(const App&) = delete;
    bool Init(HINSTANCE inst);
    int Run();

private:
    struct SettingsMenu {
        std::vector<SettingItem> items;
        std::vector<CaptureMode> formats;
        std::vector<CaptureMode> modes;
        std::vector<int> srQualities;
        std::vector<double> fgThresholds;
        SettingItem& Add(SettingId id, SettingItem::Kind kind, const char* group, const char* label);
    };
#if CAMERAVFX_OVERLAY
    struct SavedShot {
        std::filesystem::path path;
        int preset = UiAction::kSaveOnly;
        bool saved = false;
    };
    struct SavedShots {
        std::mutex m;
        std::deque<SavedShot> shots;
    };
#endif
    struct MeasuredLatency {
        std::string metric;
        Percentiles arrival;
        std::optional<Percentiles> content;
    };

    static constexpr double kStatusPublishMs = 100;

    void OnPipelineChanged() override { settingsDirty_ = true; }
    void OnPause(bool paused) override;
    void OnLoadingTick(int64_t now) override;
    void OnFrameShown(const ShownFrame& frame) override;
    void OnMultiplierLowered(int from, double generatedFrameMs) override;
    void OnPresentationComposed() override;

    void SwitchModels(int fgQuality, int srQuality);
    void RestartCapture(const CaptureMode& mode);
    void StartAudio();

#if CAMERAVFX_OVERLAY
    void StartGui();
    void UpdateGui(int64_t now);
    void HandleUiAction(const UiAction& action, int64_t now);
    void TakeScreenshot(const RECT& windowRect, int preset, int64_t now);
    void HandleSavedShots(int64_t now);
#endif
#if CAMERAVFX_AGENT
    void AskClaude(int preset, const std::filesystem::path& image);
    void BeginNextAnswer();
    void HandleAgentEvents();
#endif

    void HandleKeys();
    void PressWindowKey(int key);
    void PressKey(int key);
    void RunKeyScript();
    void PublishSettings();
    void AddCaptureSettings(SettingsMenu& menu) const;
    void AddFgSettings(SettingsMenu& menu) const;
    void AddSrSettings(SettingsMenu& menu) const;
    void AddAudioSettings(SettingsMenu& menu) const;
    void AddToolSettings(SettingsMenu& menu) const;
    void ApplySetting(SettingId id, int value);
    void SetMatrix(int choice);
    void SetRange(int choice);
    void SetFgOn(bool on);
    void SetFgMultiplier(int multiplier);
    void SetFgThreshold(double thresholdFps);
    void SetSrOn(bool on);
    void SetAudioVolume(int percent);
    void SaveSettings();

    void Report(int64_t now, bool final);
    void ShowNotice(std::string text, double seconds);
    bool ContentStatic() const;
    void UpdateStageTimes();
    std::optional<MeasuredLatency> Latency() const;
    std::string StatusLine(const std::optional<MeasuredLatency>& latency) const;
    void WarnGpuOverBudget();
    void WarnSlowOutput();
    void PrintDetail(bool fileOnly = false);
    void PublishStatus(int64_t now);
    void StartDashboard();
    void StopDashboard();

    Options options_;
    VfxStage vfx_;
    Telemetry telemetry_;
    Pipeline pipeline_;
    AudioMonitor audio_;
#if CAMERAVFX_TUI
    Dashboard dash_;
#endif
#if CAMERAVFX_OVERLAY
    OverlayUi gui_;
    bool guiOn_ = false;
    std::filesystem::path screenshotDir_;
    std::shared_ptr<SavedShots> savedShots_ = std::make_shared<SavedShots>();
    uint64_t shotsSaved_ = 0;
#endif
#if CAMERAVFX_AGENT
    std::unique_ptr<ClaudeSession> agent_;
    std::vector<Preset> presets_;
    std::deque<std::string> waitingAnswers_;
    bool answering_ = false;
    bool answerHasText_ = false;
#endif

    bool fgLoading_ = false, srLoading_ = false;
    bool tui_ = false;
    bool frameSamples_ = false;
    bool settingsDirty_ = true;
    SettingsMenu menu_;
    size_t keyScriptPos_ = 0;
    StageTimes stages_;
    double publishedCaptureMs_ = kUnknownMs;
    AudioStats audioStats_;
    std::string notice_;
    int64_t noticeUntil_ = 0;
    int64_t lastReport_ = 0;
    int64_t lastFileReport_ = 0;
    int64_t lastStatusPublish_ = 0;
    uint64_t lastReportPresented_ = 0;
    double outFps_ = 0;
    int slowReports_ = 0;
    uint64_t slowReportsEpoch_ = 0;
};

}
