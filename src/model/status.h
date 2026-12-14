#pragma once
#include "util/common.h"
#include <cstdint>
#include <string>

namespace cameravfx {

constexpr float kUnknownMs = -1;

struct StageTimes {
    double captureMs = kUnknownMs, uploadMs = kUnknownMs, fgMs = kUnknownMs, srMs = kUnknownMs, hdrMs = kUnknownMs;
};

enum class FgLimit : uint8_t { None, Off, Threshold, Refresh, Gpu };

struct AppStatus {
    uint64_t statsEpoch = 0;
    double uptimeSec = 0;
    bool warmupDone = false;
    std::string configPath;
    std::string captureName;
    std::string captureFormat;
    FrameSize sourceSize, outputSize, displaySize;
    double displayHz = 0;
    bool vrrActive = false;
    std::string mode;
    bool probing = false;
    bool fg = false, sr = false, hdr = false;
    std::string fgQuality, srQuality;
    bool fgOn = true, srOn = true;
    bool fgActive = false;
    bool timecode = false;
    bool detectRepeats = false;
    int fgMultiplier = 1;
    int fgMultiplierRequested = 2;
    double fgThresholdFps = 0;
    FgLimit fgMultiplierLimit = FgLimit::None;
    double signalHz = 0, contentFps = 0, outFps = 0;
    bool contentStatic = false;
    double leadMs = 0, gpuBudgetMs = 0;
    uint64_t late = 0, drops = 0, missed = 0;
    bool audioEnabled = false, audioRunning = false, audioMuted = false;
    float audioVolume = 1;
    double audioLatencyMs = 0, audioSyncMs = 0;
    uint64_t audioUnderruns = 0;
    std::string audioIn, audioOut;
    StageTimes stages;
    std::string screenshotDir;
    uint64_t screenshots = 0;
    std::string assistantName;
    std::string assistant;
    std::string ocr;
    std::string notice;
    std::string loading;
    bool fgLoading = false, srLoading = false;
};

}
