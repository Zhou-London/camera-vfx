#pragma once
#include "util/common.h"
#include "capture/video_format.h"
#include "gfx/device.h"
#include "pacing/pace_mode.h"
#include <optional>
#include <string>
#include <vector>

namespace cameravfx {

inline constexpr int kMaxFgMultiplier = 4;

enum class UiMode { Auto, Tui, Plain };
enum class DashboardChoice { Auto, Latency, Status };
enum class AgentBackend { Claude, Antigravity };

inline const char* AgentBackendName(AgentBackend backend) {
    return backend == AgentBackend::Antigravity ? "Antigravity" : "Claude";
}

struct KeyScriptStep {
    double atSec = 0;
    int key = 0;
    std::string setting;
    std::string value;
};

struct Options {
    DeviceSelector device;
    CaptureMode capture{PixFmt::YUY2, 1920, 1080, 60.0};
    ColorOptions color;
    bool synthetic = false;
    std::optional<double> syntheticContentFps;

    bool fg = false;
    int fgQuality = 0;
    int fgMultiplier = 2;
    double fgThresholdFps = 60;
    bool fgCutDetect = false;
    bool detectRepeats = true;
    std::vector<double> contentRates;
    std::optional<int> repeatThreshold;
    double repeatMaxChanged = 2e-5;
    std::optional<uint32_t> repeatMaxTile = 16;

    bool sr = false;
    int srQuality = 21;
    bool hdr = false;
    bool hdrAfterSr = false;
    std::optional<FrameSize> out;
    double sdrWhiteNits = 203;

    bool audio = true;
    std::wstring audioIn;
    std::wstring audioOut;
    double audioVolumePercent = 100;
    double audioBufferMs = 10;
    double audioOffsetMs = 0;
    bool audioSync = true;
    bool audioTone = false;

    std::optional<PaceMode> mode;
    bool fixedLateLatch = true;
    double leadMs = 3;
    double baseDelayMs = 7;
    double marginMs = 1;
    double snap = 0.06;
    int passthroughSync = 1;
    bool windowed = false;
    GpuSelector gpu;
    int monitor = 0;

    UiMode ui = UiMode::Auto;
    DashboardChoice dashboard = DashboardChoice::Auto;
    LogLevel logLevel = LogLevel::Info;
    std::string log = "auto";
    double reportSec = 2;
    bool reportDetail = false;
    double warmupSec = 6;
    double durationSec = 0;
    std::vector<KeyScriptStep> keyScript;
    std::string csv;
    bool timecode = false;
    bool decodeTimecode = false;
    bool marker = false;
    bool d3dDebug = false;

    bool gui = true;
    double overlayOpacity = 0.88;
    double overlayFontScale = 1.0;
    std::string screenshotDir;
    bool agent = true;
    AgentBackend agentBackend = AgentBackend::Antigravity;
    std::string agentCommand = "claude -p --input-format stream-json --output-format stream-json --verbose --permission-mode auto";
    std::string agyCommand = "agy --input-format stream-json --output-format stream-json --dangerously-skip-permissions";
    std::string prompts;
    bool ocr = true;
    std::string ocrUrl = "http://127.0.0.1:8000/v1";
    double ocrTimeoutSec = 30;

    bool list = false;
    bool selftest = false;
    std::string config;
};

enum class ParseResult { Run, Exit, Error };

ParseResult LoadOptions(int argc, wchar_t** argv, Options& o);
bool SaveOptions(const Options& o, const std::vector<std::string>& keys);

}
