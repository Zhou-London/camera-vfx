#include "pipeline/pipeline.h"
#include <mfapi.h>
#include <string_view>

using namespace cameravfx;

namespace {
constexpr double kDemoSec = 5;

int Run(bool synthetic) {
    PipelineOptions options;
    options.synthetic = synthetic;
    options.windowed = true;
    options.durationSec = kDemoSec;
    Pipeline pipeline(options, nullptr, nullptr);
    if (!pipeline.Init(GetModuleHandleW(nullptr))) return 1;
    pipeline.Start();
    while (pipeline.Pump()) {
        if (pipeline.PopKey() == VK_ESCAPE) break;
        pipeline.Step();
    }
    pipeline.Finish();
    LOGI("%s pacing, %llu frames shown\n%s", pipeline.ModeLabel().c_str(), (unsigned long long)pipeline.Presents().Presented(),
         pipeline.Stats().Report().c_str());
    return pipeline.Presents().Presented() ? 0 : 1;
}
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HR_CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    HR_CHECK(MFStartup(MF_VERSION));
    const bool synthetic = argc > 1 && std::wstring_view(argv[1]) == L"--synthetic";
    const int rc = Run(synthetic);
    LogShutdown();
    MFShutdown();
    CoUninitialize();
    return rc;
}
