#include "app.h"
#include "selftest.h"
#include <avrt.h>
#include <algorithm>
#include <exception>
#include <filesystem>
#include <vector>
#include <timeapi.h>

using namespace cameravfx;

namespace {

constexpr int kExitOk = 0;
constexpr int kExitError = 1;
constexpr int kExitFatal = 2;
constexpr int kCloseFlushMs = 1000;
constexpr int kCrashFlushMs = 200;
constexpr UINT kTimerResolutionMs = 1;

BOOL WINAPI OnConsoleControl(DWORD event) {
    g_quitRequested = true;
    if (event == CTRL_CLOSE_EVENT || event == CTRL_LOGOFF_EVENT || event == CTRL_SHUTDOWN_EVENT) LogFlush(kCloseFlushMs);
    return TRUE;
}

LONG WINAPI OnCrash(EXCEPTION_POINTERS* ep) {
    void* address = ep->ExceptionRecord->ExceptionAddress;
    HMODULE module = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)address, &module))
        GetModuleFileNameA(module, name, MAX_PATH);
#if CAMERAVFX_TUI
    RestoreConsoleAfterCrash();
#endif
    LogFlush(kCrashFlushMs);
    fprintf(stderr, "FATAL exception 0x%08lX at %p (%s+0x%llX)\n", ep->ExceptionRecord->ExceptionCode, address, name,
            (unsigned long long)((uintptr_t)address - (uintptr_t)module));
    fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

class RenderThreadPriority {
public:
    RenderThreadPriority() {
        timeBeginPeriod(kTimerResolutionMs);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        PROCESS_POWER_THROTTLING_STATE throttling{};
        throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
        throttling.StateMask = 0;
        if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling)))
            LOGW("power throttling opt-out failed (%lu)", GetLastError());
        DWORD taskIndex = 0;
        mmcssTask_ = AvSetMmThreadCharacteristicsW(L"Games", &taskIndex);
        if (mmcssTask_) AvSetMmThreadPriority(mmcssTask_, AVRT_PRIORITY_HIGH);
        else LOGW("render thread: MMCSS registration failed (%lu)", GetLastError());
    }
    ~RenderThreadPriority() {
        if (mmcssTask_) AvRevertMmThreadCharacteristics(mmcssTask_);
        timeEndPeriod(kTimerResolutionMs);
    }
    RenderThreadPriority(const RenderThreadPriority&) = delete;
    RenderThreadPriority& operator=(const RenderThreadPriority&) = delete;

private:
    HANDLE mmcssTask_ = nullptr;
};

constexpr size_t kKeptAutoLogs = 30;

std::string AutoLogPath() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(ExeDir()) / L"logs";
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::vector<fs::path> old;
    for (const fs::directory_entry& e : fs::directory_iterator(dir, ec)) {
        const std::wstring name = e.path().filename().wstring();
        if (e.is_regular_file(ec) && name.starts_with(L"CameraVFX-") && name.ends_with(L".log")) old.push_back(e.path());
    }
    std::sort(old.begin(), old.end());
    for (size_t i = 0; i + kKeptAutoLogs <= old.size(); i++) fs::remove(old[i], ec);
    SYSTEMTIME t{};
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf_s(name, L"CameraVFX-%04u%02u%02u-%02u%02u%02u.log", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return WideToUtf8((dir / name).c_str());
}

void OpenLogFile(const Options& o) {
    const std::string mode = Lower(o.log);
    if (mode.empty() || mode == "off" || mode == "none") return;
    const std::string path = mode == "auto" ? AutoLogPath() : o.log;
    SetLogFile(path);
    LOGI("log file: %s", path.c_str());
    if (!o.config.empty()) LogToFileOnly(LogLevel::Info, "config: %s", o.config.c_str());
}

int RunWithOptions(const Options& o) {
    SetLogLevel(o.logLevel);
    if (o.list) {
        if (Lower(o.log) != "auto") OpenLogFile(o);
        MfCapture::ListDevices();
        AudioMonitor::ListDevices();
        Device::List(o.gpu);
        return kExitOk;
    }
    OpenLogFile(o);
    if (o.selftest) return RunSelfTest(o) ? kExitOk : kExitError;
    App app(o);
    if (!app.Init(GetModuleHandleW(nullptr))) {
        LOGE("init failed");
        return kExitError;
    }
    const RenderThreadPriority priority;
    return app.Run();
}

int Main(int argc, wchar_t** argv) {
    Options o;
    switch (LoadOptions(argc, argv, o)) {
    case ParseResult::Exit: return kExitOk;
    case ParseResult::Error: return kExitError;
    case ParseResult::Run: break;
    }
    return RunWithOptions(o);
}

}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCtrlHandler(OnConsoleControl, TRUE);
    SetUnhandledExceptionFilter(OnCrash);
    std::set_terminate([] {
        LogFlush(kCrashFlushMs);
        std::abort();
    });
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HR_CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    HR_CHECK(MFStartup(MF_VERSION));
    int rc = kExitOk;
    try {
        rc = Main(argc, argv);
    } catch (const std::exception& e) {
        LOGE("fatal: %s", e.what());
        LogFlush();
        rc = kExitFatal;
    }
    LogShutdown();
    MFShutdown();
    CoUninitialize();
    return rc;
}
